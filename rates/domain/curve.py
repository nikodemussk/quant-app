"""The Treasury curve of one day, and what a par bond bought on it is worth later. Yields are fractions: 0.05 is 5%."""
import math
from dataclasses import dataclass


@dataclass(frozen=True)
class Curve:
    """Svensson's curve, continuously compounded: the form in which the Federal Reserve publishes its fit."""
    beta0: float
    beta1: float
    beta2: float
    beta3: float
    tau1: float
    tau2: float

    def zero(self, years):
        a, b = years / self.tau1, years / self.tau2
        ea, eb = math.exp(-a), math.exp(-b)
        slope = (1 - ea) / a
        return self.beta0 + self.beta1 * slope + self.beta2 * (slope - ea) + self.beta3 * ((1 - eb) / b - eb)

    def discount(self, years):
        return math.exp(-self.zero(years) * years)


def par_yield(curve, years):
    """Yearly coupon, paid half-yearly, at which a new bond of a whole number of years costs exactly 1."""
    return 2 * (1 - curve.discount(years)) / sum(curve.discount(k / 2) for k in range(1, 2 * years + 1))


def value(curve, coupon, years, elapsed):
    """Price including accrued interest of a bond issued `elapsed` years ago (before its first coupon) for `years`."""
    coupons = sum(curve.discount(k / 2 - elapsed) for k in range(1, 2 * years + 1))
    return coupon / 2 * coupons + curve.discount(years - elapsed)


def par_dv01(coupon, years):
    """Fall in the price of a par bond of 1 when its yield rises by one basis point (closed form)."""
    if abs(coupon) < 1e-9:
        return years * 1e-4
    return (1 - (1 + coupon / 2) ** (-2 * years)) / coupon * 1e-4
