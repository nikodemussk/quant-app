"""The tests of docs/STATEMENTS.md: identities on real data, a replay of one company, and how often healthy companies get the same warnings."""
import collections
import datetime as dt
from dataclasses import dataclass

from ..domain.identities import all_checks, cause
from ..domain.statement import Company
from .analysis import judge
from .ports import Listing, NoStatements

TWO_YEARS = dt.timedelta(730)
FIRST_DAY = dt.date(2011, 1, 1)
LAST_HEALTHY_DAY = dt.date(2024, 12, 29)
REPORTS = ("10-K", "10-Q", "20-F")


@dataclass(frozen=True)
class Reading:
    """What the tool said on the day of one filing."""
    listing: Listing
    day: dt.date
    letter: str | None
    warnings: frozenset
    healthy: bool
    failing: bool   # bankrupt within 24 months


def identities(archive, table):
    """{ticker: [(check, cause or None if it holds)]}, {ticker: why there is nothing}"""
    out, failed = {}, {}
    for listing in table.listings():
        try:
            book = archive.facts(listing.cik)
        except NoStatements as e:
            failed[listing.ticker] = str(e)
            continue
        out[listing.ticker] = [(c, None if c.holds else cause(c, book)) for c in all_checks(book, Company(book))]
    return out, failed


def filing_days(book, first, last):
    """{day: form} of annual and quarterly reports, without corrections."""
    return {day: form for day, form in sorted(book.filings().values()) if form in REPORTS and first <= day <= last}


def replay(archive, listing, first, last):
    """[(form, Analysis)] on the day of each report, knowing only what was filed by then."""
    profile, book = archive.profile(listing.cik), archive.facts(listing.cik)
    return [(form, judge(listing, profile, book.as_of(day), day)) for day, form in filing_days(book, first, last).items()]


def readings(archive, table, last=dt.date.max):
    out = []
    for listing in table.listings():
        try:
            history = replay(archive, listing, FIRST_DAY, last)
        except NoStatements:
            continue
        for _, a in history:
            failing = listing.bankrupt is not None and dt.timedelta(0) <= listing.bankrupt - a.day <= TWO_YEARS
            gone = listing.bankrupt is not None and a.day > listing.bankrupt
            out.append(Reading(listing, a.day, a.grade.letter, frozenset(a.codes), not failing and not gone and a.day <= LAST_HEALTHY_DAY, failing))
    return out


def pattern_of(analyses):
    """Every warning raised on at least half of these filings."""
    counts = collections.Counter(code for a in analyses for code in a.codes)
    return frozenset(code for code, n in counts.items() if 2 * n >= len(analyses))


@dataclass(frozen=True)
class Rate:
    hits: int
    filings: int
    companies_hit: int
    companies: int
    low: float
    high: float

    @property
    def share(self):
        return self.hits / self.filings if self.filings else 0.0


def rate(rows, test, choices, tries=2000):
    """Share of filings that pass the test, with a 95% interval from resampling whole companies. choices: like random.choices."""
    by_company = collections.defaultdict(lambda: [0, 0])
    for r in rows:
        by_company[r.listing.ticker][0] += test(r)
        by_company[r.listing.ticker][1] += 1
    counts = list(by_company.values())
    shares = []
    for _ in range(tries if counts else 0):
        sample = choices(counts, k=len(counts))
        shares.append(sum(h for h, _ in sample) / sum(n for _, n in sample))
    shares.sort()
    low, high = (shares[int(0.025 * tries)], shares[int(0.975 * tries) - 1]) if shares else (0.0, 0.0)
    return Rate(sum(h for h, _ in counts), sum(n for _, n in counts), sum(h > 0 for h, _ in counts), len(counts), low, high)
