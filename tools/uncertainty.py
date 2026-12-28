#!/usr/bin/env python3
"""How sure can we be about a backtest's daily PnL?

    python3 tools/uncertainty.py results/20190130 results/20190730 ...   one folder per day (*_summary.json, *_pnl.csv)
    python3 tools/uncertainty.py --csv daily.csv                          columns day,symbol,net
    python3 tools/uncertainty.py --published                              the day-level figures in BACKTEST_RESULTS.md
    python3 tools/uncertainty.py --coverage                               test the intervals against a known truth
    options: --edge USD (daily edge to detect; default: the observed mean)  --boot 2000  --block-min 30  --seed 7

The day is the independent unit: all names share one market, so 45 names on 3 days are 3 observations, not 135.
Below MIN_DAYS days no interval is presented as a 95% confidence interval (docs/STATISTICS.md has the measured
coverage behind that number). Standard library only."""
import argparse
import csv
import json
import math
import os
import random
import statistics as st
import sys
from collections import defaultdict
from multiprocessing import Pool

from ledger import prefixes

MIN_DAYS = 30        # below this the bootstrap's measured coverage is clearly under 95%
MIN_DAYS_ANY = 10    # below this not even a rough range is offered as one


# ---- distributions -------------------------------------------------------------------------------
def _betacf(a, b, x):
    c, d = 1.0, 1.0 - (a + b) * x / (a + 1)
    d = 1.0 / (d if abs(d) > 1e-300 else 1e-300)
    h = d
    for m in range(1, 500):
        for num in (m * (b - m) * x / ((a + 2 * m - 1) * (a + 2 * m)),
                    -(a + m) * (a + b + m) * x / ((a + 2 * m) * (a + 2 * m + 1))):
            d = 1.0 + num * d
            d = 1.0 / (d if abs(d) > 1e-300 else 1e-300)
            c = 1.0 + num / c
            c = c if abs(c) > 1e-300 else 1e-300
            h *= d * c
        if abs(d * c - 1.0) < 1e-14:
            break
    return h


def _betainc(a, b, x):
    if x <= 0 or x >= 1:
        return 0.0 if x <= 0 else 1.0
    f = math.exp(math.lgamma(a + b) - math.lgamma(a) - math.lgamma(b) + a * math.log(x) + b * math.log(1 - x))
    return f * _betacf(a, b, x) / a if x < (a + 1) / (a + b + 2) else 1 - f * _betacf(b, a, 1 - x) / b


def t_cdf(t, df):
    p = 0.5 * _betainc(df / 2, 0.5, df / (df + t * t))
    return 1 - p if t > 0 else p


def chi2_cdf(x, df):
    a, x = df / 2, x / 2
    term = total = 1 / a
    n = a
    while term > total * 1e-15:
        n += 1
        term *= x / n
        total += term
    return min(1.0, total * math.exp(-x + a * math.log(x) - math.lgamma(a))) if x > 0 else 0.0


def _quantile(cdf, p, lo, hi):
    for _ in range(200):
        m = (lo + hi) / 2
        lo, hi = (m, hi) if cdf(m) < p else (lo, m)
    return (lo + hi) / 2


def t_ppf(p, df):
    return _quantile(lambda x: t_cdf(x, df), p, -1e4, 1e4)


def chi2_ppf(p, df):
    return _quantile(lambda x: chi2_cdf(x, df), p, 0, 40 * df + 100)


# ---- estimators ----------------------------------------------------------------------------------
def pct_interval(draws, level=0.95):
    d = sorted(draws)
    k = (1 - level) / 2
    return d[int(k * len(d))], d[min(len(d) - 1, int((1 - k) * len(d)))]


def day_draws(totals, boot, rng):
    n = len(totals)
    return [sum(rng.choices(totals, k=n)) / n for _ in range(boot)]


def hier_draws(rows, boot, rng):
    """Resample days, then names inside each drawn day. rows: one list of per-name nets per day."""
    n = len(rows)
    return [sum(sum(rng.choices(r, k=len(r))) for r in rng.choices(rows, k=n)) / n for _ in range(boot)]


def minute_draws(days, block, boot, rng):
    """Circular block bootstrap inside each day; the days themselves stay fixed. Mean over days of the day's total."""
    pre = []
    for m in days:  # a drawn block becomes one table lookup
        n, b = len(m), min(block, len(m))
        ext = m + m
        pre.append((n, b, [sum(ext[i:i + b]) for i in range(n)]))
    return [sum(sum(rng.choices(s, k=max(1, round(n / b)))) * n / (max(1, round(n / b)) * b) for n, b, s in pre) / len(pre)
            for _ in range(boot)]


def t_interval(totals, level=0.95):
    n = len(totals)
    m, h = st.mean(totals), t_ppf(0.5 + level / 2, n - 1) * st.stdev(totals) / math.sqrt(n)
    return m - h, m + h


def days_needed(edge, sd, alpha=0.05, power=0.80):
    """Days for a two-sided t-test at `alpha` to see a true daily mean of `edge` with probability `power`."""
    z = st.NormalDist()
    n = max(2.0, ((z.inv_cdf(1 - alpha / 2) + z.inv_cdf(power)) * sd / edge) ** 2)
    for _ in range(50):  # t quantiles instead of normal ones; matters when few days are enough
        df = max(1.0, math.ceil(n) - 1)
        new = ((t_ppf(1 - alpha / 2, df) + t_ppf(power, df)) * sd / edge) ** 2
        if abs(new - n) < 0.5:
            break
        n = max(2.0, (n + new) / 2)
    return max(2, math.ceil(n))


def analyse(rows, minutes=None, names=None, edge=None, boot=2000, block=30, seed=7):
    """rows: {day: [net per name]}; minutes: {day: [desk PnL per minute]} or None. Returns a dict of results."""
    rng = random.Random(seed)
    days = list(rows)
    tot = [sum(rows[d]) for d in days]
    n = len(tot)
    r = {"n": n, "days": dict(zip(days, tot)), "mean": st.mean(tot)}
    if n >= 2:
        sd = r["sd"] = st.stdev(tot)
        r["t95"] = t_interval(tot)
        r["loo"] = {d: (sum(tot) - x) / (n - 1) for d, x in zip(days, tot)}
        if sd > 0:
            r["p_mean_loss"] = t_cdf(-r["mean"] / (sd / math.sqrt(n)), n - 1)
            r["p_next_day_loss"] = t_cdf(-r["mean"] / (sd * math.sqrt(1 + 1 / n)), n - 1)
            half = t_ppf(0.975, n - 1) * sd * math.sqrt(1 + 1 / n)
            r["next_day95"] = (r["mean"] - half, r["mean"] + half)
            r["sd95"] = tuple(sd * math.sqrt((n - 1) / chi2_ppf(p, n - 1)) for p in (0.975, 0.025))
            e = abs(edge if edge else r["mean"])
            if e > 0:
                r["edge"] = e
                r["days_needed"] = tuple(days_needed(e, s) for s in (sd, *r["sd95"]))
        r["day_boot"] = pct_interval(day_draws(tot, boot, rng))
        if max(len(x) for x in rows.values()) > 1:
            r["hier_boot"] = pct_interval(hier_draws(list(rows.values()), boot, rng))
    if minutes:
        r["minute_boot"] = pct_interval(minute_draws([minutes[d] for d in days if minutes.get(d)], block, boot, rng))
    return r


# ---- report --------------------------------------------------------------------------------------
def money(x):
    return f"{'-' if x < 0 else ''}${abs(x):,.0f}"


def pct(p):
    return "under 1%" if p < 0.01 else "over 99%" if p > 0.99 else f"{p:.0%}"


def rng_s(p):
    return f"{money(p[0])} to {money(p[1])}"


def report(title, r):
    n = r["n"]
    print(f"\n{title}\n{'-' * len(title)}")
    print(f"  {n} days: " + ", ".join(f"{d} {money(v)}" for d, v in r["days"].items()))
    print(f"  mean per day {money(r['mean'])}" + (f", day-to-day sd {money(r['sd'])}" if n > 1 else ""))
    if n < 2:
        print("  One day has no measurable day-to-day variation: nothing can be said about other days.")
    elif n < MIN_DAYS_ANY:
        print(f"  NO TRUSTWORTHY INTERVAL: {n} days are {n} observations, however many names and minutes they hold.")
        print(f"    resampling them can only reshuffle those {n} totals: the bootstrap range is {rng_s(r['day_boot'])}")
        print(f"    IF days are independent and normal (neither is checkable at n={n}): {rng_s(r['t95'])}")
        if r["mean"] and all((v > 0) == (r["mean"] > 0) for v in r["days"].values()):
            print(f"    all {n} days have the same sign; a coin flip does that {200 / 2 ** n:.0f}% of the time")
        if "sd95" in r:
            print(f"    the sd itself is only known to be within {rng_s(r['sd95'])}, same assumption")
    else:
        if n < MIN_DAYS:
            print(f"  ROUGH: with {n} days the bootstrap's '95%' range covers the truth clearly less than 95% of the time")
        print(f"  95% interval for the daily mean: {rng_s(r['t95'])} (t), {rng_s(r['day_boot'])} (day bootstrap)")
    if "hier_boot" in r:
        print(f"  days then names resampled: {rng_s(r['hier_boot'])}" + ("  (not a confidence interval)" if n < MIN_DAYS_ANY else ""))
    if "minute_boot" in r:
        print(f"  noise inside these same days (minute blocks): {rng_s(r['minute_boot'])}  (says nothing about other days)")
    if "loo" in r:
        print("  leaving one day out, the mean is " + ", ".join(f"{money(v)} without {d}" for d, v in r["loo"].items())
              if n <= 6 else f"  leaving one day out, the mean ranges {rng_s((min(r['loo'].values()), max(r['loo'].values())))}")
    if "p_mean_loss" in r:
        losing = sum(v < 0 for v in r["days"].values())
        if n < MIN_DAYS_ANY:  # a tiny p-value from three lucky-looking days would be false precision
            print(f"  P(next day loses): {(losing + 1) / (n + 2):.0%} going only by {losing} losing days in {n} (rule of succession); "
                  f"{pct(r['p_next_day_loss'])} if days are normal")
            print(f"  P(true daily mean is a loss): not measurable from {n} days; {pct(r['p_mean_loss'])} if days are normal")
        else:
            print(f"  P(true daily mean is a loss) {pct(r['p_mean_loss'])}, P(next day loses) {pct(r['p_next_day_loss'])} "
                  f"({losing} of {n} days lost)")
        print(f"  under the same assumption a single new day would be surprising only outside {rng_s(r['next_day95'])}")
    if "days_needed" in r:
        a, lo, hi = r["days_needed"]
        print(f"  days to detect {money(r['edge'])}/day (5% test, 80% power): {a:,}; from {lo:,} to {hi:,} given how poorly the sd is known"
              + (f". Plan for at least {MIN_DAYS_ANY}: the sd has to be learned too" if a < MIN_DAYS_ANY else ""))


# ---- inputs --------------------------------------------------------------------------------------
def load_folders(paths):
    rows, minutes, names = {}, {}, {}
    for path in paths:
        day = os.path.basename(os.path.normpath(path))
        if day in rows:
            sys.exit(f"two folders are both called {day}: a day may be counted once only")
        per, mins, seen = [], defaultdict(float), set()
        for p in prefixes(path):
            with open(p + "_summary.json") as f:
                s = json.load(f)
            if s["symbol"] in seen:
                sys.exit(f"{path}: {s['symbol']} appears twice")
            seen.add(s["symbol"])
            per.append(s["net_pnl_usd"])
            if os.path.exists(p + "_pnl.csv"):
                last = {}
                with open(p + "_pnl.csv", newline="") as f:
                    for r in csv.DictReader(f):
                        last[int(float(r["time_s"]) // 60)] = float(r["net_pnl_usd"])
                prev = 0.0
                for m in sorted(last):
                    mins[m] += last[m] - prev
                    prev = last[m]
        if not per:
            sys.exit(f"{path}: no *_summary.json")
        rows[day], names[day] = per, seen
        minutes[day] = [mins[m] for m in range(min(mins), max(mins) + 1)] if mins else []
    if len({frozenset(v) for v in names.values()}) > 1:
        print("warning: the folders do not hold the same names, so part of the day-to-day variation is the universe", file=sys.stderr)
    return rows, minutes


def load_csv(path):
    rows = defaultdict(list)
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            rows[r["day"]].append(float(r["net"]))
    return dict(rows)


# Day-level nets exactly as printed in docs/BACKTEST_RESULTS.md. All are at a 0.20c flat rebate with no market impact,
# and all BEFORE the SEC and FINRA sale fees that round 7 found missing, so every level here is overstated.
D3 = ("30 Jul", "30 Jan", "30 Dec")
PUBLISHED = [
    ("Round 4, four names, names chosen out of sample", (420, 1146, 194)),
    ("Round 5, 16 names, new settings (partly in sample)", (2971, 2715, 2965)),
    ("Round 5, 12 names never used for tuning, new settings", (2276, 933, 2149)),
    ("Round 5, new minus old settings on those 12 names", (2276 - 1787, 933 - 979, 2149 - 1172)),
    ("Round 6, 44 new names, all of them", (2131, 2965, 3980)),
    ("Round 6, 44 new names, names chosen out of sample", (3616, 3574, 5301)),
]


# ---- coverage: the intervals against a known truth -----------------------------------------------
NAMES, HALF_HOURS = 8, 13
COLS = ("day", "hier", "t", "min100", "min30")


CRASH_P, CRASH = 0.02, 15.0
SCENARIOS = ("normal", "occasional large losses", "1 day in 50 is a crash")


def _heavy(rng):  # mean 0, sd 1: mostly small days, now and then a large loss
    x = rng.gauss(0, 1) - (6.0 if rng.random() < 0.04 else 0.0)
    return (x + 0.24) / math.sqrt(1 + 36 * 0.04 * 0.96)


def _cover_job(a):
    n, kind, reps, boot, seed = a
    rng = random.Random(seed)
    shock = _heavy if kind == 1 else (lambda r: r.gauss(0, 1))
    means = [0.10 + 0.05 * i for i in range(NAMES)]
    truth = sum(means)
    var = (0.35 * NAMES) ** 2 + 0.6 ** 2 * NAMES  # of an ordinary day's total
    hit = dict.fromkeys(COLS, 0)
    for _ in range(reps):
        rows, blocks = [], ([], [])
        for _ in range(n):
            common = shock(rng)  # the market: every name feels it
            if kind == 2:
                common += CRASH_P * CRASH - (CRASH if rng.random() < CRASH_P else 0.0)
            rows.append([m + 0.35 * common + 0.6 * shock(rng) for m in means])
            tot = sum(rows[-1])
            z = [rng.gauss(0, math.sqrt(var / HALF_HOURS)) for _ in range(HALF_HOURS)]
            # Two worlds with the same daily totals: all of a day's variance arises independently during the day, or
            # only 30% of it and the rest is common to the whole day. Three days cannot tell which one we are in.
            for k, share in ((0, 1.0), (1, 0.3)):
                x = [v * math.sqrt(share) for v in z]
                c = (tot - sum(x)) / HALF_HOURS
                blocks[k].append([v + c for v in x])
        tot = [sum(r) for r in rows]
        for k, iv in (("day", pct_interval(day_draws(tot, boot, rng))), ("hier", pct_interval(hier_draws(rows, boot, rng))),
                      ("t", t_interval(tot)), ("min100", pct_interval(minute_draws(blocks[0], 1, boot, rng))),
                      ("min30", pct_interval(minute_draws(blocks[1], 1, boot, rng)))):
            hit[k] += iv[0] <= truth <= iv[1]
    return n, kind, reps, hit


def _block_job(a):
    """Does the minute-block bootstrap itself work? AR(1) minutes, one day of 388, the day's true drift known."""
    phi, block, reps, seed = a
    rng = random.Random(seed)
    ok = 0
    for _ in range(reps):
        x, m = rng.gauss(0, 1 / math.sqrt(1 - phi * phi)), []
        for _ in range(388):
            x = phi * x + rng.gauss(0, 1)
            m.append(0.1 + x)
        lo, hi = pct_interval(minute_draws([m], block, 400, rng))
        ok += lo <= 38.8 <= hi
    return phi, block, reps, ok


def coverage(jobs, reps, boot, seed):
    t = [(100, h, reps // 10, boot, seed + 10 * i + h) for i in range(4) for h in range(3)]  # 40% of the reps: slow rows
    t += [(n, h, reps, boot, seed + 100 * n + h) for n in (30, 10, 3) for h in range(3)]
    b = [(phi, blk, reps // 2, seed + blk) for phi in (0.0, 0.8) for blk in (1, 10, 30, 60)]
    acc = defaultdict(lambda: [0, defaultdict(int)])
    with Pool(jobs) as p:
        for n, h, k, hit in p.imap_unordered(_cover_job, t):
            acc[n, h][0] += k
            for m, v in hit.items():
                acc[n, h][1][m] += v
        blocks = p.map(_block_job, b)
    print(f"Share of simulated samples whose nominal 95% interval contained the true daily mean ({reps} samples a row, "
          f"{boot} resamples; +/-{196 * math.sqrt(0.95 * 0.05 / reps):.1f} points of simulation error)\n")
    print("| Days | Daily PnL | Days resampled | Days, then names | t interval | Minutes only, no day-wide effect | Minutes only, 70% day-wide |\n| --- | --- | --- | --- | --- | --- | --- |")
    for (n, h), (k, hit) in sorted(acc.items()):
        print(f"| {n} | {SCENARIOS[h]} | " + " | ".join(f"{hit[m] / k:.1%}" for m in COLS) + " |")
    print("\nMinute-block bootstrap on one 388-minute day whose true drift is known\n")
    print("| Minute-to-minute correlation | " + " | ".join(f"{x}-min blocks" for x in (1, 10, 30, 60)) + " |\n| --- | --- | --- | --- | --- |")
    for phi in (0.0, 0.8):
        print(f"| {phi} | " + " | ".join(f"{ok / k:.1%}" for f, _, k, ok in blocks if f == phi) + " |")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folders", nargs="*")
    ap.add_argument("--csv")
    ap.add_argument("--published", action="store_true")
    ap.add_argument("--coverage", action="store_true")
    ap.add_argument("--edge", type=float)
    ap.add_argument("--boot", type=int, default=2000)
    ap.add_argument("--block-min", type=int, default=30)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--jobs", type=int, default=2)
    ap.add_argument("--reps", type=int, default=500, help="simulated samples per coverage row")
    a = ap.parse_args()
    if a.coverage:
        return coverage(a.jobs, a.reps, 400, a.seed)
    if a.published:
        print("Published before the SEC/FINRA correction of round 7 and without market impact: read these for their SPREAD, not their level.")
        for title, v in PUBLISHED:
            report(title, analyse({d: [x] for d, x in zip(D3, v)}, edge=a.edge, boot=a.boot, seed=a.seed))
        return None
    if bool(a.csv) == bool(a.folders):
        ap.error("give day folders, or --csv, or --published, or --coverage")
    rows, minutes = (load_csv(a.csv), None) if a.csv else load_folders(a.folders)
    report("Net PnL per day", analyse(rows, minutes, edge=a.edge, boot=a.boot, block=a.block_min, seed=a.seed))
    return None


if __name__ == "__main__":
    main()
