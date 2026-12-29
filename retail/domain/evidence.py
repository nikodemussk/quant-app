"""Slopes and means with intervals that allow for observations that move together and for spells that last."""
import math
from dataclasses import dataclass
from statistics import median


@dataclass(frozen=True)
class Slope:
    value: float
    low: float
    high: float
    error: float
    cases: int
    periods: int  # independent groups of cases: calendar quarters, months or years

    def verdict(self, expected):
        """Against the owner's claim: expected is +1 or -1, the sign the claim needs."""
        if self.low > 0 or self.high < 0:
            return "supported" if self.value * expected > 0 else "refuted"
        return "not settled"


def slope(rows, lags, confidence=0.95, within=False):
    """Least-squares slope of y on x from rows of (period, x, y), with an intercept.

    Cases of one period are treated as one cluster, and clusters up to `lags` periods apart may be related (Driscoll and Kraay). With one case a
    period this is Newey-West. within=True compares cases of the same period only."""
    rows = [r for r in rows if None not in r]
    if within:
        rows = _less_period_mean(rows)
    n = len(rows)
    mx, my = sum(r[1] for r in rows) / n, sum(r[2] for r in rows) / n
    spread = sum((x - mx) ** 2 for _, x, _ in rows)
    b = sum((x - mx) * (y - my) for _, x, y in rows) / spread
    scores = {}
    for t, x, y in rows:
        scores[t] = scores.get(t, 0.0) + (x - mx) * (y - my - b * (x - mx))
    return _interval(b, _long_run(scores, lags) / spread ** 2, n, len(scores), confidence)


def average(rows, lags, confidence=0.95):
    """Mean of y from rows of (period, y), with the same allowance."""
    n = len(rows)
    m = sum(y for _, y in rows) / n
    scores = {}
    for t, y in rows:
        scores[t] = scores.get(t, 0.0) + y - m
    return _interval(m, _long_run(scores, lags) / n ** 2, n, len(scores), confidence)


def _long_run(scores, lags):
    own = sum(s * s for s in scores.values())
    shared = sum((1 - k / (lags + 1)) * sum(s * scores.get(t - k, 0.0) for t, s in scores.items()) for k in range(1, lags + 1))
    return max(own + 2 * shared, 0.0)


def _interval(value, variance, cases, periods, confidence):
    error = math.sqrt(variance * periods / (periods - 1))
    reach = t_quantile(1 - (1 - confidence) / 2, periods - 1) * error
    return Slope(value, value - reach, value + reach, error, cases, periods)


def _less_period_mean(rows):
    groups = {}
    for t, x, y in rows:
        groups.setdefault(t, []).append((x, y))
    out = []
    for t, g in groups.items():
        if len(g) > 1:
            mx, my = sum(x for x, _ in g) / len(g), sum(y for _, y in g) / len(g)
            out += [(t, x - mx, y - my) for x, y in g]
    return out


def t_quantile(p, freedom):
    """Student's t, by bisection on its distribution function (integrated with Simpson's rule after t = sqrt(freedom) * tan(angle))."""
    def below(t):
        top, n = math.atan(t / math.sqrt(freedom)), 400
        h = top / n
        area = sum((1 if i in (0, n) else 4 if i % 2 else 2) * math.cos(i * h) ** (freedom - 1) for i in range(n + 1)) * h / 3
        scale = math.exp(math.lgamma((freedom + 1) / 2) - math.lgamma(freedom / 2)) / math.sqrt(math.pi)
        return 0.5 + scale * area
    low, high = 0.0, 1000.0
    for _ in range(60):
        middle = (low + high) / 2
        low, high = (middle, high) if below(middle) < p else (low, middle)
    return (low + high) / 2


def beyond(rows):
    """From rows of (period, x, y, z): (period, x, y) with everything taken out of x and y that moves in a straight line with z."""
    rows = [r for r in rows if None not in r]
    n, mz = len(rows), sum(r[3] for r in rows) / len(rows)
    spread = sum((r[3] - mz) ** 2 for r in rows)

    def left(i):
        m = sum(r[i] for r in rows) / n
        b = sum((r[3] - mz) * (r[i] - m) for r in rows) / spread
        return [r[i] - m - b * (r[3] - mz) for r in rows]
    return [(r[0], x, y) for r, x, y in zip(rows, left(1), left(2))]


def clamp(x, limit):
    return None if x is None else max(-limit, min(limit, x))


def thirds(rows):
    """Rows of (period, x, y) cut into lowest, middle and highest third of x: a list of three lists of y."""
    ordered = sorted((r for r in rows if None not in r), key=lambda r: r[1])
    n = len(ordered)
    return [[y for _, _, y in ordered[n * k // 3:n * (k + 1) // 3]] for k in range(3)]


def share(items, test):
    items = list(items)
    return sum(1 for i in items if test(i)) / len(items) if items else float("nan")


def middle(items):
    items = list(items)
    return median(items) if items else float("nan")
