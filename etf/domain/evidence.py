"""How much a handful of days proves, and how a setting is chosen."""
import math
from dataclasses import dataclass


def _t_tail(t, df):
    """P(T > t) for t >= 0, exactly, for a whole number of degrees of freedom."""
    theta, c2 = math.atan(t / math.sqrt(df)), df / (df + t * t)
    if df % 2:
        term = total = math.sqrt(c2) if df > 1 else 0.0
        for k in range(3, df - 1, 2):
            term *= c2 * (k - 1) / k
            total += term
        inside = 2 / math.pi * (theta + math.sin(theta) * total)
    else:
        term = total = 1.0
        for k in range(2, df - 1, 2):
            term *= c2 * (k - 1) / k
            total += term
        inside = math.sin(theta) * total
    return (1 - inside) / 2


def t_quantile(p, df):
    low, high = 0.0, 1e5
    for _ in range(200):
        middle = (low + high) / 2
        low, high = (middle, high) if _t_tail(middle, df) > 1 - p else (low, middle)
    return high


@dataclass(frozen=True)
class Evidence:
    days: int
    mean: float
    low: float
    high: float

    @property
    def verdict(self):
        return "supported" if self.low > 0 else "refuted" if self.high < 0 else "not settled"


def weigh(daily, confidence=0.95):
    n, mean = len(daily), sum(daily) / len(daily)
    if n < 2:
        return Evidence(n, mean, -math.inf, math.inf)
    error = math.sqrt(sum((x - mean) ** 2 for x in daily) / (n - 1) / n) * t_quantile(0.5 + confidence / 2, n - 1)
    return Evidence(n, mean, mean - error, mean + error)


def best(candidates, daily_net, enough):
    """The candidate with the highest mean among those that traded enough; the first one on a tie; None if none did."""
    allowed = [c for c in candidates if enough(c)]
    return max(allowed, key=lambda c: sum(daily_net(c)) / len(daily_net(c)), default=None)
