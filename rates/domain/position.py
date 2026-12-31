"""From a view to a position in DV01: sized by risk, changed once a week, charged for every trade and roll."""
import math
from dataclasses import dataclass

from .rules import LOOKBACK

TRADING_DAYS = 252
ROLL_MONTHS = (3, 6, 9, 12)


@dataclass(frozen=True)
class Contract:
    name: str
    half_tick: float  # USD
    dv01: float       # USD per contract, set low on purpose: more contracts for the same risk
    fees: float = 2.0  # USD a side

    @property
    def cost(self):
        """One side, in bp of yield."""
        return (self.half_tick + self.fees) / self.dv01


CONTRACTS = (Contract("ZT", 7.8125, 35), Contract("ZF", 3.90625, 40), Contract("ZN", 7.8125, 55), Contract("ZB", 15.625, 100))
FLAT = (0.0,) * len(CONTRACTS)


@dataclass(frozen=True)
class Policy:
    volatility_target: float = 0.10  # a year, of capital
    volatility_days: int = 60
    max_dv01: float = 0.0030         # of capital per bp, all tenors added without sign
    decision_weekday: int = 2        # Wednesday
    delay: int = 2                   # trading days from the curve used to the close traded at
    cost_multiple: float = 1.0
    financing_spread: float = 0.0    # extra yearly cost of every notional held, long or short

    def size(self, view, known):
        """DV01 per tenor as a fraction of capital, from the days known."""
        recent = known[-self.volatility_days:]
        if view is None or len(recent) < self.volatility_days:
            return FLAT
        gross = sum(abs(u) for u in view.direction)
        moves = [sum(u * r for u, r in zip(view.direction, d.returns)) for d in recent]
        volatility = math.sqrt(sum(m * m for m in moves) / len(moves) * TRADING_DAYS)
        if gross == 0 or volatility == 0:
            return FLAT
        scale = view.conviction * min(self.volatility_target / volatility, self.max_dv01 / gross)
        return tuple(scale * u for u in view.direction)

    def trading_cost(self, change):
        return self.cost_multiple * sum(abs(x) * c.cost for x, c in zip(change, CONTRACTS))


@dataclass(frozen=True)
class Result:
    net: float       # return on capital after costs
    costs: float
    position: tuple  # DV01 held over the day


def daily_results(rule, days, policy=Policy()):
    """{date: Result}. A rule only ever receives days up to its decision day; the trade follows `delay` closes later."""
    out, held, orders = {}, FLAT, {}
    for i, day in enumerate(days):
        earned, cost, over = sum(x * r for x, r in zip(held, day.returns)), 0.0, held
        if i:
            notional = sum(abs(x) / d for x, d in zip(held, days[i - 1].dv01))
            cost += notional * policy.financing_spread * (day.date - days[i - 1].date).days / 365
            if day.date.month != days[i - 1].date.month and day.date.month in ROLL_MONTHS:
                cost += 2 * policy.trading_cost(held)
        if i in orders:
            new = orders.pop(i)
            cost += policy.trading_cost(tuple(a - b for a, b in zip(new, held)))
            held = new
        out[day.date] = Result(earned - cost, cost, over)
        if day.date.weekday() == policy.decision_weekday:
            known = days[max(0, i + 1 - LOOKBACK):i + 1]
            orders[i + policy.delay] = policy.size(rule.view(known), known)
    return out
