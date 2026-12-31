"""How much a series of daily results proves, and how good the best of several worthless rules would look."""
import math
from dataclasses import dataclass
from statistics import NormalDist

TRADING_DAYS = 252
LAGS = 20  # a month of overlap between results that share a position


@dataclass(frozen=True)
class Evidence:
    days: int
    yearly_return: float
    yearly_volatility: float
    low: float   # confidence limits of the yearly return
    high: float
    worst_fall: float

    @property
    def sharpe(self):
        return self.yearly_return / self.yearly_volatility if self.yearly_volatility > 0 else 0.0

    @property
    def verdict(self):
        return "supported" if self.low > 0 else "refuted" if self.high < 0 else "not settled"


def weigh(results, tries=1, confidence=0.95):
    """Mean and its interval, allowing for days that resemble each other (Newey-West) and for the number of rules tried (Bonferroni)."""
    n = len(results)
    mean = sum(results) / n
    off = [r - mean for r in results]
    variance = sum(x * x for x in off) / n
    long_run = variance + 2 * sum((1 - k / (LAGS + 1)) * sum(a * b for a, b in zip(off[k:], off)) / n for k in range(1, LAGS + 1))
    error = math.sqrt(max(long_run, 0.0) / n) * NormalDist().inv_cdf(1 - (1 - confidence) / tries / 2)
    return Evidence(n, mean * TRADING_DAYS, math.sqrt(variance * TRADING_DAYS), (mean - error) * TRADING_DAYS,
                    (mean + error) * TRADING_DAYS, _worst_fall(results))


def best_of_worthless(tries, days):
    """Expected highest Sharpe ratio among independent rules without any edge."""
    normal, step = NormalDist(), 0.001
    grid = [-8 + step * i for i in range(int(16 / step))]
    expected = sum(x * tries * normal.cdf(x) ** (tries - 1) * normal.pdf(x) * step for x in grid)
    return expected * math.sqrt(TRADING_DAYS / days)


def correlation(a, b):
    ma, mb = sum(a) / len(a), sum(b) / len(b)
    return (sum((x - ma) * (y - mb) for x, y in zip(a, b))
            / math.sqrt(sum((x - ma) ** 2 for x in a) * sum((y - mb) ** 2 for y in b)))


def _worst_fall(results):
    value = peak = 1.0
    worst = 0.0
    for r in results:
        value *= 1 + r
        peak = max(peak, value)
        worst = max(worst, 1 - value / peak)
    return worst
