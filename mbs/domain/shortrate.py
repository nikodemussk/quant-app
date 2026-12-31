"""One-factor Hull-White short rate in monthly steps, fitted exactly to a curve; with no mean reversion it is Ho-Lee.

The rate of month i is x[i] + a(i), where x[i+1] = decay * x[i] + a normal shock and x[0] = 0. Sums of x are normal, so the a(i) that
reprices the curve, and every later bond price, have closed forms in this discrete model: nothing is lost to the time step."""
import math
from dataclasses import dataclass
from statistics import NormalDist

MONTH = 1 / 12


class HullWhite:
    def __init__(self, curve, volatility, reversion=0.0, horizon=360, longest=120):
        """`volatility`: of the short rate, a year; `reversion`: its pull to the mean, a year. Bonds of up to `longest` months can be
        priced in every month up to `horizon`."""
        self.curve, self.horizon = curve, horizon
        self.decay = math.exp(-reversion * MONTH)
        self.shock = volatility * (math.sqrt((1 - self.decay ** 2) / (2 * reversion)) if reversion > 0 else math.sqrt(MONTH))
        last = horizon + longest
        self._log = [-math.log(curve.discount(i * MONTH)) for i in range(last + 1)]
        # loading[n]: effect of x today on the sum of the next n rates. variance[n]: variance of that sum given x today.
        self._loading = [0.0]
        for n in range(last):
            self._loading.append(1 + self.decay * self._loading[-1])
        self._variance = [0.0, 0.0]
        for n in range(1, last):
            self._variance.append(self._variance[-1] + (self.shock * self._loading[n]) ** 2)

    def drift(self, i):
        """a(i) for one month: minus the log of the month's discount factor when x is zero."""
        return self._log[i + 1] - self._log[i] + MONTH ** 2 / 2 * (self._variance[i + 1] - self._variance[i])

    def yield_line(self, i, months):
        """(level, slope): the zero yield of that maturity seen in month i is level + slope * x[i]."""
        v = self._variance
        total = self._log[i + months] - self._log[i] + MONTH ** 2 / 2 * (v[i + months] - v[i] - v[months])
        return total / (months * MONTH), self._loading[months] / months

    def paths(self, pairs, seed):
        """Yields x[0..horizon] in pairs: each path is followed by its mirror image (antithetic, so the average shock is exactly zero)."""
        shocks = iter(NormalDist().samples(pairs * self.horizon, seed=seed))
        for _ in range(pairs):
            x = [0.0]
            for _ in range(self.horizon):
                x.append(self.decay * x[-1] + self.shock * next(shocks))
            yield x
            yield [-v for v in x]


@dataclass(frozen=True)
class MortgageLink:
    """Mortgage rate = weighted Treasury zero yields + a constant spread. ASSUMED: the real spread moves, and that is the basis risk."""
    spread: float
    weights: tuple = ((60, 0.5), (120, 0.5))  # (months, weight)

    @classmethod
    def through(cls, curve, observed_rate, weights=((60, 0.5), (120, 0.5))):
        """The link that gives today's observed mortgage rate on today's curve."""
        return cls(observed_rate - sum(w * -math.log(curve.discount(m * MONTH)) / (m * MONTH) for m, w in weights), weights)

    def lines(self, model, months):
        """(level, slope) in x of the mortgage rate for each month."""
        for i in range(months):
            parts = [(w, model.yield_line(i, m)) for m, w in self.weights]
            yield self.spread + sum(w * level for w, (level, _) in parts), sum(w * slope for w, (_, slope) in parts)
