"""Round 6: portfolio backtests (all 16 names together) of the cross-asset lead and the portfolio skew.

    python3 tools/cv_round6.py [--out results/round6] [--lat 50] [--only substr]

Each variant runs every day once. Reported per variant: edge (10 s markout + fees) and net PnL by day, the
worst portfolio drawdown (from the minute PnL of all names summed), and a nested leave-one-day-out choice
made on edge. Extra variants can be added to GRID below.
"""
import argparse, csv, json, os, subprocess
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor

DAYS = ["20190730", "20190130", "20191230"]
SYMS = "INTC,CSCO,AMD,QQQ,SPY,PFE,T,BAC,CMCSA,TQQQ,SQQQ,MU,GE,XLF,F,SIRI".split(",")
ap = argparse.ArgumentParser()
ap.add_argument("--out", default="results/round6")
ap.add_argument("--lat", default="50")
ap.add_argument("--root", default="data/itch/subsets")
ap.add_argument("--bin", default="build/backtest")
ap.add_argument("--only", default="")
ap.add_argument("--extra", default="", help="args appended to every run, e.g. '--qty 100'")
args = ap.parse_args()

GRID = {"base": []}
for leader in ["SPY", "QQQ"]:
    for tau in ["0.1", "0.5", "2", "10"]:
        for w in ["0.5", "1", "2"]:
            GRID[f"lead{leader}_tau{tau}_w{w}"] = ["--leader", leader, "--lead-tau", tau, "--lead-weight", w]
for k in ["0.25", "0.5", "1"]:
    GRID[f"kappa{k}"] = ["--leader", "SPY", "--lead-weight", "0", "--portfolio-kappa", k]
if os.path.exists("tools/round6_extra.json"):
    GRID.update(json.load(open("tools/round6_extra.json")))
names = [n for n in GRID if args.only in n or n == "base"]


def run(job):
    name, day = job
    out = os.path.join(args.out, f"lat{args.lat}", name, day)
    if os.path.exists(os.path.join(out, "SIRI_summary.json")):
        return
    cmd = [args.bin, "--portfolio", os.path.join(args.root, day), "--out", out, "--latency-us", args.lat] + GRID[name] + args.extra.split()
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


with ThreadPoolExecutor(2) as ex:
    list(ex.map(run, [(n, d) for n in names for d in DAYS]))


def edge(j):
    n = j["maker_shares"] + j["taker_shares"]
    p = j["params"]
    return n * j["markout_10s"] - (j["maker_shares"] * p["maker_fee_e4"] + j["taker_shares"] * p["taker_fee_e4"]) / 1e4


R = {}
for n in names:
    for d in DAYS:
        base = os.path.join(args.out, f"lat{args.lat}", n, d)
        js = [json.load(open(os.path.join(base, f"{s}_summary.json"))) for s in SYMS]
        # portfolio drawdown from the per-minute PnL of every name
        # last PnL of each name in each minute, carried forward, then summed
        series = {}
        for s in SYMS:
            last = {}
            for r in csv.DictReader(open(os.path.join(base, f"{s}_pnl.csv"))):
                last[int(float(r["time_s"]) // 60)] = float(r["net_pnl_usd"])
            series[s] = last
        peak = dd = 0.0
        cur = {s: 0.0 for s in SYMS}
        for t in range(9 * 60 + 30, 16 * 60 + 1):
            for s in SYMS:
                if t in series[s]: cur[s] = series[s][t]
            v = sum(cur.values())
            peak = max(peak, v); dd = max(dd, peak - v)
        R[(n, d)] = dict(edge=sum(edge(j) for j in js), net=sum(j["net_pnl_usd"] for j in js), dd=dd,
                         sh=sum(j["maker_shares"] + j["taker_shares"] for j in js),
                         nr=sum(j["net_pnl_no_rebate_usd"] for j in js), msgs=sum(j.get("orders", 0) + j.get("replaces", 0) + j.get("cancels", 0) for j in js))

print(f"{'variant':<22}" + "".join(f"{'edge ' + d[4:]:>10}" for d in DAYS) + f"{'edge 3d':>9}{'net 3d':>9}{'no-reb':>8}{'shares':>10}{'worst dd':>9}")
for n in sorted(names, key=lambda n: -sum(R[(n, d)]["edge"] for d in DAYS)):
    e = [R[(n, d)]["edge"] for d in DAYS]
    print(f"{n:<22}" + "".join(f"{x:10.0f}" for x in e) + f"{sum(e):9.0f}{sum(R[(n, d)]['net'] for d in DAYS):9.0f}"
          f"{sum(R[(n, d)]['nr'] for d in DAYS):8.0f}{sum(R[(n, d)]['sh'] for d in DAYS):10,}{max(R[(n, d)]['dd'] for d in DAYS):9.0f}")
oe = on = 0
print("\nNested selection on edge:")
for d in DAYS:
    tr = [x for x in DAYS if x != d]
    best = max(names, key=lambda n: sum(R[(n, x)]["edge"] for x in tr))
    oe += R[(best, d)]["edge"]; on += R[(best, d)]["net"]
    print(f"  test {d}: picked {best:<22} edge {R[(best, d)]['edge']:7.0f} net {R[(best, d)]['net']:7.0f}   (base: {R[('base', d)]['edge']:7.0f} / {R[('base', d)]['net']:7.0f})")
print(f"  out of sample: edge {oe:.0f}, net {on:.0f}   vs base edge {sum(R[('base', d)]['edge'] for d in DAYS):.0f}, net {sum(R[('base', d)]['net'] for d in DAYS):.0f}")
