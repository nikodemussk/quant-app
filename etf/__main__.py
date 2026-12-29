"""python3 -m etf run | report --data data/itch/subsets --binary build/etf_quotes --cache FOLDER

  run      every setting on every recorded day (simulation; places no orders)
  report   choose on the early days, test on the later ones, print the tables of docs/ETF.md"""
import argparse

from .adapters.engine import RecordedDays
from .application import research
from .domain.study import HORIZONS_MS, LATENCIES_US, PAIRS


# Here a negative worth is what the signal is for.
MARKS = {"refuted": "marks losing fills", "supported": "marks good fills", "not settled": "not settled"}


def interval(e, unit="{:,.2f}"):
    return f"{unit.format(e.mean)} | {unit.format(e.low)} to {unit.format(e.high)}"


def table(*header):
    print("\n| " + " | ".join(header) + " |\n|" + "---|" * len(header))


def report(results):
    training, later = research.split(results)
    print(f"early days: {' '.join(training)}\nlater days: {' '.join(later)}")
    table("Fund", "Listed", "Spread, ticks", "Spread, bps", "Shares at touch", "Price", "Later: spread, bps", "Shares at touch", "Price")
    for sym in sorted({s for p in PAIRS for s in (p.leader, p.follower)}):
        cells = []
        for group in (training, later):
            q = [r.quotes[sym] for r in group.values()]
            means = [sum(getattr(x, k) for x in q) / len(q) for k in ("spread_ticks", "spread_bps", "size", "price")]
            cells += [f"{means[0]:.2f}"] * (group is training) + [f"{means[1]:.2f}", f"{means[2]:,.0f}", f"{means[3]:.0f}"]
        print(f"| {sym} | {q[0].listed} | " + " | ".join(cells) + " |")

    cells, totals = research.lagging_quotes(results)
    table("Latency, us", "Early, USD a day", "Later, USD a day", "95% interval", "Verdict")
    for lat, t in totals.items():
        print(f"| {lat} | {t.training:,.2f} | {interval(t.evidence)} | {t.evidence.verdict} |")
        print(f"<!-- {lat}: " + ", ".join(f"{d} {x:,.2f}" for d, x in zip(later, t.daily)) + " -->")
    table("Pair", "Latency, us", "Setting", "Early", "Later", "95% interval", "Verdict", "Bonferroni", "Round trips a day", "Filled",
          "Move caught", "Spread", "Fees", "Forced shares")
    for (pair, lat), t in cells.items():
        if t.choice is None:
            print(f"| {pair.name} | {lat} | too few trades | | | | not tested | | | | | | | |")
            continue
        n = len(t.detail)
        def total(k, detail=t.detail):
            return sum(getattr(x, k) for x in detail)
        print(f"| {pair.name} | {lat} | {t.choice} | {t.training:,.2f} | {interval(t.evidence)} | {t.evidence.verdict} | {t.strict.verdict} | "
              f"{total('round_trips') / n:,.1f} | {total('round_trips') / max(1, total('attempts')):.0%} | {total('at_mid') / n:,.2f} | "
              f"{-total('spread') / n:,.2f} | {-total('fees') / n:,.2f} | {total('forced')} |")
    grid = [sum(r.trading[p, s, lat].net for r in g.values()) for g in (training, later) for p, s, lat in next(iter(results.values())).trading]
    half = len(grid) // 2
    print(f"\nsettings with a profit in total: early {sum(x > 0 for x in grid[:half])} of {half}, later {sum(x > 0 for x in grid[half:])} of {half} "
          "(settings that never traded count as no profit)")

    table("Leader, follower", "Horizon, ms", "Coefficient", "Early gain", "Later gain", "95% interval", "Verdict")
    found = research.prediction(results)
    for (a, b, h), (forecast, t) in sorted(found.items(), key=lambda x: ((x[0][0], x[0][1]) not in {(p.leader, p.follower) for p in PAIRS}, )):
        print(f"| {a}, {b} | {h} | {forecast.leader:.4f} | {t.training:.3%} | {interval(t.evidence, '{:.3%}')} | {t.evidence.verdict} |")

    table("Pair", "Pull when", "Early, USD a day", "Later, USD a day", "95% interval", "Verdict", "Share of volume", "Cents a share, pulled", "Cents a share, all")
    for pair, (t, shares, everything, worth) in research.pulled_quotes(results).items():
        print(f"| {pair.name} | {t.choice.window_ms} ms, {t.choice.ticks:g} tick | {t.training:,.0f} | {interval(t.evidence, '{:,.0f}')} | {MARKS[t.evidence.verdict]} | "
              f"{shares / everything:.2%} | {sum(t.daily) / max(1, shares) * 100:.3f} | {worth / everything * 100:.3f} |")
    assert len(cells) == len(PAIRS) * len(LATENCIES_US) and len(found) == 2 * len(PAIRS) * len(HORIZONS_MS)


def main():
    ap = argparse.ArgumentParser(prog="etf", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("run", "report"))
    ap.add_argument("--data", default="data/itch/subsets")
    ap.add_argument("--binary", default="build/etf_quotes")
    ap.add_argument("--cache", default="results/etf")
    ap.add_argument("--jobs", type=int, default=2)
    a = ap.parse_args()
    days = RecordedDays(a.binary, a.data, a.cache)
    if a.command == "run":
        days.compute(a.jobs)
    else:
        report({d: days.results(d) for d in days.days()})


if __name__ == "__main__":
    main()
