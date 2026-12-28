"""Leave-one-day-out backtests of the drift signal and the edge gate.

    python tools/cv_signal.py [--lat 50] [--out results/signal]

For each test day the signal model used is the one fitted WITHOUT that day (models/signal_<h>_without_<day>.txt),
so no backtest ever sees a model that was fitted on its own data. Variants:
    fair  = micro (current default) | s1 (1 s model) | s5 (5 s model)
    gate  = off | min edge in ticks
    R2    = on (0.5) | off
Selection is nested: for each test day, the variant with the best total on the OTHER two days is picked, and
only its result on the test day counts toward the out-of-sample total.
"""
import argparse, itertools, json, os, subprocess
from concurrent.futures import ThreadPoolExecutor

DAYS = ["20190730", "20190130", "20191230"]
SYMS = ["AAPL", "MSFT", "INTC", "CSCO", "AMD", "QQQ"]
ap = argparse.ArgumentParser()
ap.add_argument("--lat", default="50")
ap.add_argument("--out", default="results/round4")
ap.add_argument("--root", default="data/itch/subsets")
ap.add_argument("--bin", default="build/backtest")
ap.add_argument("--jobs", type=int, default=os.cpu_count())
args = ap.parse_args()

ap2 = None
GRID = {
    # name: extra backtest args ({day} = the test day, so each day uses the model fitted without it)
    "default": [],
    "prorata_default": ["--queue-model", "prorata"],
    "R3": ["--max-spread-ticks", "1"],
    "noR2": ["--pull-imbalance", "2"],
}
S1 = ["--signal-model", "models/signal_1s_without_{day}.txt"]
S5 = ["--signal-model", "models/signal_5s_without_{day}.txt"]
for g in [None, 0.75, 1.0]:
    for nm, S in [("s1", S1), ("s5", S5)]:
        gate = [] if g is None else ["--edge-gate", "1", "--min-edge-ticks", str(g)]
        GRID[f"{nm}_g{g or 'off'}"] = S + gate
        GRID[f"{nm}_g{g or 'off'}_R3"] = S + gate + ["--max-spread-ticks", "1"]
for L in [500, 1000, 2000]:
    for act, flag in [("back", "1"), ("pull", "0")]:
        Lr = ["--min-level-qty", str(L), "--thin-step-back", flag]
        GRID[f"L{L}{act}"] = Lr
        GRID[f"L{L}{act}_R3"] = Lr + ["--max-spread-ticks", "1"]
        GRID[f"L{L}{act}_s1_g0.75"] = Lr + S1 + ["--edge-gate", "1", "--min-edge-ticks", "0.75"]
        GRID[f"L{L}{act}_noexempt"] = Lr + ["--thin-exempt-reducing", "0"]
        GRID[f"L{L}{act}_s1_g1.0"] = Lr + S1 + ["--edge-gate", "1", "--min-edge-ticks", "1.0"]
variants = list(GRID)


def job(name, day, sym):
    out = os.path.join(args.out, f"lat{args.lat}", name, day)
    summ = os.path.join(out, f"{sym}_summary.json")
    if os.path.exists(summ):
        return
    cmd = [args.bin, "--itch", os.path.join(args.root, day, f"{sym}_ITCH50.bin"), "--symbols", sym, "--out", out,
           "--latency-us", args.lat] + [a.format(day=day) for a in GRID[name]]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


jobs = [(v, d, s) for v in variants for d in DAYS for s in SYMS]
with ThreadPoolExecutor(args.jobs) as ex:
    list(ex.map(lambda t: job(*t), jobs))


def load(name, day, sym):
    return json.load(open(os.path.join(args.out, f"lat{args.lat}", name, day, f"{sym}_summary.json")))


def edge(j):
    """Spread PnL: 10 s markout of every fill plus fees. Strips out inventory PnL, which on 3 days is mostly luck."""
    n = j["maker_shares"] + j["taker_shares"]
    p = j["params"]
    return n * j["markout_10s"] - (j["maker_shares"] * p["maker_fee_e4"] + j["taker_shares"] * p["taker_fee_e4"]) / 1e4


tot = {}
for name in variants:
    for d in DAYS:
        js = [load(name, d, s) for s in SYMS]
        tot[(name, d)] = dict(net=sum(j["net_pnl_usd"] for j in js), sh=sum(j["maker_shares"] + j["taker_shares"] for j in js),
                              edge=sum(edge(j) for j in js))

for metric in ["edge", "net"]:
    print(f"\n{metric} $ at {args.lat} us, 6 symbols ({'10 s markout + fees' if metric == 'edge' else 'net PnL incl. inventory'})")
    print(f"{'variant':<24}" + "".join(f"{d:>10}" for d in DAYS) + f"{'3-day':>9}{'shares':>11}{'c/share':>9}")
    for n in sorted(variants, key=lambda v: -sum(tot[(v, d)][metric] for d in DAYS)):
        t = sum(tot[(n, d)][metric] for d in DAYS)
        sh = sum(tot[(n, d)]["sh"] for d in DAYS)
        print(f"{n:<24}" + "".join(f"{tot[(n, d)][metric]:10.0f}" for d in DAYS) + f"{t:9.0f}{sh:11,}{100 * t / max(sh, 1):9.3f}")

print("\nNested selection on edge (pick on the other two days, score on the test day):")
o_e = o_n = 0.0
for d in DAYS:
    train = [x for x in DAYS if x != d]
    best = max(variants, key=lambda v: sum(tot[(v, x)]["edge"] for x in train))
    o_e += tot[(best, d)]["edge"]; o_n += tot[(best, d)]["net"]
    print(f"  test {d}: picked {best:<22} edge {tot[(best, d)]['edge']:7.0f} net {tot[(best, d)]['net']:7.0f}"
          f"   (default: edge {tot[('default', d)]['edge']:7.0f} net {tot[('default', d)]['net']:7.0f})")
print(f"  out-of-sample: edge {o_e:.0f}, net {o_n:.0f}   vs default edge {sum(tot[('default', d)]['edge'] for d in DAYS):.0f}, "
      f"net {sum(tot[('default', d)]['net'] for d in DAYS):.0f}")
