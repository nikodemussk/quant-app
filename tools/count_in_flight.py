#!/usr/bin/env python3
"""What do the stricter position and self-trade checks (--count-in-flight 1) cost the frozen desk? (docs/FORMAL.md)

    python3 tools/count_in_flight.py [--backtest build/backtest] [--data data/itch/subsets] [--jobs 4]

Replays every recorded day twice, with the switch off and on, everything else frozen. The days were all used before and
the fills are simulated: this is the price of a safety check, not evidence for a better strategy."""
import argparse
import json
import os
import tempfile
from concurrent.futures import ThreadPoolExecutor
from statistics import mean

from profit_levers import DAYS, DOCUMENTED, GROUPS, HERE, desk_net, replay
from uncertainty import t_interval


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--backtest", default="build/backtest")
    ap.add_argument("--data", default="data/itch/subsets")
    ap.add_argument("--jobs", type=int, default=4)
    a = ap.parse_args()
    cfg = json.load(open(os.path.join(HERE, "frozen_config.json")))
    jobs = [(d, s, on) for d in DAYS for s in cfg["symbols"] for on in ("0", "1") if os.path.exists(f"{a.data}/{d}/{s}_ITCH50.bin")]
    if not jobs:
        raise SystemExit(f"no recorded days in {a.data}")
    with tempfile.TemporaryDirectory() as tmp, ThreadPoolExecutor(a.jobs) as pool:
        runs = pool.map(lambda j: replay(a.backtest, f"{a.data}/{j[0]}/{j[1]}_ITCH50.bin", j[1], {**cfg["flags"], "--count-in-flight": j[2]}, tmp)[None], jobs)
        by = {}
        for (d, s, on), r in zip(jobs, runs):
            by.setdefault((d, on), {})[s] = r
    print(f"{len(jobs) // 2} symbol-days, net USD a day")
    print(f"{'':<16}{'days':>5}{'off':>9}{'on':>9}{'change':>9}   95% of the change (t, days as the unit)")
    for name, days in GROUPS.items():
        days = [d for d in days if (d, "0") in by]
        if not days:
            continue
        net = {on: [desk_net(by[d, on], cfg) for d in days] for on in "01"}
        diff = [y - x for x, y in zip(net["0"], net["1"])]
        lo, hi = t_interval(diff)[-2:] if len(diff) > 1 else (float("nan"),) * 2
        print(f"{name:<16}{len(days):>5}{mean(net['0']):>9.0f}{mean(net['1']):>9.0f}{mean(diff):>+9.1f}   {lo:+.1f} to {hi:+.1f}")
        if name in DOCUMENTED and round(mean(net["0"])) != DOCUMENTED[name]:
            print(f"  WARNING: switched off this should be {DOCUMENTED[name]}")
    for on in "01":
        worst = max(r["max_abs_position"] for (d, o), names in by.items() if o == on for r in names.values())
        shares = sum(r["maker"] + r["taker"] for (d, o), names in by.items() if o == on for r in names.values())
        print(f"switch {on}: {shares:,} shares traded, largest position {worst:,}")


if __name__ == "__main__":
    main()
