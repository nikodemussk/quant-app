"""Use cases: build the market once, choose a rule on the training years, test it, compare it, and check the data."""
import datetime as dt

from ..domain.evidence import correlation, weigh
from ..domain.market import DAYS_A_YEAR, TENORS, build_days, financing
from ..domain.position import Policy, daily_results
from ..domain.rules import CANDIDATES

TRAINING = (dt.date(1987, 1, 1), dt.date(2009, 12, 31))
TEST = (dt.date(2010, 1, 1), dt.date(2026, 12, 24))
TURN = dt.date(2020, 8, 4)  # the lowest 10-year yield: the bull market ends
SHORTER = {2: 1, 5: 3, 10: 7, 30: 20}  # the neighbour that gives the slope for the roll-down in the check


def load_market(curve_archive, rate_archive):
    curves, funds = curve_archive.curves(), rate_archive.funds_rate()
    return build_days({d: c for d, c in curves.items() if d in funds}, funds)


def run(days, rule, period, policy=Policy()):
    """Daily results inside the period. Positions are carried in from before it; no later day is ever visible."""
    first, last = period
    return {d: r for d, r in daily_results(rule, [x for x in days if x.date <= last], policy).items() if d >= first}


def net(results):
    return [r.net for r in results.values()]


def choose(days, candidates=CANDIDATES, period=TRAINING):
    """The candidate with the best return per unit of risk in training, and every candidate's results."""
    results = {rule: run(days, rule, period) for rule in candidates}
    return max(results, key=lambda rule: weigh(net(results[rule])).sharpe), results


def against(results, benchmark):
    """Daily difference from a benchmark, and how alike the two are."""
    a, b = net(results), net(benchmark)
    return weigh([x - y for x, y in zip(a, b)]), correlation(a, b)


def check_returns(days, rate_archive, years):
    """The model's excess returns against ones made from another source and another formula: (days, correlation, gap a year)."""
    i, funds = TENORS.index(years), rate_archive.funds_rate()
    own, near = rate_archive.par_yields(years), rate_archive.par_yields(SHORTER[years])
    model, other = [], []
    for before, day in zip(days, days[1:]):
        if not all(d in y for d in (before.date, day.date) for y in (own, near)) or before.date not in funds:
            continue
        gap = (day.date - before.date).days
        slope = (own[day.date] - near[day.date]) / (years - SHORTER[years])
        price = annuity_price(own[before.date], own[day.date] - slope * gap / DAYS_A_YEAR, years, gap / DAYS_A_YEAR)
        other.append(price - 1 - financing(funds[before.date], gap))
        model.append(day.returns[i] * before.dv01[i])
    return len(model), correlation(model, other), (sum(model) - sum(other)) / len(model) * 252


def annuity_price(coupon, yield_, years, elapsed):
    """Textbook price, accrued interest included, from one half-yearly compounded yield."""
    v = 1 / (1 + yield_ / 2)
    coupons = coupon / yield_ * (1 - v ** (2 * years)) if yield_ else coupon * years
    return (coupons + v ** (2 * years)) * (1 + yield_ / 2) ** (2 * elapsed)
