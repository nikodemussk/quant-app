"""The Treasury curve: discount factors from par yields, and the shifts used to measure risk. Times in years, zero yields continuous."""
import math
from dataclasses import dataclass


@dataclass(frozen=True)
class ZeroCurve:
    """Constant forward rate between nodes and beyond the last one."""
    times: tuple
    log_discounts: tuple      # minus the log of the discount factor
    shifts: tuple = ()        # each one ((years, change), ...) of the zero yield, linear between, flat outside

    @classmethod
    def flat(cls, rate):
        return cls((1.0,), (rate,))

    def _base(self, t):
        times, logs = (0.0,) + self.times, (0.0,) + self.log_discounts
        i = next((i for i in range(1, len(times)) if t <= times[i]), len(times) - 1)
        return logs[i - 1] + (logs[i] - logs[i - 1]) * (t - times[i - 1]) / (times[i] - times[i - 1])

    def discount(self, t):
        return math.exp(-self._base(t) - sum(interpolate(shift, t) for shift in self.shifts) * t)

    def shifted(self, points):
        """The curve with its zero yields moved, on top of any earlier move."""
        return ZeroCurve(self.times, self.log_discounts, self.shifts + (points,))

    def moved(self, change):
        return self.shifted(((0.0, change),))

    def bond(self, coupon, years, face=1.0):
        """Price of a bond paying half its coupon every six months, counted back from maturity; includes accrued interest."""
        count = math.ceil(years * 2 - 1e-9)
        return face * (self.discount(years) + coupon / 2 * sum(self.discount(years - i / 2) for i in range(count)))


def interpolate(points, t):
    if t <= points[0][0]:
        return points[0][1]
    for (t0, v0), (t1, v1) in zip(points, points[1:]):
        if t <= t1:
            return v0 + (v1 - v0) * (t - t0) / (t1 - t0)
    return points[-1][1]


def key_shift(keys, key, change):
    """A bump of `change` at one key maturity, falling to zero at its neighbours. Over all keys the bumps add up to a parallel shift."""
    return tuple((float(k), change if k == key else 0.0) for k in keys)


def curve_from_par_yields(yields):
    """Curve that prices a par bond at each {years: yield compounded twice a year}. Under a year: a single payment."""
    times, logs = (), ()
    for years in sorted(yields):
        y = yields[years]
        low, high = -1.0 * years - 1, 1.0 * years + 1
        for _ in range(80):
            middle = (low + high) / 2
            trial = ZeroCurve(times + (years,), logs + (middle,))
            value = trial.discount(years) * (1 + y / 2) ** (2 * years) if years < 1 else trial.bond(y, years)
            low, high = (middle, high) if value > 1 else (low, middle)
        times, logs = times + (years,), logs + ((low + high) / 2,)
    return ZeroCurve(times, logs)
