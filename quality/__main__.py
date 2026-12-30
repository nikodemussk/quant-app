"""python3 -m quality history-choose | history-test | check | restated | test | portfolio     (docs/QUALITY.md has the plan and the results)

  history-choose  Test 1: score the candidates on the training years
  history-test    Test 1: score the chosen ones on the test years (meant to be run once)
  check           Test 2: compare the approximate company returns with the market and with prices companies paid
  restated        Test 2: how often a later report changed a number, on a sample of companies
  test            Test 2: the five rules on 2011 to 2025 (meant to be run once)
  portfolio       the paper portfolio the main rule would hold today, with its verdict first; no order is placed"""
import argparse
import datetime as dt
import os
import random

from .adapters.french import FrenchLibrary
from .adapters.sec import SecCompanies, SecFrames
from .application import companies, history, report, restated

HERE = os.path.dirname(os.path.abspath(__file__))


def build_panel(folder, today):
    frames = SecFrames(folder)
    return companies.Panel(frames, SecCompanies(folder), today), frames


def main():
    ap = argparse.ArgumentParser(prog="quality", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("history-choose", "history-test", "check", "restated", "test", "portfolio"))
    ap.add_argument("--data", default=os.path.join(HERE, "..", "data", "quality"))
    ap.add_argument("--today", type=dt.date.fromisoformat, default=dt.date.today())
    a = ap.parse_args()
    french = FrenchLibrary(a.data)
    if a.command.startswith("history"):
        months = history.load_months(french)
        print("\n".join((report.history_choose if a.command == "history-choose" else report.history_test)(months)))
        return
    panel, frames = build_panel(a.data, a.today)
    if a.command == "restated":
        print("\n".join(restated.lines(restated.compare(panel, frames, lambda everyone: random.Random(1).sample(everyone, min(120, len(everyone)))))))
        return
    if a.command == "check":
        print("\n".join(report.well_known(panel)))
    market = companies.market_years(french.factors())
    years = [panel.year(y) for y in companies.YEARS]
    if a.command == "check":
        print("\n".join(report.check(years, market, frames)))
    elif a.command == "test":
        print("\n".join(report.company_test(years, market)))
    else:
        print("\n".join(report.portfolio(panel, years, companies.newest_formation(a.today), a.today)))


if __name__ == "__main__":
    main()
