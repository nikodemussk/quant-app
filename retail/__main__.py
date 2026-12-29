"""python3 -m retail list | coverage | choose | study | watch

  list       draw up the list of companies again (thousands of small requests; the result is kept in adapters/companies.csv)
  coverage   how many quarters each company gives; shows no result
  choose     score the six trading rules on the training years
  study      every question of docs/RETAIL.md, and the chosen rule on the test years (meant to be run once)
  watch      companies ranked by signs of coming discounts in their latest filings; places no orders"""
import argparse
import datetime as dt
import os

from .adapters import company_list
from .adapters.sec import TAGS, SecArchive
from .adapters.tables import FrenchLibrary, PriceIndices
from .application import panel, study, universe, watch
from .domain.trading import CANDIDATES

HERE = os.path.dirname(os.path.abspath(__file__))
VERDICT = """What the study says about this list (docs/RETAIL.md):
  supported     more excess inventory means a lower gross margin next quarter: it fell in 67% of cases in the highest third, 28% in the lowest
  not settled   whether anything is left of it after a year, and whether market values react afterwards: no sign of it in 13 years
So it is a list of what to read, not of what to sell."""


def show(s):
    return f"{s.value:+8.3f} [{s.low:+.3f}, {s.high:+.3f}]  {s.cases} cases, {s.periods} periods"


def show_findings(findings):
    for x in findings:
        print(f"{x.question:<88}{show(x.slope)}  {x.unit}; for 13 tries [{x.careful.low:+.3f}, {x.careful.high:+.3f}]; claim needs {'+' if x.claim > 0 else '-'}: {x.verdict}")


def coverage(archive, companies):
    rows = panel.load(archive, companies, TAGS)
    for c in companies:
        mine = [r for r in rows if r.company == c]
        ends = f"{mine[0].quarter.end} to {mine[-1].quarter.end}" if mine else "nothing usable"
        print(f"{c.cik:>8} {c.name[:42]:<43}{c.industry} {c.group:<12}{c.joined}  {len(mine):>3} quarters, {sum(r.excess is not None for r in mine):>3} with inventory, "
              f"{sum(r.margin_change is not None for r in mine):>3} with margin, {sum(r.income_change is not None for r in mine):>3} with income  {ends}")
    print(len(companies), "companies,", len(rows), "company quarters")


def show_choice(chosen, scores):
    for rule, (months, e) in scores.items():
        print(f"{rule.name:<36}{show(e)}  % a year, Sharpe {study.sharpe(months):+.2f}" + ("  <- chosen" if rule == chosen else ""))


def run_study(archive, companies, prices, returns):
    rows = panel.load(archive, companies, TAGS)
    signals = {g: panel.shelf_signals(prices, g) for g in panel.SHELF}
    print("LINK 1: discounting and margins")
    show_findings(study.margins(rows, signals))
    for name, findings in study.margins_checked(rows, signals).items():
        print(f"\n  {name}")
        show_findings(findings)
    print("\nIn plain terms (thirds of excess inventory, low to high)")
    for name, value in study.plain_terms(rows).items():
        print(f"  {name:<55}" + (", ".join(f"{v:.3f}" for v in value) if isinstance(value, list) else f"{value:.3f}"))
    for name, value in study.failures(rows, archive).items():
        print(f"  bankruptcy within a year, % {name:<37}" + ", ".join(f"{v:.2f}" for v in value))

    print("\nLINK 2: discounting and share prices, industries")
    industry, excess = study.industry_signals(prices), study.excess_returns(returns)
    show_findings(study.share_prices(industry, excess))
    for name, s in study.share_prices_checked(industry, excess).items():
        print(f"  {name:<50}{show(s)}")

    print("\nLINK 2: market value of single companies, once a year")
    for vanished in ("bankrupt lost", "left out", "all lost"):
        print(" ", vanished)
        value_rows, findings = study.market_values(archive, companies, TAGS, vanished)
        show_findings(findings)
        print(f"  {sum(r[1] is not None for r in value_rows)} company years with inventory, {len({r[5] for r in value_rows})} companies")

    print("\nTRADING RULE, training 1990 to 2012")
    chosen, scores = study.choose(industry, excess)
    show_choice(chosen, scores)
    last = study.last_month(excess)
    print(f"\nTRADING RULE, test January 2013 to {last // 12}-{last % 12 + 1:02d}, once: {chosen.name}")
    for name, multiple in (("as planned", 1), ("costs doubled", 2), ("no costs", 0)):
        months, e = study.trade(chosen, industry, excess, study.TEST_START, last, multiple)
        verdict = f": {e.verdict(1)}" if multiple == 1 else ""
        print(f"  {name:<16}{show(e)}  % a year, Sharpe {study.sharpe(months):+.2f}, costs {sum(m.costs for m in months.values()) / len(months) * 12:.2f}% a year{verdict}")
    print("  the other five, without a verdict")
    for rule in (r for r in CANDIDATES if r != chosen):
        months, e = study.trade(rule, industry, excess, study.TEST_START, last)
        print(f"  {rule.name:<36}{show(e)}  % a year, Sharpe {study.sharpe(months):+.2f}")
    show_afterwards(archive, companies, returns)


def show_afterwards(archive, companies, returns):
    rows = panel.load(archive, companies, TAGS)
    slopes, groups = study.afterwards(rows, study.market_values(archive, companies, TAGS)[0], study.excess_returns(returns))
    print("\nLOOKED AT AFTERWARDS, no verdicts (thirds from low to high)")
    for name, s in slopes.items():
        print(f"  {name:<92}{show(s)}")
    for name, value in groups.items():
        print(f"  {name:<92}" + ", ".join(f"{v:.3f}" for v in value))


def show_watch(archive, companies):
    print(VERDICT + "\nNo orders. Excess inventory = inventory growth less sales growth over a year; both columns in points.\n")
    newest = max(archive.fetched(c.cik) for c in companies)
    print(f"{'company':<44}{'group':<13}{'quarter end':<13}{'filed':<13}{'excess inventory':>17}{'gross margin':>14}")
    for w in watch.warnings(archive, companies, TAGS, newest):
        margin = f"{w.margin_change:+.1f}" if w.margin_change is not None else "not given"
        print(f"{w.name[:42]:<44}{w.group:<13}{w.end!s:<13}{w.filed!s:<13}{w.excess_stock:>+17.1f}{margin:>14}")
    print(f"\nfilings as fetched on {newest}; delete data/retail/facts to fetch again")


def main():
    ap = argparse.ArgumentParser(prog="retail", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("list", "coverage", "choose", "study", "watch"))
    ap.add_argument("--data", default=os.path.join(HERE, "..", "data", "retail"))
    a = ap.parse_args()
    archive = SecArchive(a.data)
    if a.command == "list":
        return company_list.write(universe.draw_up(archive, TAGS))
    companies, prices, returns = company_list.read(), PriceIndices(a.data), FrenchLibrary(a.data)
    if a.command == "coverage":
        coverage(archive, companies)
    elif a.command == "choose":
        show_choice(*study.choose(study.industry_signals(prices), study.excess_returns(returns)))
    elif a.command == "study":
        run_study(archive, companies, prices, returns)
    else:
        show_watch(archive, companies)


if __name__ == "__main__":
    main()
