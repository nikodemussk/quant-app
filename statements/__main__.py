"""python3 -m statements COMMAND

  analyse TGT [--as-of 2023-05-01] [--json]   one company: summary, scores, measures, statements. --cik 27419 for one that is not in the table
  compare TGT WMT COST                         the same measures side by side
  screen                                       every company of the table on one line
  verify                                       does each CIK in the table belong to its ticker?
  identities | replay BBBY | alarms            the tests of docs/STATEMENTS.md"""
import argparse
import datetime as dt
import json
import os
import sys

from .adapters import tests_text, text
from .adapters.sec import Sec
from .adapters.table import Table
from .application import analysis, validation
from .application.ports import Listing, NoStatements

DATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "statements")


def arguments():
    ap = argparse.ArgumentParser(prog="statements", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("analyse", "compare", "screen", "verify", "identities", "replay", "alarms"))
    ap.add_argument("tickers", nargs="*")
    ap.add_argument("--cik", type=int, help="the SEC's number of a company that is not in the table")
    ap.add_argument("--as-of", type=dt.date.fromisoformat, default=dt.date.today(), help="use only what was filed by the end of this day")
    ap.add_argument("--market-value", type=float, help="market value of the shares, for the original Altman Z of a manufacturer")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--fresh", action="store_true", help="ask the SEC again instead of using the kept copies")
    ap.add_argument("--data", default=DATA)
    ap.add_argument("--sec-file", help="the SEC's company_tickers.json, downloaded by hand")
    return ap.parse_args()


def wanted(a, table):
    if a.cik:
        return [Listing(a.tickers[0].upper() if a.tickers else f"CIK{a.cik}", a.cik, f"CIK {a.cik}")]
    if not a.tickers:
        raise NoStatements("give a ticker or --cik")
    return [table.find(t) for t in a.tickers]


def show_screen(found, failed):
    order = {"A": 0, "B": 1, "C": 2, "D": 3, "E": 4, None: 5}
    for a in sorted(found, key=lambda a: (order[a.grade.letter], len(a.codes), a.listing.ticker)):
        reason = a.grade.why if a.grade.letter is None else ", ".join(sorted(a.codes)) or "no warnings"
        end = str(a.view.now.end) if a.view else "-"
        print(f"{a.listing.ticker:<6}{a.grade.letter or '-':<3}{end:<12}{a.kind:<26}{reason}")
    for listing, why in failed:
        print(f"{listing.ticker:<6}-  {why}")
    print("\n" + text.NOT_ADVICE)


def run(a):
    table = Table(os.path.join(a.data, "companies.csv"), a.sec_file)
    archive = Sec(a.data, a.fresh)
    if a.command in ("analyse", "compare"):
        found = [analysis.analyse(archive, x, a.as_of, a.market_value) for x in wanted(a, table)]
        if a.json:
            print(json.dumps([text.as_data(x) for x in found], indent=1))
        else:
            print(text.comparison(found) if a.command == "compare" else "\n\n\n".join(map(text.report, found)))
    elif a.command == "screen":
        found, failed = analysis.screen(archive, table, a.as_of)
        if a.json:
            print(json.dumps([{"ticker": x.listing.ticker, "grade": x.grade.letter, "why": x.grade.why, "warnings": sorted(x.codes)}
                              for x in found], indent=1))
        else:
            show_screen(found, failed)
    elif a.command == "verify":
        rows = analysis.verify(archive, table)
        for x, ok, says in rows:
            print(f"{'ok ' if ok else 'NO '} {x.ticker:<6}{x.cik:<9}{x.name:<34}{says}")
        return 0 if all(ok for _, ok, _ in rows) else 1
    elif a.command == "identities":
        print(tests_text.identities(*validation.identities(archive, table)))
    else:
        failure = table.find(a.tickers[0] if a.tickers else "BBBY")
        if not failure.bankrupt:
            raise NoStatements(f"no bankruptcy date for {failure.ticker} in the table")
        first = failure.bankrupt.replace(year=failure.bankrupt.year - 2)
        history = validation.replay(archive, failure, first, failure.bankrupt)
        if a.command == "replay":
            print(tests_text.replay(failure, history))
        else:
            print(tests_text.alarms(validation.readings(archive, table), validation.pattern_of([x for _, x in history]), failure))
    return 0


def main():
    try:
        return run(arguments())
    except NoStatements as e:
        print(e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
