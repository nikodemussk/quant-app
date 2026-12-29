"""How much a series of daily results proves."""
import math
from dataclasses import dataclass
from statistics import NormalDist

from .position import TRADING_DAYS

LAGS = 20  # a month of overlap between results that share a position


@dataclass(frozen=True)
class Evidence:
    days: int
    yearly_return: float
    yearly_volatility: float
    low: float      # confidence limits of the yearly return
    high: float
    worst_fall: float

    @property
    def sharpe(self):
        return self.yearly_return / self.yearly_volatility if self.yearly_volatility > 0 else 0.0

    @property
    def verdict(self):
        return "supported" if self.low > 0 else "refuted" if self.high < 0 else "not settled"


def weigh(results, confidence=0.95):
    """Mean and its interval, allowing for days that resemble each other (Newey-West)."""
    n, mean = len(results), sum(results) / len(results)
    off = [r - mean for r in results]
    variance = sum(x * x for x in off) / n
    long_run = variance + 2 * sum((1 - k / (LAGS + 1)) * sum(off[i] * off[i - k] for i in range(k, n)) / n for k in range(1, LAGS + 1))
    error = math.sqrt(max(long_run, 0.0) / n) * NormalDist().inv_cdf(0.5 + confidence / 2)
    return Evidence(n, mean * TRADING_DAYS, math.sqrt(variance * TRADING_DAYS), (mean - error) * TRADING_DAYS,
                    (mean + error) * TRADING_DAYS, _worst_fall(results))


def _worst_fall(results):
    value = peak = 1.0
    worst = 0.0
    for r in results:
        value *= 1 + r
        peak = max(peak, value)
        worst = max(worst, 1 - value / peak)
    return worst
