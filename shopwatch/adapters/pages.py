"""Ordinary product pages of shops the user has configured. robots.txt first, slowly, under our own name, and away at the first refusal."""
import datetime as dt
from urllib.parse import urljoin

from ..application.ports import Answer
from .jsonld import NoPrice, find_offer
from .net import FetchError, ROBOT_NAME, split_url
from .robots import NOTHING, SIZE_LIMIT, from_answer

SLOWEST_DELAY = 10      # seconds between two requests to a host, or more if its robots.txt asks for it
PATIENCE = 600          # a shop asking for more than this between requests is not visited at all
MOST_REDIRECTS = 5
REFUSALS = {401: 7, 403: 7, 429: 1, 451: 30, 503: 1}  # {status: days to stay away}
LONGEST_AWAY = 30

# Shops whose terms forbid automated collection from their pages, whatever the config says. Each has an official API.
FORBIDDEN_NAMES = {"amazon", "amzn", "ebay", "ebaystatic", "walmart", "etsy", "bestbuy", "kroger"}
FORBIDDEN_HOSTS = {"a.co"}


def forbidden(host):
    return host in FORBIDDEN_HOSTS or bool(FORBIDDEN_NAMES & set(host.split(".")))


class Gone(Exception):
    """Nothing more is asked of this shop in this pass."""


class Pages:
    """`shops`: hosts whose terms the user has checked. `away`: {host: ISO date until which to stay away}, kept between runs."""
    name, retry_same_day = "pages", False

    def __init__(self, web, pace, shops, away, today):
        self._web, self._pace, self._shops, self._away, self._today = web, pace, frozenset(shops), away, today
        self._rules, self._gone = {}, set()

    def prices(self, wanted):
        answer = Answer()
        for w in wanted:
            host = split_url(w.id)[0]
            if host in self._gone:
                continue
            try:
                offer = find_offer(self._page(w.id), w.currency, w.sku)
                answer.offers[w.item] = offer
            except Gone as e:
                self._gone.add(host)
                answer.notes.append(str(e))
            except (NoPrice, FetchError) as e:
                answer.notes.append(f"{w.item[0]}/{w.item[1]}: {e}")
        return answer

    def _page(self, url):
        for _ in range(MOST_REDIRECTS + 1):
            host, path = split_url(url)
            self._permitted(host, path)
            answer = self._get(url, host, self._rules[host].delay)
            if answer.status in (301, 302, 303, 307, 308):
                url = urljoin(url, answer.headers.get("location", ""))
                continue
            if answer.status != 200:
                raise NoPrice(f"the page answered with status {answer.status}")
            return answer.body.decode("utf-8", "replace")
        raise NoPrice("too many redirects")

    def _permitted(self, host, path):
        """Runs again for every redirect."""
        if forbidden(host):
            raise NoPrice("this shop forbids automated access to its pages; use its official API")
        if host not in self._shops:
            raise NoPrice("leads to a host whose terms the config does not confirm")
        if self._away.get(host, "") > self._today.isoformat():
            raise Gone(f"{host}: asked us to stay away; next visit {self._away[host]}")
        if host not in self._rules:
            self._rules[host] = self._robots(host)
        rules = self._rules[host]
        if rules is NOTHING:
            raise Gone(f"{host}: robots.txt cannot be read or refuses everything, so nothing is fetched")
        if rules.delay > PATIENCE:
            raise Gone(f"{host}: asks for {rules.delay:.0f} s between requests, so it is not visited")
        if not rules.allows(path):
            raise NoPrice("robots.txt forbids this page")

    def _robots(self, host):
        """Redirects are followed, as the RFC asks, but not to a shop that forbids robots."""
        url = f"https://{host}/robots.txt"
        for _ in range(MOST_REDIRECTS + 1):
            at = split_url(url)[0]
            if forbidden(at):
                return NOTHING
            try:
                answer = self._get(url, at, 0, SIZE_LIMIT, True)
            except FetchError:
                return NOTHING
            if answer.status not in (301, 302, 303, 307, 308):
                return from_answer(answer.status, answer.body, ROBOT_NAME)
            url = urljoin(url, answer.headers.get("location", ""))
        return NOTHING

    def _get(self, url, host, delay, limit=None, cut=False):
        self._pace.wait(host, max(SLOWEST_DELAY, delay))
        try:
            answer = self._web.request(url, headers={"Accept": "text/plain" if cut else "text/html"}, cut=cut, **({"limit": limit} if limit else {}))
        finally:
            self._pace.done(host)
        if answer.status in REFUSALS:
            days = min(max(REFUSALS[answer.status], retry_days(answer.headers.get("retry-after", ""))), LONGEST_AWAY)
            self._away[host] = (self._today + dt.timedelta(days)).isoformat()
            raise Gone(f"{host}: refused with status {answer.status}; staying away until {self._away[host]}")
        return answer


def retry_days(value):
    """Whole days, rounded up, from a Retry-After in seconds. A date is ignored: the default applies."""
    return -(-int(value) // 86_400) if value.isascii() and value.isdigit() and len(value) < 9 else 0
