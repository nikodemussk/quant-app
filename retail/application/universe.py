"""Use case: draw up the fixed list of companies from everything that was filed, dead companies included."""
from ..domain.companies import COHORTS, SERVE_FIRMS, Company, group_of, joined


def draw_up(filings, tags):
    stock = {}
    for year in COHORTS:
        for quarter in (3, 4):
            for tag in tags.stock:
                for cik, value in filings.inventories(tag, f"CY{year}Q{quarter}I").items():
                    held = stock.setdefault(cik, {})
                    held[year] = max(value, held.get(year, 0))
    chosen = []
    for cik in sorted(c for c, held in stock.items() if joined(held) and c not in SERVE_FIRMS):
        profile = filings.profile(cik)
        if profile and str(profile["sic"]).isdigit() and group_of(int(profile["sic"])):
            chosen.append(Company(cik, profile["name"], int(profile["sic"]), group_of(int(profile["sic"])), joined(stock[cik])))
    return chosen
