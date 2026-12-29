"""Rules on published portfolios: hold the good fifth of one sort, or of several at once, against the bad fifth."""
from dataclasses import dataclass


@dataclass(frozen=True)
class Sort:
    """One of Ken French's sorts. `replaced`: assumed share of a leg exchanged for other names at the yearly change."""
    name: str
    file: str
    good: str
    bad: str
    replaced: float


SORTS = (Sort("operating profitability", "Portfolios_Formed_on_OP", "Hi 20", "Lo 20", 0.35),
         Sort("low investment", "Portfolios_Formed_on_INV", "Lo 20", "Hi 20", 0.70),
         Sort("book to market", "Portfolios_Formed_on_BE-ME", "Hi 20", "Lo 20", 0.35),
         Sort("low accruals", "Portfolios_Formed_on_AC", "Lo 20", "Hi 20", 0.75),
         Sort("low net issuance", "Portfolios_Formed_on_NI", "Lo 20", "Hi 20", 0.60),
         Sort("cash flow to price", "Portfolios_Formed_on_CF-P", "Hi 20", "Lo 20", 0.45))


@dataclass(frozen=True)
class SortRule:
    name: str
    sorts: tuple

    @property
    def replaced(self):
        return sum(s.replaced for s in self.sorts) / len(self.sorts)


CANDIDATES = tuple(SortRule(s.name, (s,)) for s in SORTS) + (SortRule("all six together", SORTS),)


@dataclass(frozen=True)
class SortCosts:
    side: float = 0.0010     # of every dollar bought or sold; these portfolios are mostly large companies
    upkeep: float = 0.10     # a year, each way: new listings, buybacks, keeping the sorts of a combination equal
    borrow: float = 0.0050   # a year, on the short leg

    def leg(self, rule):
        """Yearly cost of one leg: what is replaced is sold and bought."""
        return 2 * (rule.replaced + self.upkeep) * self.side


def _mean(month, rule, side):
    return sum(month[s.name][side] for s in rule.sorts) / len(rule.sorts)


def spread(month, rule, costs):
    """Net monthly result of a dollar in the good fifth against a dollar in the bad fifth."""
    return _mean(month, rule, "good") - _mean(month, rule, "bad") - (2 * costs.leg(rule) + costs.borrow) / 12


def tilt(month, rule, costs):
    """Net monthly result of the good fifth over the whole market, which is held at no cost."""
    return _mean(month, rule, "good") - month["market"] - costs.leg(rule) / 12


FORMS = {"long against short": spread, "long only, over the market": tilt}


def break_even_side(gross_yearly, rule, legs, costs):
    """Cost per dollar traded at which the rule earns nothing, the borrowing fee included for the short leg."""
    return (gross_yearly - (costs.borrow if legs == 2 else 0.0)) / (legs * 2 * (rule.replaced + costs.upkeep))
