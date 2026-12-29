"""Checks that real statements must pass. Only sides that were reported separately are compared: a derived number cannot confirm itself."""
import statistics
from dataclasses import dataclass

from .lines import CASH_CHANGES, CURRENCY_EFFECTS
from .periods import ONE_DAY

RELATIVE, ABSOLUTE = 0.001, 1e6


@dataclass(frozen=True)
class Check:
    name: str
    end: object
    left_terms: tuple   # (sign, fact)
    right_terms: tuple

    @property
    def left(self):
        return total(self.left_terms)

    @property
    def right(self):
        return total(self.right_terms)

    @property
    def facts(self):
        return tuple(f for _, f in self.left_terms + self.right_terms)

    @property
    def gap(self):
        return self.left - self.right

    @property
    def holds(self):
        return equal(self.left, self.right)


def total(terms):
    return sum(sign * f.value for sign, f in terms)


def equal(a, b):
    return abs(a - b) <= max(RELATIVE * max(abs(a), abs(b)), ABSOLUTE)


def newest(book, tag, start, end):
    versions = book.versions(tag, start, end)
    return versions[-1] if versions else None


def check(name, end, left, right):
    """left and right: lists of (sign, fact)."""
    return Check(name, end, tuple(left), tuple(right))


def balance_checks(book, company):
    for s in company.trailing or company.years:
        assets, total = newest(book, "Assets", None, s.end), newest(book, "LiabilitiesAndStockholdersEquity", None, s.end)
        if assets and total:
            yield check("assets = liabilities and equity", s.end, [(1, assets)], [(1, total)])
        debts, equity = newest(book, "Liabilities", None, s.end), s["total_equity"]
        if assets and debts and equity:
            other = s["temporary_equity"]
            owners = equity.sources + (other.sources if other else ())
            yield check("assets = liabilities + equity + minority", s.end, [(1, assets)], [(1, debts)] + [(1, f) for f in owners])


def quarter_checks(book, company, tags):
    """Quarters against the nine months and the year, tag by tag, with figures as last reported."""
    for y in company.fiscal_years:
        quarters = y.quarters()
        if len(quarters) < 3 or [i for i, _, _ in quarters[:3]] != [0, 1, 2]:
            continue
        for tag in tags:
            parts = [newest(book, tag, s, e) for _, s, e in quarters]
            nine = newest(book, tag, y.start, quarters[2][2])
            if nine and all(parts[:3]):
                yield check("Q1 + Q2 + Q3 = nine months", quarters[2][2], [(1, p) for p in parts[:3]], [(1, nine)])
            year = newest(book, tag, y.start, y.end) if y.closed else None
            if year and len(parts) == 4 and all(parts):
                yield check("four reported quarters = year", y.end, [(1, p) for p in parts], [(1, year)])


def cash_checks(book, company):
    flows = [f"NetCashProvidedByUsedIn{kind}Activities" for kind in ("Operating", "Investing", "Financing")]
    for y in company.fiscal_years:
        for end in y.ends:
            for tag, with_currency, balance in CASH_CHANGES:
                change = newest(book, tag, y.start, end)
                if not change:
                    continue
                parts = [newest(book, t, y.start, end) for t in flows]
                effect = next((f for f in (newest(book, t, y.start, end) for t in CURRENCY_EFFECTS) if f), None)
                if all(parts):
                    yield check("operating + investing + financing + currency = change in cash", end,
                                [(1, p) for p in parts] + ([(1, effect)] if effect and with_currency else []), [(1, change)])
                closing, opening = newest(book, balance, None, end), newest(book, balance, None, y.start - ONE_DAY)
                if closing and opening:
                    extra = [] if with_currency or not effect else [(1, effect)]
                    yield check("change in cash = closing - opening", end, [(1, closing), (-1, opening)], [(1, change)] + extra)
                break


QUARTER_TAGS = ("NetIncomeLoss", "ProfitLoss", "Revenues", "RevenueFromContractWithCustomerExcludingAssessedTax", "SalesRevenueNet", "GrossProfit")


def all_checks(book, company):
    return [c for checks in (balance_checks(book, company), quarter_checks(book, company, QUARTER_TAGS), cash_checks(book, company)) for c in checks]


def cause(c, book):
    """Why a check may have missed: a guess by rules, in this order."""
    scale = abs(c.left / c.right) if c.right else 0
    if any(abs(scale / k - 1) < 0.02 or abs(scale * k - 1) < 0.02 for k in (1e3, 1e6)):
        return "wrong scale in a filing"
    if c.right and -1.02 < c.left / c.right < -0.98:
        return "sign reversed"
    if original_holds(c, book):
        return "one side restated later"
    if len({f.accession for f in c.facts}) > 1 and filed_apart(c) > 120:
        return "sides from different filings"
    if c.name.startswith("operating"):
        return "currency effect or discontinued operations shown separately"
    if c.name.startswith("assets"):
        return "part of equity or liabilities under another tag"
    if c.name.startswith("change in cash"):
        return "cash held for sale or a changed definition of cash"
    return "unexplained"


def filed_apart(c):
    days = [f.filed.toordinal() for f in c.facts]
    return max(days) - statistics.median(days)


def original_holds(c, book):
    """Does it hold with every figure as first filed?"""
    def first(terms):
        return tuple((sign, book.versions(f.tag, f.start, f.end)[0]) for sign, f in terms)
    return equal(total(first(c.left_terms)), total(first(c.right_terms)))
