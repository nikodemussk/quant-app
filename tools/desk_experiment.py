#!/usr/bin/env python3
"""Round 8: run a grid of desk settings over real days and score them era by era (plan: docs/ROUND8.md).

    python3 tools/desk_experiment.py --backtest build/backtest --out results/round8.json [--jobs 4]

Every (setting, day, name) is one backtest; finished ones are kept in --out, so an interrupted run carries on."""
import argparse
import json
import os
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from statistics import mean

HERE = os.path.dirname(os.path.abspath(__file__))
ERAS = {
    "2019-20": ["20190130", "20190327", "20190730", "20190830", "20191018", "20191030", "20191230", "20200130"],
    "2021": ["20210713", "20210813"],
    "2025-12": ["20251208", "20251209", "20251210", "20251211", "20251212", "20251216", "20251217", "20251218"],
}
FIXED = {"--select": "1", "--max-pos-usd": "50000", "--stop-loss-usd": "250"}
NO_FILL_RULE = "-1000"  # a loss per share no name can reach


def grid():
    yield "round 7", {}
    for price in (0, 100, 60, 40):
        for rule, markout in (("fill rule", "-0.1"), ("no fill rule", NO_FILL_RULE)):
            name = f"{'no price limit' if not price else f'under ${price}'}, {rule}"
            yield name, {**FIXED, "--select-max-price": str(price), "--select-exit-markout": markout}


def run_one(backtest, path, symbol, flags):
    with tempfile.TemporaryDirectory() as out:
        cmd = ["nice", "-n", "10", backtest, "--itch", path, "--symbols", symbol, "--out", out]
        cmd += [part for pair in flags.items() for part in pair]
        subprocess.run(cmd, check=True, capture_output=True)
        with open(os.path.join(out, symbol + "_summary.json"), encoding="utf-8") as f:
            s = json.load(f)
    return {k: s[k] for k in ("net_pnl_usd", "net_pnl_no_rebate_usd", "maker_shares", "max_drawdown_usd", "kill_switch")}


def era_means(results, setting):
    """Mean daily desk net per era."""
    return {era: mean(sum(r["net_pnl_usd"] for r in results[setting][d].values()) for d in days) for era, days in ERAS.items()}


def best(scores, eras):
    return max(scores, key=lambda s: mean(scores[s][e] for e in eras))


def report(results):
    settings = [s for s, _ in grid()]
    scores = {s: era_means(results, s) for s in settings}
    print(f"{'mean net per day, USD':<32}" + "".join(f"{e:>12}" for e in ERAS) + f"{'eras equal':>12}")
    for s in settings:
        print(f"{s:<32}" + "".join(f"{scores[s][e]:12,.0f}" for e in ERAS) + f"{mean(scores[s].values()):12,.0f}")
    new = {s: v for s, v in scores.items() if s != "round 7"}
    print(f"\nchosen on all eras: {best(new, ERAS)}")
    for left in ERAS:
        s = best(new, [e for e in ERAS if e != left])
        print(f"left out {left}: the others choose '{s}', which earned {scores[s][left]:,.0f} a day there")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--backtest", default="build/backtest")
    ap.add_argument("--data", default="data/itch/subsets")
    ap.add_argument("--out", default="results/round8.json")
    ap.add_argument("--jobs", type=int, default=4)
    a = ap.parse_args()
    with open(os.path.join(HERE, "frozen_config.json"), encoding="utf-8") as f:
        frozen = json.load(f)
    rebates = frozen["tape_rebate_usd"]
    base = {**frozen["flags"], "--tape-rebates": ",".join(str(rebates[t]) for t in "ABC"), "--tapes": os.path.join(HERE, "tapes.csv")}
    results = {}
    if os.path.exists(a.out):
        with open(a.out, encoding="utf-8") as f:
            results = json.load(f)
    os.makedirs(os.path.dirname(a.out) or ".", exist_ok=True)
    with ThreadPoolExecutor(a.jobs) as pool:
        for day in (d for days in ERAS.values() for d in days):
            for setting, flags in grid():
                done = results.setdefault(setting, {})
                if day in done:
                    continue
                paths = {s: os.path.join(a.data, day, s + "_ITCH50.bin") for s in frozen["symbols"]}
                paths = {s: p for s, p in paths.items() if os.path.exists(p) and os.path.getsize(p)}
                done[day] = dict(zip(paths, pool.map(lambda s: run_one(a.backtest, paths[s], s, {**base, **flags}), paths)))
                with open(a.out, "w", encoding="utf-8") as f:
                    json.dump(results, f)
            print(day, flush=True)
    report(results)


if __name__ == "__main__":
    main()
