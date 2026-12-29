"""Which companies belong to the study, by a rule that looks only at their size on three past dates."""
from dataclasses import dataclass

COHORTS = (2011, 2015, 2019)    # inventories at the end of the third or fourth quarter of these years
LEAST_STOCK = 200e6             # USD
SERVE_FIRMS = {815556: "Fastenal sells to factories", 89800: "Sherwin-Williams sells mostly to painters", 723254: "Cintas rents uniforms to firms",
               807884: "pawnbroker", 840489: "pawnbroker", 876523: "pawnbroker", 932696: "Insight sells computers to firms",
               1402057: "CDW sells computers to firms", 1409171: "Titan sells farm machines", 1316835: "sells to builders", 1574815: "sells to builders"}


@dataclass(frozen=True)
class Company:
    cik: int
    name: str
    industry: int   # SIC code
    group: str
    joined: int     # the first cohort year in which it was large enough; quarters up to the end of that year are not used


def group_of(industry):
    """The kind of shelf price that fits an industry code; None if the study leaves it out.

    Left out because discounts are not what moves them: food, fuel, car dealers and parts, restaurants, chemists."""
    if 2300 <= industry <= 2399 or industry in (3021, 3100) or 3140 <= industry <= 3149 or 5600 <= industry <= 5699:
        return "apparel"
    if industry in (3942, 3944, 5945):
        return "toys"
    if industry in (5731, 5734, 5735):
        return "electronics"
    if 5700 <= industry <= 5799:
        return "home"
    if industry in (5200, 5211, 5900, 5940, 5944, 5960, 5961, 5990) or 5300 <= industry <= 5399:
        return "general"
    return None


def joined(stock_by_year):
    """First cohort year with enough inventory, from {year: USD}."""
    return next((y for y in COHORTS if stock_by_year.get(y, 0) >= LEAST_STOCK), None)
