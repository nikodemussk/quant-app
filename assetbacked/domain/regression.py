"""Least squares with errors that allow for neighbours resembling each other (Newey-West)."""
import math
from dataclasses import dataclass
from statistics import NormalDist

Z95 = NormalDist().inv_cdf(0.975)


@dataclass(frozen=True)
class Estimate:
    value: float
    error: float

    @property
    def low(self):
        return self.value - Z95 * self.error

    @property
    def high(self):
        return self.value + Z95 * self.error

    @property
    def sign(self):
        return "above zero" if self.low > 0 else "below zero" if self.high < 0 else "not settled"


def inverse(a):
    n = len(a)
    m = [list(row) + [float(i == j) for j in range(n)] for i, row in enumerate(a)]
    for i in range(n):
        p = max(range(i, n), key=lambda r: abs(m[r][i]))
        if abs(m[p][i]) < 1e-12:
            raise ValueError("the inputs are not independent")
        m[i], m[p] = m[p], m[i]
        m[i] = [x / m[i][i] for x in m[i]]
        for r in range(n):
            if r != i:
                m[r] = [x - m[r][i] * y for x, y in zip(m[r], m[i])]
    return [row[n:] for row in m]


def fit(rows, targets, lags):
    """One Estimate per column of `rows` (add the constant yourself)."""
    k = len(rows[0])
    bread = inverse([[sum(r[i] * r[j] for r in rows) for j in range(k)] for i in range(k)])
    moments = [sum(r[i] * y for r, y in zip(rows, targets)) for i in range(k)]
    b = [sum(bread[i][j] * moments[j] for j in range(k)) for i in range(k)]
    scores = [[x * (y - sum(c * v for c, v in zip(b, r))) for x in r] for r, y in zip(rows, targets)]
    meat = [[0.0] * k for _ in range(k)]
    for lag in range(lags + 1):
        weight = 1 - lag / (lags + 1)
        for i in range(k):
            for j in range(k):
                cross = sum(scores[t][i] * scores[t - lag][j] for t in range(lag, len(scores)))
                meat[i][j] += weight * cross
                if lag:
                    meat[j][i] += weight * cross
    half = [[sum(bread[i][l] * meat[l][j] for l in range(k)) for j in range(k)] for i in range(k)]
    return [Estimate(b[i], math.sqrt(max(0.0, sum(half[i][j] * bread[j][i] for j in range(k))))) for i in range(k)]


def mean(values, lags):
    return fit([(1.0,)] * len(values), values, lags)[0]
