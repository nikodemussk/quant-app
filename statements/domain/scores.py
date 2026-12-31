"""Three published scores. Sources and departures: docs/STATEMENTS.md. A score with a missing input is not given."""
from dataclasses import dataclass

from .kinds import FINANCIAL, MANUFACTURER
from .measures import gross_margin, less, mean, operating_profit, plus, ratio


@dataclass(frozen=True)
class FScore:
    signals: dict  # {name: True, False, or None when an input is missing}

    @property
    def points(self):
        return sum(bool(s) for s in self.signals.values())

    @property
    def known(self):
        return sum(s is not None for s in self.signals.values())

    @property
    def complete(self):
        return self.known == 9


def above(a, b):
    return None if a is None or b is None else a > b


def piotroski(now, before, earlier):
    """Needs the balance sheets of two years before for the signals that compare last year with the year before it."""
    start = before.value("assets") if before else None
    earlier_start = earlier.value("assets") if earlier else None
    roa, cash = ratio(now.value("net_income"), start), ratio(now.value("operating_cash"), start)

    def past(calculate):
        return calculate(before) if before else None
    debt = ratio(now.value("long_debt"), mean(now.value("assets"), start))
    debt_before = ratio(past(lambda s: s.value("long_debt")), mean(start, earlier_start))
    return FScore({
        "return on assets above zero": above(roa, 0),
        "operating cash flow above zero": above(cash, 0),
        "return on assets up": above(roa, ratio(past(lambda s: s.value("net_income")), earlier_start)),
        "cash flow above profit": above(cash, roa),
        "long-term debt to assets down": above(debt_before, debt),
        "current ratio up": above(current_ratio(now), past(current_ratio)),
        "no new shares": no_new_shares(now, before),
        "gross margin up": above(gross_margin(now), past(gross_margin)),
        "asset turnover up": above(ratio(now.value("revenue"), start), ratio(past(lambda s: s.value("revenue")), earlier_start)),
    })


def current_ratio(s):
    return ratio(s.value("current_assets"), s.value("current_liabilities"))


def no_new_shares(now, before):
    shares, shares_before = now.value("diluted_shares"), before.value("diluted_shares") if before else None
    return None if shares is None or shares_before is None else shares <= shares_before


@dataclass(frozen=True)
class ZScore:
    variant: str
    value: float
    zone: str  # "distress", "grey" or "safe"


def zone(value, low, high):
    return "distress" if value < low else "safe" if value > high else "grey"


def altman(s, kind, market_value=None):
    """The variant that fits the company; None for financial companies and when an input is missing."""
    if kind in FINANCIAL:
        return None
    assets, debts = s.value("assets"), s.value("liabilities")
    parts = [ratio(less(s.value("current_assets"), s.value("current_liabilities")), assets), ratio(s.value("retained"), assets),
             ratio(operating_profit(s)[0], assets)]
    if kind != MANUFACTURER:
        return weighed("Z'' (1995, not manufacturing)", (6.56, 3.26, 6.72, 1.05), parts + [ratio(s.value("total_equity"), debts)], 1.10, 2.60)
    sales = ratio(s.value("revenue"), assets)
    if market_value is not None:
        return weighed("Z (1968, listed manufacturer)", (1.2, 1.4, 3.3, 0.6, 0.999), parts + [ratio(market_value, debts), sales], 1.81, 2.99)
    return weighed("Z' (1983, manufacturer, book equity)", (0.717, 0.847, 3.107, 0.420, 0.998),
                  parts + [ratio(s.value("total_equity"), debts), sales], 1.23, 2.90)


def weighed(variant, weights, parts, low, high):
    if None in parts:
        return None
    value = sum(w * p for w, p in zip(weights, parts))
    return ZScore(variant, value, zone(value, low, high))


BENEISH = {"DSRI": 0.920, "GMI": 0.528, "AQI": 0.404, "SGI": 0.892, "DEPI": 0.115, "SGAI": -0.172, "TATA": 4.679, "LVGI": -0.327}


def beneish_parts(now, before):
    """The eight indices; an index is None when an input is missing."""
    def index(calculate, inverted=False):
        new, old = calculate(now), calculate(before)
        return ratio(old, new) if inverted else ratio(new, old)

    def soft_assets(s):
        return less(1, ratio(plus(s.value("current_assets"), s.value("fixed_assets")), s.value("assets")))

    def wear(s):
        return ratio(s.value("depreciation"), plus(s.value("depreciation"), s.value("fixed_assets")))

    def owed(s):
        return ratio(plus(s.value("long_debt"), s.value("current_liabilities")), s.value("assets"))
    return {
        "DSRI": index(lambda s: ratio(s.value("receivables"), s.value("revenue"))),
        "GMI": index(gross_margin, inverted=True),
        "AQI": index(soft_assets),
        "SGI": ratio(now.value("revenue"), before.value("revenue")),
        "DEPI": index(wear, inverted=True),
        "SGAI": index(lambda s: ratio(s.value("sga"), s.value("revenue"))),
        "TATA": ratio(less(now.value("net_income"), now.value("operating_cash")), now.value("assets")),
        "LVGI": index(owed),
    }


def beneish(now, before):
    """(M score, its parts); the score is None when a part is missing."""
    if before is None:
        return None, {}
    parts = beneish_parts(now, before)
    if None in parts.values():
        return None, parts
    return -4.84 + sum(weight * parts[name] for name, weight in BENEISH.items()), parts
