#!/usr/bin/env python3
"""Live symbol selection, index hedge and closing auction on synthetic days (docs/PORTFOLIO_EXPERIMENTS.md).

    tools/portfolio_experiment.py tune    --bin build --work DIR    tuning seeds, prints the grid
    tools/portfolio_experiment.py holdout --bin build --work DIR    held-out seeds, frozen settings, paired results

Each seed is one synth_market day (generated, replayed by every variant, deleted). The market is invented: these
numbers show what the mechanisms do and cost, not what they would earn. Standard library only.
"""
import argparse, concurrent.futures as cf, csv, glob, json, math, os, random, shutil, statistics as st, subprocess, sys

SYMS = "ZSIDX,ZSBNK,ZSTEL,ZSCAR,ZSOIL,ZSCHP,ZSBIO,ZSNET"
TUNE, HOLD = range(201, 209), range(301, 331)
CONF = 1 - 0.05 / 6  # six confirmatory comparisons


def hedge(th, tg):
    return ["--hedge", "ZSIDX", "--hedge-threshold-usd", str(th), "--hedge-target-usd", str(tg)]


def select(enter, exit_, markout):
    return ["--select", "1", "--select-enter-spread", str(enter), "--select-exit-spread", str(exit_), "--select-exit-markout", str(markout)]


GRID = {"base": []}
for th in (50_000, 100_000, 200_000):
    for tg in (0, th // 2):
        GRID[f"hedge {th//1000}k->{tg//1000}k"] = hedge(th, tg)
for sp in ((1.3, 1.6), (3.5, 4.5)):
    for mo in (-0.1, -0.3, -99):
        GRID[f"select spread {sp[1]} markout {mo}"] = select(*sp, mo)

# Frozen after tuning (see the document); the hold-out runs exactly these.
FROZEN_SELECT = select(3.5, 4.5, -99)
FROZEN_HEDGE = hedge(200_000, 100_000)


def frozen():
    if FROZEN_SELECT is None or FROZEN_HEDGE is None:
        sys.exit("nothing frozen yet: run tune first")
    a = ["--auction", "1"]
    return {"base": [], "select": FROZEN_SELECT, "hedge": FROZEN_HEDGE, "auction": a, "all": FROZEN_SELECT + FROZEN_HEDGE + a,
            "auction, 1 tick worse": a + ["--auction-slippage-ticks", "1"], "auction, 3 ticks worse": a + ["--auction-slippage-ticks", "3"],
            "strict pull": ["--strict-pull", "1"]}


def measure(out):
    """Desk totals for one run: net, edge (10 s markout less fees), sd of 1-minute PnL, drawdown, shares taken."""
    net = edge = 0.0
    taken = fills = 0
    for f in glob.glob(out + "/*_summary.json"):
        s = json.load(open(f))
        net += s["net_pnl_usd"]
        edge += s["markout_10s"] * (s["maker_shares"] + s["taker_shares"]) - s["fees_usd"]
        taken += s["taker_shares"]
        fills += s["fills"]
        if s["kill_switch"]:
            sys.exit(f"kill switch tripped in {f}")
    t0, t1, step = 34260, 57570, 10
    desk = [0.0] * ((t1 - t0) // step + 1)
    for f in glob.glob(out + "/*_pnl.csv"):
        at, v = 0, 0.0
        for r in csv.reader(open(f)):
            if r[0] == "time_s":
                continue
            k = math.ceil((float(r[0]) - t0) / step)
            while at < min(k, len(desk)):  # last value known at each grid point
                desk[at] += v
                at += 1
            v = float(r[1])
        for i in range(at, len(desk)):
            desk[i] += v
    minute = [b - a for a, b in zip(desk[::6], desk[6::6])]
    peak = dd = 0.0
    for v in desk:
        peak = max(peak, v)
        dd = max(dd, peak - v)
    auction = sum(json.load(open(f))["auction_shares"] for f in glob.glob(out + "/*_features.json"))
    return {"net": net, "edge": edge, "sd1m": st.pstdev(minute), "dd": dd, "taken": taken, "auction": auction, "fills": fills}


def one_seed(a):
    seed, variants, binaries, work = a
    day, out = f"{work}/day{seed}", f"{work}/out{seed}"
    subprocess.run([f"{binaries}/synth_market", "--root", day, "--seed", str(seed)], check=True, stdout=subprocess.DEVNULL)
    res = {}
    for name, flags in variants.items():
        shutil.rmtree(out, ignore_errors=True)
        subprocess.run([f"{binaries}/backtest", "--portfolio", day, "--symbols", SYMS, "--out", out] + flags, check=True, stdout=subprocess.DEVNULL)
        res[name] = measure(out)
    shutil.rmtree(day)
    shutil.rmtree(out)
    return seed, res


def t_quantile(p, df):
    """Inverse Student t by bisection on the integral of the density."""
    c = math.exp(math.lgamma((df + 1) / 2) - math.lgamma(df / 2)) / math.sqrt(df * math.pi)

    def cdf(x, n=2000):
        h = x / n
        f = lambda u: c * (1 + u * u / df) ** (-(df + 1) / 2)
        return 0.5 + h / 3 * (f(0) + f(x) + sum((4 if i % 2 else 2) * f(i * h) for i in range(1, n)))
    lo, hi = 0.0, 50.0
    for _ in range(60):
        m = (lo + hi) / 2
        lo, hi = (m, hi) if cdf(m) < p else (lo, m)
    return lo


def ci(d):
    half = t_quantile(1 - (1 - CONF) / 2, len(d) - 1) * st.stdev(d) / math.sqrt(len(d))
    return st.mean(d), st.mean(d) - half, st.mean(d) + half


def sd_ratio(a, b, n=4000):
    """Day-to-day sd of a over that of b, with a paired bootstrap interval."""
    r = random.Random(1)
    xs = []
    for _ in range(n):
        k = [r.randrange(len(a)) for _ in a]
        xs.append(st.stdev(a[i] for i in k) / st.stdev(b[i] for i in k))
    xs.sort()
    q = (1 - CONF) / 2
    return st.stdev(a) / st.stdev(b), xs[int(q * n)], xs[int((1 - q) * n)]


ap = argparse.ArgumentParser()
ap.add_argument("mode", choices=["tune", "holdout"])
ap.add_argument("--bin", default="build")
ap.add_argument("--work", default="results/portfolio")
ap.add_argument("--jobs", type=int, default=2)
args = ap.parse_args()
os.makedirs(args.work, exist_ok=True)
variants = GRID if args.mode == "tune" else frozen()
seeds = TUNE if args.mode == "tune" else HOLD
with cf.ProcessPoolExecutor(args.jobs) as ex:
    rows = dict(ex.map(one_seed, [(s, variants, args.bin, args.work) for s in seeds]))
json.dump(rows, open(f"{args.work}/{args.mode}.json", "w"), indent=1)

col = lambda v, k: [rows[s][v][k] for s in seeds]
print(f"{len(seeds)} seeds, desk per day, synthetic market (not evidence of profit)")
print(f"{'variant':34} {'net':>8} {'sd(net)':>8} {'edge':>8} {'sd 1min':>8} {'drawdn':>8} {'taken':>9} {'auction':>8}")
for v in variants:
    print(f"{v:34} {st.mean(col(v,'net')):8.0f} {st.stdev(col(v,'net')):8.0f} {st.mean(col(v,'edge')):8.0f} {st.mean(col(v,'sd1m')):8.1f} "
          f"{st.mean(col(v,'dd')):8.0f} {st.mean(col(v,'taken')):9.0f} {st.mean(col(v,'auction')):8.0f}")
if args.mode == "holdout":
    print(f"\npaired difference to base, {CONF:.2%} intervals (Student t; sd ratio: paired bootstrap)")
    for v in list(variants)[1:]:
        for k in ("net", "edge", "sd1m", "dd"):
            m, lo, hi = ci([a - b for a, b in zip(col(v, k), col("base", k))])
            print(f"{v:34} {k:5} {m:9.1f} [{lo:9.1f}, {hi:9.1f}]")
        print(f"{v:34} day-to-day sd ratio {'%.2f [%.2f, %.2f]' % sd_ratio(col(v, 'net'), col('base', 'net'))}")
