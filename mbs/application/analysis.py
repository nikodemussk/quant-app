"""Use cases: read today's market, value a pass-through, hedge it with Treasury futures, and see what the hedge leaves.

Nothing here has seen a mortgage price. OAS and volatility are assumptions, so prices are model values, not quotes."""
import datetime as dt
from dataclasses import dataclass, replace
from statistics import pstdev

from ..domain.cashflows import Pool
from ..domain.curve import ZeroCurve, curve_from_par_yields
from ..domain.hedging import NoteFuture, futures_gain, hedge_contracts, hedge_keys
from ..domain.prepayment import PrepaymentModel
from ..domain.shortrate import MortgageLink
from ..domain.valuation import BASIS_POINT, PricingModel, RateModel, assess, key_dv01s

MORTGAGE = "MORTGAGE30US"
TREASURIES = {0.25: "DGS3MO", 1: "DGS1", 2: "DGS2", 3: "DGS3", 5: "DGS5", 7: "DGS7", 10: "DGS10", 20: "DGS20", 30: "DGS30"}

# ASSUMED, each of them.
OAS = 0.0040            # over the Treasury curve
VOLATILITY = 0.0100     # of the short rate, a year
REVERSION = 0.03
FEES = 0.0074           # borrowers' rate less coupon: 0.25% servicing (unverified) + about 0.49% ongoing guarantee fee (FHFA, 2024)
CHEAPEST_NOTES = (("2-year", 200_000, 1.85, False), ("5-year", 100_000, 4.30, False), ("10-year", 100_000, 6.75, True))
SCENARIOS = tuple(b * BASIS_POINT for b in (-100, -75, -50, -25, 25, 50, 75, 100))


@dataclass(frozen=True)
class Market:
    day: dt.date
    yields: dict            # {years: par yield}
    curve: ZeroCurve
    mortgage_rate: float
    surveyed: dt.date
    realised_volatility: float   # of the 10-year yield over the last 750 days with a value, a year


def load_market(archive):
    """The last day on which every maturity has a yield, with the latest mortgage survey published by then."""
    treasuries = {years: archive.series(name) for years, name in TREASURIES.items()}
    day = max(set.intersection(*(set(s) for s in treasuries.values())))
    yields = {years: s[day] for years, s in treasuries.items()}
    mortgage = archive.series(MORTGAGE)
    surveyed = max(d for d in mortgage if d <= day)
    recent = [treasuries[10][d] for d in sorted(treasuries[10]) if d <= day][-751:]
    volatility = pstdev(b - a for a, b in zip(recent, recent[1:])) * 252 ** 0.5
    return Market(day, yields, curve_from_par_yields(yields), mortgage[surveyed], surveyed, volatility)


def pricing_model(market, pairs, prepayment=PrepaymentModel(), volatility=VOLATILITY, follows=1.0):
    """`follows`: how much of a move in Treasury yields reaches the mortgage rate."""
    link = MortgageLink.through(market.curve, market.mortgage_rate, ((60, follows / 2), (120, follows / 2)))
    return PricingModel(market.curve, RateModel(volatility, REVERSION, pairs), link, prepayment)


def new_pool(market, coupon):
    """A pool of new loans, whose first cash flow comes at the end of the month after the market's day."""
    return Pool(coupon, coupon + FEES, first_month=market.day.month % 12 + 1)


def futures(market):
    """The 2-, 5- and 10-year contracts, each on an ASSUMED cheapest note with a coupon near today's yield."""
    def coupon(years):
        nearest = min(market.yields, key=lambda y: abs(y - years))
        return round(market.yields[nearest] * 800) / 800
    return [NoteFuture(name, face, years, coupon(years), quarterly) for name, face, years, quarterly in CHEAPEST_NOTES]


@dataclass(frozen=True)
class Hedge:
    contracts: dict       # {future: number, minus is short}
    left_over: dict       # {years: dollars a basis point} at 2, 5, 10 and 30 years, with whole contracts


def hedge(model, pool, report, face, notes, oas=OAS):
    """`report`: the pool's risk per 100 of balance; `face`: dollars of balance held."""
    curve, held = model.curve, face / 100
    risk = key_dv01s(lambda c: model.on(c).value(pool).price(oas), curve, keys=hedge_keys(notes))
    contracts = {f: round(n) for f, n in hedge_contracts({k: v * held for k, v in risk.items()}, notes, curve).items()}
    hedges = {f: key_dv01s(f.value_on, curve) for f in notes}
    return Hedge(contracts, {k: v * held + sum(n * hedges[f][k] for f, n in contracts.items()) for k, v in report.key_dv01s.items()})


@dataclass(frozen=True)
class Outcome:
    move: float
    mortgage: float   # dollars gained by the pool
    futures: float

    @property
    def net(self):
        return self.mortgage + self.futures


def scenarios(model, pool, face, contracts, oas=OAS, moves=SCENARIOS):
    """Gains when the whole curve moves at once, the OAS and the mortgage spread stay, and nobody adjusts the hedge. No carry."""
    before = model.value(pool).price(oas)
    out = []
    for move in moves:
        after = model.curve.moved(move)
        out.append(Outcome(move, (model.on(after).value(pool).price(oas) - before) * face / 100, futures_gain(contracts, model.curve, after)))
    return out


def sensitivity(market, pool, pairs, oas=OAS):
    """{assumption changed: report}: how much the answer depends on numbers nobody has calibrated."""
    base = PrepaymentModel()
    variants = {
        "as assumed": pricing_model(market, pairs),
        "volatility 0.8%": pricing_model(market, pairs, volatility=0.008),
        "volatility 1.2%": pricing_model(market, pairs, volatility=0.012),
        "refinancing 30%": pricing_model(market, pairs, replace(base, refinancing=0.30)),
        "refinancing 60%": pricing_model(market, pairs, replace(base, refinancing=0.60)),
        "midpoint 0.50%": pricing_model(market, pairs, replace(base, midpoint=0.0050)),
        "midpoint 1.00%": pricing_model(market, pairs, replace(base, midpoint=0.0100)),
        "turnover 4%": pricing_model(market, pairs, replace(base, turnover=0.04)),
        "turnover 8%": pricing_model(market, pairs, replace(base, turnover=0.08)),
        "follows by 70%": pricing_model(market, pairs, follows=0.7),
    }
    return {name: assess(model, pool, oas) for name, model in variants.items()}
