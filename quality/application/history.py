"""Test 1: choose among rules on published portfolios in the training years, then test the choice once."""
from ..domain.evidence import regress, weigh_months
from ..domain.sorts import CANDIDATES, FORMS, SORTS, SortCosts

TRAINING = ((1963, 7), (2014, 12))
TEST = ((2015, 1), (2026, 10))
TESTS = 2  # one chosen rule for each form


def load_months(archive):
    """[(month, {sort: {"good", "bad"}, "market"})] for the months every sort has."""
    tables, factors = {s: archive.table(s.file) for s in SORTS}, archive.factors()
    out = []
    for month, excess in sorted(factors["Mkt-RF"].items()):
        if all(month in tables[s][side] for s in SORTS for side in (s.good, s.bad)):
            row = {s.name: {"good": tables[s][s.good][month], "bad": tables[s][s.bad][month]} for s in SORTS}
            out.append((month, {**row, "market": excess + factors["RF"][month], "excess": excess}))
    return out


def within(months, period):
    return [m for m in months if period[0] <= m[0] <= period[1]]


def results(months, rule, form, costs=SortCosts()):
    return [FORMS[form](row, rule, costs) for _, row in months]


def choose(months, form):
    """The candidate with the best return per unit of risk after costs in training, and everyone's results."""
    training = within(months, TRAINING)
    found = {rule: results(training, rule, form) for rule in CANDIDATES}
    return max(found, key=lambda r: weigh_months(found[r]).sharpe), found


def market_part(months, series):
    """(yearly return left after the market's part, market beta)"""
    rest, beta = regress(series, [row["excess"] for _, row in months])
    return rest * 12, beta
