"""From a view to a position: sized by risk, changed once a week, charged for every trade."""
import math
from dataclasses import dataclass

TRADING_DAYS = 252


@dataclass(frozen=True)
class RiskPolicy:
    volatility_target: float = 0.10   # a year, of capital
    volatility_days: int = 60
    max_exposure: float = 1.0         # never more than the capital: no borrowing
    cost_per_side: float = 0.0010     # of the amount traded: spread, slippage and commission
    decision_weekday: int = 2         # Wednesday; traded at the next day's settlement

    def exposure(self, view, past_returns):
        recent = past_returns[-self.volatility_days:]
        if view is None or len(recent) < self.volatility_days:
            return 0.0
        volatility = math.sqrt(sum(r * r for r in recent) / len(recent) * TRADING_DAYS)
        return view * min(self.max_exposure, self.volatility_target / volatility) if volatility > 0 else 0.0


def daily_results(rule, weather, returns, rolls, policy):
    """{date: return on capital after costs}.

    A view formed on day t uses returns up to t, is traded at the settlement of t+1 and first earns the return of t+2."""
    out, exposure, pending = {}, 0.0, None
    days = sorted(returns)
    history = [returns[d] for d in days]
    for i, day in enumerate(days):
        earned = exposure * returns[day]
        cost = 2 * abs(exposure) * policy.cost_per_side if day in rolls else 0.0
        if pending is not None:
            cost += abs(pending - exposure) * policy.cost_per_side
            exposure, pending = pending, None
        out[day] = earned - cost
        if day.weekday() == policy.decision_weekday:
            pending = policy.exposure(rule.view(day, weather, history[:i + 1]), history[:i + 1])
    return out
