"""data.sec.gov: which companies report inventories, what each one is, and every number it filed. Each answer is fetched once."""
import datetime as dt
import gzip
import json
import os
import time
import urllib.error
import urllib.request

from ..domain.filings import Fact, Tags

HOST = "https://data.sec.gov"
AGENT = {"User-Agent": "quant-app-research/1.0"}
PAUSE = 0.45  # seconds between requests: well below the limit, because other programs share this address
MOST_BYTES = 80_000_000
INVENTORY_TAGS = ("InventoryNet", "RetailRelatedInventoryMerchandise", "InventoryFinishedGoodsNetOfReserves", "InventoryFinishedGoods")

SALES = ("RevenueFromContractWithCustomerExcludingAssessedTax", "SalesRevenueNet", "Revenues", "SalesRevenueGoodsNet",
         "RevenueFromContractWithCustomerIncludingAssessedTax", "SalesRevenueGoodsGross")
COST = ("CostOfGoodsAndServicesSold", "CostOfGoodsSold", "CostOfRevenue", "CostOfGoodsSoldExcludingDepreciationDepletionAndAmortization",
        "CostOfGoodsAndServiceExcludingDepreciationDepletionAndAmortization", "CostOfGoodsSoldDirectMaterials",
        "CostOfGoodsSoldExcludingAmortizationOfAcquiredIntangibleAssets")
TAGS = Tags(SALES, COST, INVENTORY_TAGS)
WANTED = set(SALES + COST + INVENTORY_TAGS + ("GrossProfit", "OperatingIncomeLoss", "EntityPublicFloat"))


class Refused(RuntimeError):
    """The host said no. We stop; there is no second way in."""


class SecArchive:
    """Filing archive port."""

    def __init__(self, folder):
        self._folder = folder
        self._last = 0.0

    def _get(self, path):
        for attempt in range(4):
            time.sleep(max(0.0, self._last + PAUSE - time.time()))
            self._last = time.time()
            try:
                with urllib.request.urlopen(urllib.request.Request(HOST + path, headers=AGENT), timeout=60) as r:
                    body = r.read(MOST_BYTES + 1)
                if len(body) > MOST_BYTES:
                    raise Refused("answer too large: " + path)
                return json.loads(body)
            except urllib.error.HTTPError as e:
                if e.code == 404:
                    return None
                if e.code not in (429, 403, 500, 502, 503) or attempt == 3:
                    raise Refused(f"{e.code} for {path}") from None
                time.sleep(20 * (attempt + 1))
            except (urllib.error.URLError, TimeoutError, ConnectionError):
                if attempt == 3:
                    raise
                time.sleep(5)

    def _cached(self, name, path, trim=lambda x: x):
        file = os.path.join(self._folder, name + ".json.gz")
        if not os.path.exists(file):
            os.makedirs(os.path.dirname(file), exist_ok=True)
            data = self._get(path)
            with gzip.open(file + ".tmp", "wt", encoding="utf-8") as f:
                json.dump(trim(data) if data else None, f)
            os.replace(file + ".tmp", file)
        with gzip.open(file, "rt", encoding="utf-8") as f:
            return json.load(f)

    def inventories(self, tag, moment):
        """{CIK: USD} for one inventory line at one calendar quarter end, for example CY2011Q3I."""
        found = self._cached(f"frames/{tag}_{moment}", f"/api/xbrl/frames/us-gaap/{tag}/USD/{moment}.json",
                             lambda d: [[x["cik"], x["val"]] for x in d["data"]])
        return {int(cik): float(value) for cik, value in found or []}

    def profile(self, cik):
        """Name, industry code and the filings that say how a company ended; None if unknown."""
        return self._cached(f"profiles/{cik}", f"/submissions/CIK{cik:010d}.json", _trim_profile)

    def facts(self, cik):
        """{line name: [Fact]}, only the lines this study reads. Rows that do not parse are left out."""
        raw = self._cached(f"facts/{cik}", f"/api/xbrl/companyfacts/CIK{cik:010d}.json", _trim_facts)
        return {tag: [f for f in map(_fact, rows) if f] for tag, rows in (raw or {}).items()}

    def fetched(self, cik):
        """The day the facts on disk were fetched."""
        return dt.date.fromtimestamp(os.path.getmtime(os.path.join(self._folder, f"facts/{cik}.json.gz")))


def _trim_profile(d):
    """Bankruptcy reports (8-K item 1.03), withdrawals from the exchange or from reporting, mergers, and yearly and quarterly reports."""
    recent = d["filings"]["recent"]
    keep = []
    for form, date, items in zip(recent["form"], recent["filingDate"], recent["items"]):
        if form in ("10-K", "10-Q", "10-K/A", "DEFM14A", "SC TO-T", "SC 13E3") or form.startswith(("15-", "25")):
            keep.append([form, date])
        elif form.startswith("8-K") and "1.03" in items:
            keep.append(["bankruptcy", date])
    return {"name": d["name"], "former": [x["name"] for x in d.get("formerNames", [])], "sic": d["sic"], "industry": d["sicDescription"],
            "year_end": d["fiscalYearEnd"], "tickers": d["tickers"], "filings": keep, "oldest_listed": min(recent["filingDate"], default=None)}


def _fact(row):
    try:
        start, end, value, report, form, filed = row
        day = dt.date.fromisoformat
        return Fact(day(start) if start else None, day(end), float(value), str(report), str(form), day(filed))
    except (TypeError, ValueError):
        return None


def _trim_facts(d):
    keep = {}
    for family, units in (("us-gaap", "USD"), ("dei", "USD")):
        for tag, body in d.get("facts", {}).get(family, {}).items():
            if tag in WANTED and units in body["units"]:
                keep[tag] = [[x.get("start"), x["end"], x["val"], x["accn"], x["form"], x["filed"]] for x in body["units"][units]]
    return keep
