"""Test 2: rules on single companies, with yearly returns made from what the companies report about themselves."""
import datetime as dt
from dataclasses import dataclass

from ..domain.departure import known_in_time, left_on, unreadable_because
from ..domain.evidence import correlation, regress
from ..domain.holding import Costs, leg_year, long_net, spread_net, without
from ..domain.ranking import RULES, Accounts, Known, fifths
from ..domain.returns import ACQUIRED, CENTRAL, FAILED, UNCLEAR, yearly_return

YEARS = tuple(range(2011, 2025))  # formation at the end of June; the last year ends in June 2025
SMALLEST = 500e6                  # dollars held by outsiders, a year before formation
ABSURD = 100                      # a float of more than this many times total assets is taken as a wrong scale
FINANCE = range(6000, 7000)       # banks, insurers, property: gross profit and debt mean something else there
TRIES = 2 * len(RULES)            # each rule against its worst fifth, and long only against all companies


@dataclass(frozen=True)
class Year:
    """What could be known at formation, and how each company then did: a return, or the reason why there is none."""
    formed: int
    companies: dict
    outcomes: dict
    sizes: dict

    @property
    def readable(self):
        return {c: r for c, r in self.outcomes.items() if not isinstance(r, str)}


def june_end(year):
    return dt.date(year, 6, 30)


def newest_formation(today):
    """The last end of June that has passed."""
    return today.year if today > june_end(today.year) else today.year - 1


def growth(before, after, cik):
    return after[cik] / before[cik] if cik in before and cik in after else None


def average_growth(before, after, cik):
    """From diluted counts, or basic ones where a year of the diluted is missing."""
    return next((g for b, a in zip(before, after) if (g := growth(b, a, cik)) is not None), None)


class Panel:
    """Builds the years one by one from the two archives."""

    def __init__(self, frames, companies, today):
        self._frames, self._companies, self._today = frames, companies, today
        self._kept = {}

    def _once(self, what, year):
        if (what, year) not in self._kept:
            self._kept[what, year] = getattr(self._frames, what)(year)
        return self._kept[what, year]

    def _filings(self, cik):
        found = self._companies.company(cik)
        return found["filings"] if found else ()

    def _industry(self, cik):
        found = self._companies.company(cik)
        return int(found["sic"]) if found and str(found.get("sic") or "").isdigit() else 0

    def eligible(self, formed):
        """{company: Known}: only facts of reports filed before the end of June of the formation year."""
        floats, now, before = self._once("floats", formed - 1), self._once("accounts", formed - 1), self._once("accounts", formed - 2)
        out = {}
        for cik, (value, accession) in floats.items():
            if value < SMALLEST or cik not in now or value > ABSURD * (now[cik].assets or 0):
                continue
            if self._industry(cik) not in FINANCE and known_in_time(self._filings(cik), accession, formed):
                out[cik] = Known(now[cik], before.get(cik, Accounts()), value)
        return out

    def outcome(self, cik, formed):
        """A yearly return, the reason why there is none, or None if the company had already left by the formation day."""
        start, end = (self._once("floats", y).get(cik) for y in (formed, formed + 1))
        if start and end:
            (b0, a0), (b1, a1) = self._once("shares", formed), self._once("shares", formed + 1)
            paid = [self._once("dividends", y).get(cik, 0.0) for y in (formed, formed + 1)]
            return yearly_return(start[0], end[0], growth(b0, b1, cik), average_growth(a0, a1, cik), sum(paid) / 2)
        return unreadable_because(self._filings(cik), june_end(formed), june_end(formed + 1), self._today)

    def year(self, formed):
        companies = self.eligible(formed)
        outcomes = {c: o for c in companies if (o := self.outcome(c, formed)) is not None}
        return Year(formed, {c: companies[c] for c in outcomes}, outcomes, {c: companies[c].float_value for c in outcomes})

    def describe(self, cik):
        return self._companies.company(cik) or {"tickers": [], "name": str(cik)}

    def listed_now(self, cik):
        return left_on(self._filings(cik), self._today) is None


def average(year):
    readable = year.readable
    return sum(readable.values()) / len(readable)


def filled(year, names, assumption, held_long):
    """{company: return}, with the assumption in place of what is unknown."""
    mean, out = average(year), {}
    for c in names:
        r = year.outcomes[c]
        value = assumption.value(r, mean, held_long) if isinstance(r, str) else r
        if value is not None:
            out[c] = value
    return out


def gone(year, names):
    return {c for c in names if year.outcomes[c] in (ACQUIRED, FAILED, UNCLEAR)}


@dataclass(frozen=True)
class RuleYear:
    spread: float     # best against worst fifth, after costs
    long: float       # best fifth, after costs
    over_all: float   # best fifth after costs, less every company with a score, held at no cost
    gross: float      # best against worst fifth, before costs
    traded: float     # dollars traded per dollar of a leg, mean of the two legs


def run(years, rule, assumption=CENTRAL, costs=Costs()):
    out, held_long, held_short = {}, {}, {}
    for year in years:
        scores = rule.scores(year.companies)
        best, worst = fifths(scores)
        long = leg_year(best, filled(year, best, assumption, True), held_long)
        short = leg_year(worst, filled(year, worst, assumption, False), held_short)
        # The yardstick never gets the harsh treatment: harshness is for what the rule holds.
        everyone = filled(year, scores, CENTRAL if not assumption.dropped else assumption, True)
        net = long_net(long, costs)
        out[year.formed] = RuleYear(spread_net(long, short, costs), net, net - sum(everyone.values()) / len(everyone),
                                    long.gross - short.gross, (long.traded + short.traded) / 2)
        held_long, held_short = without(long, gone(year, best)), without(short, gone(year, worst))
    return out


def market_years(factors, years=YEARS):
    """{formation year: (market return, excess over bills)} from July to June."""
    out = {}
    for y in years:
        months = [(y, m) for m in range(7, 13)] + [(y + 1, m) for m in range(1, 7)]
        market = bills = 1.0
        for m in months:
            market *= 1 + factors["Mkt-RF"][m] + factors["RF"][m]
            bills *= 1 + factors["RF"][m]
        out[y] = (market - 1, market - bills)
    return out


def beta(results, market):
    return regress(results, [market[y][1] for y in market])[1]


# Checks of the returns themselves, made before any rule is run

def against_market(years, market):
    """[(formation year, companies, mean return weighted by size, plain mean, market)] over readable companies."""
    rows = []
    for year in years:
        r = year.readable
        total = sum(year.sizes[c] for c in r)
        rows.append((year.formed, len(r), sum(year.sizes[c] * r[c] for c in r) / total, average(year), market[year.formed][0]))
    return rows


def against_buybacks(years, frames):
    """[(price change by our method, change in the average price the company paid for its own shares)].

    Ours includes dividends. Prices that more than doubled or halved by a factor of 2.5 are left out: these prices ignore splits."""
    pairs = []
    for year in years:
        before, after = frames.buyback_prices(year.formed), frames.buyback_prices(year.formed + 1)
        for c in year.readable:
            if c in before and c in after and 0.4 < after[c] / before[c] < 2.5:
                pairs.append((year.readable[c], after[c] / before[c] - 1))
    return pairs


def summary(pairs):
    """(count, correlation, median absolute gap, mean gap)"""
    gaps = sorted(abs(a - b) for a, b in pairs)
    return len(pairs), correlation(*zip(*pairs)), gaps[len(gaps) // 2], sum(a - b for a, b in pairs) / len(pairs)
