#!/usr/bin/env python3
"""Paired quoting experiments on synthetic flow (docs/QUOTING_EXPERIMENTS.md holds the pre-registered plan).

    tools/quoting_experiment.py tune    --bin build --work DIR     grid search on the tuning seeds
    tools/quoting_experiment.py holdout --bin build --work DIR     the chosen variants on unseen seeds
    tools/quoting_experiment.py queue   --bin build --work DIR     queue-position estimate against the simulator

Every variant replays the same days as the default strategy, so differences are paired by seed. The metric is the
repo's "edge": 10 s markout x shares - fees, in USD per day. Results are written to DIR/<stage>.json.
"""
import argparse
import json
import math
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

TUNE, HOLDOUT = range(1001, 1011), range(2001, 2031)
REGIMES = ("A", "B")

ap = argparse.ArgumentParser()
ap.add_argument("stage", choices=("tune", "holdout", "queue"))
ap.add_argument("--bin", default="build")
ap.add_argument("--work", default="results/quoting")
ap.add_argument("--jobs", type=int, default=2)
args = ap.parse_args()


def day(regime, seed):
    d = os.path.join(args.work, "days", f"{regime}_{seed}")
    f = os.path.join(d, "SYNTH_ITCH50.bin")
    if os.path.exists(f):
        return f
    os.makedirs(d, exist_ok=True)
    if regime == "A":
        subprocess.run([f"{args.bin}/synth_gen", d, str(seed), "15"], check=True, stdout=subprocess.DEVNULL)
        for x in os.listdir(d):
            if x.endswith(".csv"):
                os.remove(os.path.join(d, x))
    else:
        subprocess.run([f"{args.bin}/queue_flow_gen", f + ".tmp", str(seed), "--tilt", "1.1"], check=True)
        os.rename(f + ".tmp", f)
    return f


def run(regime, seed, name, flags):
    out = os.path.join(args.work, "runs", f"{regime}_{seed}_{name}")
    subprocess.run([f"{args.bin}/backtest", "--itch", day(regime, seed), "--symbols", "SYNTH", "--out", out, *flags.split()],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    r = json.load(open(os.path.join(out, "SYNTH_summary.json")))
    shares = r["maker_shares"] + r["taker_shares"]
    return {"edge": r["markout_10s"] * shares - r["fees_usd"], "net": r["net_pnl_usd"], "shares": shares,
            "messages": r["orders"] + r["replaces"] + r["cancels"], "markout_c": 100 * r["markout_10s"], "drawdown": r["max_drawdown_usd"]}


def t_quantile(p, df):
    """Student-t quantile by bisection on a numerically integrated CDF."""
    c = math.exp(math.lgamma((df + 1) / 2) - math.lgamma(df / 2)) / math.sqrt(df * math.pi)

    def cdf(t):
        n = 2000
        h = t / n
        f = lambda x: c * (1 + x * x / df) ** (-(df + 1) / 2)
        return 0.5 + h / 3 * (f(0) + f(t) + sum((4 if i % 2 else 2) * f(i * h) for i in range(1, n)))
    lo, hi = 0.0, 50.0
    for _ in range(60):
        m = (lo + hi) / 2
        lo, hi = (m, hi) if cdf(m) < p else (lo, m)
    return lo


def paired(xs, ys, level):
    d = [x - y for x, y in zip(xs, ys)]
    n = len(d)
    m = sum(d) / n
    se = math.sqrt(sum((v - m) ** 2 for v in d) / (n - 1) / n)
    q = t_quantile(0.5 + level / 2, n - 1)
    return m, m - q * se, m + q * se, sum(v > 0 for v in d)


def evaluate(variants, seeds, level):
    names = list(variants)
    with ThreadPoolExecutor(args.jobs) as ex:
        list(ex.map(lambda k: day(*k), [(r, s) for r in REGIMES for s in seeds]))
        jobs = [(r, s, n, variants[n]) for r in REGIMES for s in seeds for n in names]
        res = dict(zip([j[:3] for j in jobs], ex.map(lambda j: run(*j), jobs)))
    table = {}
    for r in REGIMES:
        for n in names:
            row = {k: sum(res[r, s, n][k] for s in seeds) / len(seeds) for k in res[r, seeds[0], n]}
            if n != "base":
                for k in ("edge", "net"):
                    m, lo, hi, w = paired([res[r, s, n][k] for s in seeds], [res[r, s, "base"][k] for s in seeds], level)
                    row["d_" + k] = [m, lo, hi, w]
            table[f"{r}/{n}"] = row
    return table


def show(table, level, n):
    print(f"paired difference from base, {100 * level:.2f}% CI, {n} seeds")
    for k, v in table.items():
        d = ""
        for m in ("edge", "net"):
            if "d_" + m in v:
                a = v["d_" + m]
                d += f"  d_{m} {a[0]:+8.2f} [{a[1]:+8.2f},{a[2]:+8.2f}] {a[3]}/{n}"
        print(f"{k:28s} edge {v['edge']:8.2f} net {v['net']:8.2f} shares {v['shares']:8.0f} msgs {v['messages']:7.0f} mk10 {v['markout_c']:+.3f}c dd {v['drawdown']:6.1f}{d}")


def flags_for(c):
    f = ""
    if c.get("hold") or c.get("gate") is not None:
        f += f" --queue-adverse-ticks {c['adverse']}"
    if c.get("hold"):
        f += f" --queue-hold 1 --queue-hold-margin {c['margin']}"
    if "behind" in c:
        f += f" --queue-max-behind {c['behind']}"
    if c.get("gate") is not None:
        f += f" --queue-max-loss {c['gate']}"
    if c.get("fee"):
        f += f" --fee-mode {c['fee']} --rebate-weight {c['weight']}"
    return f


def best(table, names):
    return max(names, key=lambda n: sum(table[f"{r}/{n}"]["d_edge"][0] for r in REGIMES))


def main():
    os.makedirs(args.work, exist_ok=True)
    if args.stage == "queue":
        for r in REGIMES:
            for lat in ("5", "50", "500"):
                rows = [subprocess.run([f"{args.bin}/queue_check", day(r, s), "--latency-us", lat], check=True, capture_output=True,
                                       text=True).stdout.splitlines()[1].split(",") for s in list(HOLDOUT)[:10]]
                head = "samples mean_true mean_est bias mae p99 exact% corr mean_level mae_back unmatched".split()
                avg = [sum(float(x[i]) for x in rows) / len(rows) for i in range(len(head))]
                print(r, lat + "us", " ".join(f"{h}={a:.4g}" for h, a in zip(head, avg)))
        return
    if args.stage == "tune":
        cfg = {f"hold_a{a}_m{m}": {"hold": 1, "adverse": a, "margin": m} for a in (0.25, 0.5, 0.75, 1.0) for m in (0, 0.1)}
        cfg |= {f"fee_{f}_w{w}": {"fee": f, "weight": w} for f in ("sale", "opening") for w in (0, 0.5, 1)}
        t = evaluate({"base": ""} | {n: flags_for(c) for n, c in cfg.items()}, TUNE, 0.95)
        h, f = best(t, [n for n in cfg if n[0] == "h"]), best(t, [n for n in cfg if n[0] == "f"])
        gates = {f"gate{g}": cfg[h] | {"gate": g} for g in (0, 0.1, 0.2)}
        t2 = evaluate({"base": ""} | {n: flags_for(c) for n, c in gates.items()}, TUNE, 0.95)
        t |= t2
        g = best(t, list(gates))
        chosen = {"hold": cfg[h], "fee": cfg[f], "both": cfg[h] | cfg[f], "hold_gate": gates[g]}
        # Amendment 1: hold only at the touch.
        touch = {f"touch_a{a}": {"hold": 1, "adverse": a, "margin": 0, "behind": 0} for a in (0.5, 0.75, 1.0, 1.5, 2.0)}
        t |= evaluate({"base": ""} | {n: flags_for(c) for n, c in touch.items()}, TUNE, 0.95)
        k = best(t, list(touch))
        chosen |= {"touch": touch[k], "touch_fee": touch[k] | cfg[f]}
        show(t, 0.95, len(TUNE))
        print("chosen:", json.dumps(chosen))
        json.dump({"table": t, "chosen": chosen}, open(f"{args.work}/tune.json", "w"), indent=1)
        return
    chosen = json.load(open(f"{args.work}/tune.json"))["chosen"]
    level = 1 - 0.05 / 12  # Bonferroni: six variants in two regimes
    out = {}
    for label, extra in (("primary", ""), ("impact60", " --impact-half-life-s 60"), ("lat500", " --latency-us 500 --report-latency-us 250")):
        t = evaluate({"base": extra} | {n: flags_for(c) + extra for n, c in chosen.items()}, HOLDOUT, level)
        print(f"\n== {label}")
        show(t, level, len(HOLDOUT))
        out[label] = t
    json.dump(out, open(f"{args.work}/holdout.json", "w"), indent=1)


sys.exit(main())
