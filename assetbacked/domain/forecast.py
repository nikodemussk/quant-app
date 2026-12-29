"""Charge-offs one or more quarters ahead. A quarter is the number year * 4 + (0 to 3)."""
import math
from dataclasses import dataclass

from .regression import fit

LAGS = 4


def quarter(year, number):
    return year * 4 + number - 1


def quarter_name(q):
    return f"{q // 4} Q{q % 4 + 1}"


def quarterly(daily):
    """{date: value} at quarter starts -> {quarter: value}"""
    return {quarter(d.year, (d.month + 2) // 3): v for d, v in daily.items()}


def quarterly_mean(monthly):
    """Mean of the months published; a quarter with fewer than two is left out."""
    months = {}
    for d, v in monthly.items():
        months.setdefault(quarter(d.year, (d.month + 2) // 3), []).append(v)
    return {q: sum(v) / len(v) for q, v in months.items() if len(v) >= 2}


@dataclass(frozen=True)
class Model:
    """target[t + horizon - 1] - target[t - 1] explained by the last known quarterly changes of target and leader (if any)."""
    horizon: int = 1
    uses_leader: bool = True

    def inputs(self, t, target, leader):
        """What is known when the figure for quarter t - 1 comes out. None if something is missing."""
        series = (target, leader) if self.uses_leader else (target,)
        if any(q not in s for s in series for q in (t - 1, t - 2)):
            return None
        return (1.0,) + tuple(s[t - 1] - s[t - 2] for s in series)

    def cases(self, target, leader, first, last):
        """[(quarter forecast, inputs, last known value, outcome)] for outcomes in first..last"""
        out = []
        for q in range(first, last + 1):
            t = q - self.horizon + 1
            x = self.inputs(t, target, leader)
            if x is not None and q in target:
                out.append((q, x, target[t - 1], target[q]))
        return out

    def estimate(self, cases):
        return fit([x for _, x, _, _ in cases], [y - known for _, _, known, y in cases], self.lags)

    @property
    def lags(self):
        return LAGS + self.horizon - 1


def errors(cases, coefficients):
    """{quarter: outcome less forecast}. No coefficients: the naive forecast, no change."""
    return {q: y - known - sum(c.value * v for c, v in zip(coefficients, x)) for q, x, known, y in cases}


def root_mean_square(values):
    values = list(values)
    return math.sqrt(sum(v * v for v in values) / len(values))
