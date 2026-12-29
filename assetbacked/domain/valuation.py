"""What a stream of cash is worth. Payments fall at month ends, with no delay and no accrued interest."""
from dataclasses import dataclass

BASIS_POINT = 0.0001


def bond_equivalent(monthly_rate):
    """The market's quoting habit: twice the six-month rate."""
    return 2 * ((1 + monthly_rate) ** 6 - 1)


def monthly_rate(bond_equivalent_yield):
    return (1 + bond_equivalent_yield / 2) ** (1 / 6) - 1


def value_at_yield(flows, bond_equivalent_yield):
    r = monthly_rate(bond_equivalent_yield)
    return sum(c * (1 + r) ** -m for m, c in flows)


def _solve(value, target, low, high):
    """Where a falling function meets the target; None if it does not between the limits."""
    if not value(high) <= target <= value(low):
        return None
    for _ in range(100):
        middle = (low + high) / 2
        low, high = (middle, high) if value(middle) > target else (low, middle)
    return (low + high) / 2


def yield_at(flows, price):
    """Bond-equivalent yield of these flows at this price, allowing for the losses in them. None if nothing sensible comes back."""
    return _solve(lambda y: value_at_yield(flows, y), price, -0.99, 10.0)


@dataclass(frozen=True)
class ZeroCurve:
    """Discount factors at whole months, smooth (constant forward rate) in between and beyond."""
    points: tuple            # ((month, discount factor), ...) in order

    @classmethod
    def flat(cls, bond_equivalent_yield):
        return cls(((12, (1 + monthly_rate(bond_equivalent_yield)) ** -12),))

    @classmethod
    def from_par_yields(cls, par):
        """From {years: par yield} with half-yearly coupons, as the Treasury publishes them; straight lines between maturities."""
        years, factors = sorted(par), []
        for half in range(1, int(2 * years[-1]) + 1):
            t = half / 2
            above = next(y for y in years if y >= t)
            below = max((y for y in years if y <= t), default=above)
            y = par[above] if above == below else par[below] + (par[above] - par[below]) * (t - below) / (above - below)
            factors.append((1 - y / 2 * sum(factors)) / (1 + y / 2))
        return cls(tuple((6 * (i + 1), f) for i, f in enumerate(factors)))

    def discount(self, month):
        points = ((0, 1.0),) + self.points
        i = next((i for i in range(1, len(points)) if points[i][0] >= month), len(points) - 1)
        (m0, d0), (m1, d1) = points[i - 1], points[i]
        return d0 * (d1 / d0) ** ((month - m0) / (m1 - m0))

    def rate(self, month):
        """Zero rate to this month, a year, compounded monthly."""
        return 12 * (self.discount(month) ** (-1 / month) - 1)


def value_at_spread(flows, curve, spread):
    """Each zero rate raised by the same spread (static spread; compounded monthly)."""
    return sum(c * (1 + (curve.rate(m) + spread) / 12) ** -m for m, c in flows if c)


def spread_at(flows, curve, price):
    return _solve(lambda s: value_at_spread(flows, curve, s), price, -0.99, 10.0)


def spread_duration(flows, curve, spread):
    """Percent of value lost per percentage point of spread, with the cash flows unchanged."""
    up, down = (value_at_spread(flows, curve, spread + d) for d in (BASIS_POINT, -BASIS_POINT))
    return (down - up) / (2 * BASIS_POINT * value_at_spread(flows, curve, spread))


def average_life(principal):
    """Years until a dollar of the principal that IS repaid comes back; None if none does."""
    total = sum(c for _, c in principal)
    return sum(m * c for m, c in principal) / total / 12 if total else None


def first_loss(unpaid_at, limit, step, tolerance=1e-6, dollar=100):
    """Smallest loss multiple at which a tranche is short by a dollar. None if it is not short anywhere up to `limit`.
    Steps upwards first, because a trigger can make a slightly larger loss safer; then halves the interval."""
    if unpaid_at(0.0) >= dollar:
        return 0.0
    low = 0.0
    while low < limit:
        high = min(limit, low + step)
        if unpaid_at(high) >= dollar:
            while high - low > tolerance:
                middle = (low + high) / 2
                low, high = (low, middle) if unpaid_at(middle) >= dollar else (middle, high)
            return high
        low = high
    return None
