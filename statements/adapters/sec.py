"""Company facts and profiles from data.sec.gov, kept on disk."""
import datetime as dt
import json
import math
import os
import re
import time
import urllib.error
import urllib.request

from ..application.ports import NoStatements, Profile
from ..domain.facts import Fact, FactBook
from ..domain.lines import TAGS

FACTS = "https://data.sec.gov/api/xbrl/companyfacts/CIK{cik:010d}.json"
PROFILE = "https://data.sec.gov/submissions/CIK{cik:010d}.json"
AGENT = "quant-app-research/1.0"
LARGEST = 100_000_000
PAUSE = 0.3            # seconds between requests: about three a second
WAITS = (5, 30)        # seconds to wait after a refusal before trying again; then stop
REPORTS = ("10-K", "10-Q", "20-F", "40-F", "8-K")  # and their corrections. Proxy statements repeat profits, rounded, in tables about pay
TICKER = re.compile(r"[A-Z0-9.\-]{1,10}")


class Sec:
    """Filing archive port."""

    def __init__(self, folder, fresh=False, opener=urllib.request.urlopen, sleep=time.sleep):
        self._folder, self._fresh, self._open, self._sleep = folder, fresh, opener, sleep
        self._fetched, self._stopped = set(), False

    def profile(self, cik):
        return parse_profile(self._json(PROFILE.format(cik=cik), f"sub_{cik:010d}.json"))

    def facts(self, cik):
        return parse_facts(self._json(FACTS.format(cik=cik), f"facts_{cik:010d}.json"))

    def _json(self, url, name):
        path = os.path.join(self._folder, name)
        if not os.path.exists(path) or (self._fresh and path not in self._fetched):
            self._download(url, path)
        with open(path, "rb") as f:
            try:
                return json.load(f)
            except (ValueError, RecursionError):
                raise NoStatements(f"{name} is damaged; delete it and try again") from None

    def _download(self, url, path):
        if self._stopped:
            raise NoStatements("the SEC refused earlier requests, so no more are sent")
        os.makedirs(self._folder, exist_ok=True)
        body = self._get(url)
        with open(path + ".tmp", "wb") as f:
            f.write(body)
        os.replace(path + ".tmp", path)
        self._fetched.add(path)

    def _get(self, url):
        for wait in WAITS + (None,):
            self._sleep(PAUSE)
            try:
                with self._open(urllib.request.Request(url, headers={"User-Agent": AGENT}), timeout=60) as r:
                    body = r.read(LARGEST + 1)
                if len(body) > LARGEST:
                    raise NoStatements("the answer is larger than allowed")
                return body
            except urllib.error.HTTPError as e:
                if e.code == 404:
                    raise NoStatements("the SEC has no figures for this CIK") from None
                if e.code not in (403, 429) and e.code < 500:
                    raise NoStatements(f"the SEC answered {e.code}") from None
                if wait is None:
                    self._stopped = True
                    raise NoStatements(f"the SEC refused ({e.code}) three times; stopped") from None
                self._sleep(wait)
            except (urllib.error.URLError, OSError):
                raise NoStatements("data.sec.gov could not be reached") from None


def parse_profile(raw):
    sic = str(raw.get("sic") or "")
    names = [str(n.get("name", ""))[:200] for n in raw.get("formerNames") or [] if isinstance(n, dict)]
    return Profile(str(raw.get("name", ""))[:200], int(sic) if sic.isdigit() else 0, str(raw.get("sicDescription") or "")[:200],
                   tuple(t for t in raw.get("tickers") or [] if isinstance(t, str) and TICKER.fullmatch(t)), tuple(names))


def main_currency(taxonomy):
    """The currency most of the total assets are reported in."""
    units = (taxonomy.get("Assets") or {}).get("units") or {}
    return max(units, key=lambda u: len(units[u]), default=None)


def parse_facts(raw):
    """Only the tags in use, in the company's main currency. A row that does not make sense is left out."""
    taxonomies = raw.get("facts") or {}
    if "us-gaap" not in taxonomies:
        other = "the international standards (IFRS), whose tags are not read here" if "ifrs-full" in taxonomies else "no known accounting standard"
        raise NoStatements(f"this company reports under {other}")
    taxonomy = taxonomies["us-gaap"]
    currency = main_currency(taxonomy)
    if not currency:
        raise NoStatements("no total assets were ever reported")
    facts = []
    for tag in TAGS & taxonomy.keys():
        units = taxonomy[tag].get("units") or {}
        for unit in (currency, "shares", currency + "/shares"):
            facts += [f for f in (parse_fact(tag, row) for row in units.get(unit, ())) if f]
    return FactBook(facts, currency)


def parse_fact(tag, row):
    try:
        start = dt.date.fromisoformat(row["start"]) if "start" in row else None
        end, filed, value = dt.date.fromisoformat(row["end"]), dt.date.fromisoformat(row["filed"]), float(row["val"])
        form, accession = str(row["form"])[:20], str(row["accn"])[:30]
    except (KeyError, TypeError, ValueError):
        return None
    if not form.startswith(REPORTS) or not math.isfinite(value) or filed < end or (start and start >= end):
        return None
    return Fact(tag, start, end, value, filed, form, accession)
