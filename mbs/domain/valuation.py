"""What a pass-through is worth when borrowers may repay early: Monte Carlo over the short rate, at an option-adjusted spread (OAS).

Two variance reductions: mirrored paths, and rescaling the simulated discount factors so that every zero-coupon bond of the input curve is
repriced exactly, not only on average. The reported error allows for both."""
import math
from dataclasses import dataclass
from statistics import stdev

from .cashflows import average_life, project
from .curve import key_shift
from .shortrate import MONTH, HullWhite, MortgageLink

BASIS_POINT = 1e-4
KEYS = (2, 5, 10, 30)


@dataclass(frozen=True)
class RateModel:
    volatility: float  # of the short rate, a year, in absolute terms: 0.01 is 100 basis points
    reversion: float
    pairs: int = 400   # simulated paths come in mirrored pairs
    seed: int = 7


@dataclass(frozen=True)
class Valuation:
    """Prices are per 100 of current balance. The cash flows do not depend on the OAS, so one simulation answers for every OAS."""
    times: tuple        # payment times in years
    values: tuple       # average discounted cash flow of each month at OAS zero
    deviations: tuple   # per mirrored pair, per month: how far it is from the average, after rescaling

    def price(self, oas=0.0):
        return 100 * sum(v * math.exp(-oas * t) for v, t in zip(self.values, self.times))

    def pair_errors(self, oas=0.0):
        spread = [100 * math.exp(-oas * t) for t in self.times]
        return [sum(d * s for d, s in zip(row, spread)) for row in self.deviations]

    def standard_error(self, oas=0.0):
        return standard_error(self.pair_errors(oas))

    def oas(self, price):
        """The spread over the curve at which the model gives this price."""
        low, high = -0.5, 0.5
        if not self.price(high) < price < self.price(low):
            raise ValueError(f"no OAS between {low:.0%} and {high:.0%} gives a price of {price}")
        for _ in range(60):
            middle = (low + high) / 2
            low, high = (middle, high) if self.price(middle) > price else (low, middle)
        return (low + high) / 2


def standard_error(errors):
    return stdev(errors) / math.sqrt(len(errors)) if len(errors) > 1 else 0.0


@dataclass(frozen=True)
class PricingModel:
    """Everything a price depends on, other than the pool and the OAS."""
    curve: object
    rates: RateModel
    link: MortgageLink
    prepayment: object

    def on(self, curve):
        """The same model on another curve. The link's spread stays, so the mortgage rate moves with the curve."""
        return PricingModel(curve, self.rates, self.link, self.prepayment)

    def without_volatility(self):
        return PricingModel(self.curve, RateModel(0.0, self.rates.reversion, 1, self.rates.seed), self.link, self.prepayment)

    def short_rate(self, months):
        return HullWhite(self.curve, self.rates.volatility, self.rates.reversion, months, max(m for m, _ in self.link.weights))

    def forward_smms(self, pool):
        """Prepayments if rates followed the forwards."""
        rates = self.without_volatility().short_rate(pool.remaining)
        return self.prepayment.smms(pool, [level for level, _ in self.link.lines(rates, pool.remaining)])

    def value(self, pool):
        n = pool.remaining
        rates = self.short_rate(n)
        lines = list(self.link.lines(rates, n))
        drifts = [rates.drift(i) for i in range(n + 1)]
        times = tuple((k + pool.delay) * MONTH for k in range(1, n + 1))
        paid, discounts = [], []
        for x in rates.paths(self.rates.pairs, self.rates.seed) if self.rates.volatility else ([0.0] * (n + 1),):
            smms = self.prepayment.smms(pool, [level + slope * v for (level, slope), v in zip(lines, x)])
            paid.append([f.to_investor for f in project(pool, smms)])
            total, row = 0.0, []
            for i in range(n):
                total += drifts[i] + x[i] * MONTH
                row.append(math.exp(-total - pool.delay * (drifts[i + 1] + x[i + 1] * MONTH)))
            discounts.append(row)
        columns = range(n)
        summed = [sum(row[k] for row in discounts) for k in columns]
        average = [sum(c[k] * d[k] for c, d in zip(paid, discounts)) / summed[k] for k in columns]  # weighted by discount factor
        target = [self.curve.discount(t) for t in times]
        scale = [target[k] * len(discounts) / summed[k] for k in columns]
        off = [[scale[k] * (c[k] - average[k]) * d[k] for k in columns] for c, d in zip(paid, discounts)]
        pairs = tuple(tuple((a + b) / 2 for a, b in zip(one, two)) for one, two in zip(off[::2], off[1::2]))
        return Valuation(times, tuple(a * t for a, t in zip(average, target)), pairs)


@dataclass(frozen=True)
class RiskReport:
    price: float
    price_error: float         # standard error of the simulation, not of the assumptions
    option_cost: float         # price if rates simply followed the forwards, less the price
    average_life: float        # years, if rates followed the forwards
    duration: float            # effective, years
    duration_error: float
    convexity: float           # effective; bonds are often quoted with this divided by 100
    key_dv01s: dict            # {years: loss per 100 of balance when that part of the curve rises one basis point}


def assess(model, pool, oas, bump=25 * BASIS_POINT):
    """Price and sensitivities at a fixed OAS. All prices share the random numbers, so their differences are far less noisy than they are."""
    base = model.value(pool)
    down, up = (model.on(model.curve.moved(s * bump)).value(pool) for s in (-1, 1))
    price, below, above = (v.price(oas) for v in (base, down, up))
    noise = [a - b for a, b in zip(down.pair_errors(oas), up.pair_errors(oas))]
    return RiskReport(price, base.standard_error(oas), model.without_volatility().value(pool).price(oas) - price,
                      average_life(project(pool, model.forward_smms(pool))),
                      (below - above) / (2 * bump * price), standard_error(noise) / (2 * bump * price),
                      (below + above - 2 * price) / (bump ** 2 * price), key_dv01s(lambda c: model.on(c).value(pool).price(oas), model.curve, bump))


def key_dv01s(price_on, curve, bump=25 * BASIS_POINT, keys=KEYS):
    """{years: loss for one basis point more at that key maturity} of anything that can be priced on a curve."""
    from_bump = {}
    for key in keys:
        down, up = (price_on(curve.shifted(key_shift(keys, key, s * bump))) for s in (-1, 1))
        from_bump[key] = (down - up) / (2 * bump) * BASIS_POINT
    return from_bump
