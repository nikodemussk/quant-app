"""How much a series of results proves: many months (Newey-West) or a few years (Student's t)."""
import math
from dataclasses import dataclass
from statistics import NormalDist

MONTHS = 12
LAGS = 6  # months that may resemble each other


@dataclass(frozen=True)
class Evidence:
    count: int
    yearly: float      # mean a year
    volatility: float  # a year
    low: float         # confidence limits of the yearly mean
    high: float
    worst_fall: float

    @property
    def sharpe(self):
        return self.yearly / self.volatility if self.volatility > 0 else 0.0

    @property
    def verdict(self):
        return "supported" if self.low > 0 else "refuted" if self.high < 0 else "not settled"


def weigh_months(results, tries=1, confidence=0.95):
    """Yearly mean of monthly results; the interval allows for neighbouring months that move together and for the number of tries."""
    n = len(results)
    mean = sum(results) / n
    off = [r - mean for r in results]
    variance = sum(x * x for x in off) / n
    long_run = variance + 2 * sum((1 - k / (LAGS + 1)) * sum(a * b for a, b in zip(off[k:], off)) / n for k in range(1, LAGS + 1))
    error = math.sqrt(max(long_run, 0.0) / n) * NormalDist().inv_cdf(1 - (1 - confidence) / tries / 2)
    return Evidence(n, mean * MONTHS, math.sqrt(variance * MONTHS), (mean - error) * MONTHS, (mean + error) * MONTHS, worst_fall(results))


def weigh_years(results, tries=1, confidence=0.95):
    """The same for a handful of years, each counted as one independent observation: Student's t."""
    n = len(results)
    mean = sum(results) / n
    deviation = math.sqrt(sum((r - mean) ** 2 for r in results) / (n - 1))
    error = deviation / math.sqrt(n) * t_quantile(1 - (1 - confidence) / tries / 2, n - 1)
    return Evidence(n, mean, deviation, mean - error, mean + error, worst_fall(results))


def t_quantile(p, freedom):
    """The point that Student's t stays below with probability p > 1/2: bisection on the integrated density."""
    low, high = 0.0, 1000.0
    for _ in range(60):
        middle = (low + high) / 2
        low, high = (middle, high) if t_cdf(middle, freedom) < p else (low, middle)
    return (low + high) / 2


def t_cdf(x, freedom, steps=400):
    """Integrates over the angle with tan(angle) = x / sqrt(freedom), where the density is a power of a cosine."""
    scale = math.exp(math.lgamma((freedom + 1) / 2) - math.lgamma(freedom / 2)) / math.sqrt(math.pi)
    h = math.atan(x / math.sqrt(freedom)) / steps
    inside = sum((1 if i in (0, steps) else 4 if i % 2 else 2) * math.cos(i * h) ** (freedom - 1) for i in range(steps + 1))
    return 0.5 + scale * inside * h / 3


def detectable(volatility, years, tries=1, confidence=0.95, power=0.8):
    """The true yearly mean that would be found supported with the given probability."""
    return volatility / math.sqrt(years) * (t_quantile(1 - (1 - confidence) / tries / 2, years - 1) + NormalDist().inv_cdf(power))


def regress(ys, xs):
    """(intercept, slope) of a least-squares line; the slope on the market is the beta."""
    mx, my = sum(xs) / len(xs), sum(ys) / len(ys)
    slope = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sum((x - mx) ** 2 for x in xs)
    return my - slope * mx, slope


def correlation(a, b):
    ma, mb = sum(a) / len(a), sum(b) / len(b)
    return (sum((x - ma) * (y - mb) for x, y in zip(a, b))
            / math.sqrt(sum((x - ma) ** 2 for x in a) * sum((y - mb) ** 2 for y in b)))


def best_of_worthless(tries, years):
    """Expected highest Sharpe ratio among independent rules without any edge."""
    normal, step = NormalDist(), 0.001
    grid = [-8 + step * i for i in range(int(16 / step))]
    return sum(x * tries * normal.cdf(x) ** (tries - 1) * normal.pdf(x) * step for x in grid) / math.sqrt(years)


def worst_fall(results):
    value = peak = 1.0
    worst = 0.0
    for r in results:
        value *= 1 + r
        peak = max(peak, value)
        worst = max(worst, 1 - value / peak)
    return worst
