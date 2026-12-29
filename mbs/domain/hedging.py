"""Treasury futures against a mortgage position: how many, and what is left when rates move.

A future is priced as its cheapest-to-deliver note divided by the conversion factor. Left out: the delivery options, financing until
delivery and a change of the cheapest note. Which note is cheapest is an input and must be looked up on the day."""
from dataclasses import dataclass

from .valuation import key_dv01s


@dataclass(frozen=True)
class NoteFuture:
    name: str
    face: float
    years: float              # remaining life of the cheapest note
    coupon: float
    quarterly: bool = False   # 10-year: life rounded down to quarters; 2- and 5-year: to months

    @property
    def conversion_factor(self):
        return conversion_factor(self.coupon, self.years, self.quarterly)

    def value_on(self, curve):
        """Dollars a contract stands for."""
        return curve.bond(self.coupon, self.years, self.face) / self.conversion_factor


def conversion_factor(coupon, years, quarterly):
    """Price of 1 of the note at a 6% yield, as the exchange defines it."""
    months = int(years * 12 + 1e-9)
    whole, rest = divmod(months, 12)
    if quarterly:
        rest -= rest % 3
    v = rest if rest < 7 else 3 if quarterly else rest - 6
    redemption = 1.03 ** -(2 * whole + (1 if rest >= 7 else 0))
    return round(1.03 ** (-v / 6) * (coupon / 2 + redemption + coupon / 0.06 * (1 - redemption)) - coupon / 2 * (6 - v) / 6, 4)


def solve(matrix, right):
    """Linear equations by elimination with pivoting."""
    rows, n = [list(row) + [r] for row, r in zip(matrix, right)], len(right)
    for i in range(n):
        pivot = max(range(i, n), key=lambda r: abs(rows[r][i]))
        if abs(rows[pivot][i]) < 1e-14:
            raise ValueError("the equations do not have one solution")
        rows[i], rows[pivot] = rows[pivot], rows[i]
        for r in range(n):
            if r != i:
                factor = rows[r][i] / rows[i][i]
                rows[r] = [a - factor * b for a, b in zip(rows[r], rows[i])]
    return [rows[i][n] / rows[i][i] for i in range(n)]


def hedge_keys(futures):
    """Where the curve is bumped to size a hedge: at the life of each contract's note, the last one standing for everything longer.

    Bumps at 2, 5 and 10 years would not do: the 10-year contract follows a note of under seven years, mostly the 5-year bump, and
    the equations would then ask for large opposite positions in the 5- and 10-year contracts."""
    return tuple(sorted(f.years for f in futures))


def hedge_contracts(position_dv01s, futures, curve):
    """{future: contracts, minus is short} that bring the DV01 at each of hedge_keys(futures) to zero. `position_dv01s` in dollars."""
    keys = hedge_keys(futures)
    risks = [key_dv01s(f.value_on, curve, keys=keys) for f in futures]
    counts = solve([[risk[k] for risk in risks] for k in keys], [-position_dv01s[k] for k in keys])
    return dict(zip(futures, counts))


def futures_gain(contracts, before, after):
    return sum(n * (f.value_on(after) - f.value_on(before)) for f, n in contracts.items())
