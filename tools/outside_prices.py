#!/usr/bin/env python3
"""Would the quotes of BX and PSX have warned the desk? Plan, rules and result: docs/OUTSIDE_PRICES.md. Needs numpy.

    python3 tools/outside_prices.py collect --work results/outside --backtest build/backtest --book-at build/book_at
    python3 tools/outside_prices.py tune    --work results/outside        # tuning days only
    python3 tools/outside_prices.py judge   --work results/outside        # the three judged days, once

Data: data/itch/subsets/DAY (Nasdaq), data/itch/bx/DAY and data/itch/psx/DAY, one SYM_ITCH50.bin per name."""
import argparse
import csv
import json
import os
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TUNE = ("20190130", "20190327", "20190530", "20190730", "20190830")
JUDGE = ("20191030", "20191230", "20200130")
MS = 1_000_000
LEAD = 50_000                             # ns before the fill: a later cancel is too late
BACK = (0, 100 * MS, 1000 * MS)           # the state then, and 100 ms and 1 s before
PLACEBO = 60_000 * MS
HORIZON = 10_000 * MS
OUTSIDE = ("bx", "psx")
PENALTIES = (1.0, 10.0, 100.0, 1e3, 1e4, 1e5)


# ---- collecting: one row per passive fill ------------------------------------------------------------
def book_at(tool, path, times):
    """(bid, bid size, ask, ask size, signed volume) at each time; zeros where the exchange has no file for the name."""
    times = np.asarray(times, dtype=np.int64)
    if not os.path.exists(path):
        return np.zeros((len(times), 5))
    order = np.argsort(times, kind="stable")
    out = subprocess.run([tool, path], input="\n".join(map(str, times[order])), capture_output=True, text=True, check=True).stdout
    got = np.array([line.split(",") for line in out.split()], dtype=float).reshape(-1, 5)
    if len(got) != len(times):
        raise RuntimeError(f"{path}: {len(got)} answers to {len(times)} questions")
    back = np.empty_like(got)
    back[order] = got
    return back


def touch(b, buy):
    """The touch seen from our order: our side's price and size, the other side's; prices grow towards the other side for both."""
    ours, theirs = np.where(buy, b[:, 0], -b[:, 2]), np.where(buy, b[:, 2], -b[:, 0])
    return ours, np.where(buy, b[:, 1], b[:, 3]), theirs, np.where(buy, b[:, 3], b[:, 1]), np.where(buy, b[:, 4], -b[:, 4])


def ticks(x):
    return np.clip(x / 100.0, -5, 5)


def signed_log(x):
    return np.sign(x) * np.log1p(np.abs(x) / 100.0)


def imbalance(a, b):
    return (a - b) / np.maximum(a + b, 1)


def own_features(states, buy):
    now, *before = [touch(b, buy) for b in states]
    ours, our_size, theirs, their_size, volume = now
    f = [ticks(theirs - ours), signed_log(our_size), signed_log(their_size), imbalance(our_size, their_size)]
    for b in before:
        f += [ticks((ours + theirs - b[0] - b[2]) / 2), signed_log(volume - b[4])]
    return np.column_stack(f)


def outside_features(states, nasdaq, buy):
    """One other exchange, against Nasdaq's touch at the same moments (`states` and `nasdaq` are taken at the same times)."""
    columns, gaps = [], []
    for b, n in zip(states, nasdaq):
        ours, our_size, theirs, their_size, volume = touch(b, buy)
        n_ours, _, n_theirs, _, _ = touch(n, buy)
        gone, far = our_size == 0, their_size == 0  # an empty side counts as far away
        gaps.append((np.where(gone, -5, ticks(ours - n_ours)), np.where(far, 5, ticks(theirs - n_theirs)), volume))
        if not columns:
            columns = [gaps[0][0], gaps[0][1], signed_log(our_size), signed_log(their_size), imbalance(our_size, their_size),
                       (gaps[0][0] < 0) * 1.0, (gaps[0][1] > 0) * 1.0, (gaps[0][1] < 0) * 1.0]
    for a, b, v in gaps[1:]:
        columns += [gaps[0][0] - a, gaps[0][1] - b, signed_log(gaps[0][2] - v)]
    return np.column_stack(columns)


def rows(args, cfg, day, sym):
    nasdaq = os.path.join(args.data, "subsets", day, sym + "_ITCH50.bin")
    if not os.path.exists(nasdaq):
        return None
    with tempfile.TemporaryDirectory() as tmp:
        flags = {**cfg["flags"], "--tapes": os.path.join(ROOT, "tools/tapes.csv")}
        subprocess.run([args.backtest, "--itch", nasdaq, "--symbols", sym, "--out", tmp] + [x for kv in flags.items() for x in kv],
                       check=True, capture_output=True)
        with open(os.path.join(tmp, sym + "_fills.csv"), encoding="utf-8") as f:
            fills = [r for r in csv.DictReader(f) if r["liquidity"] == "make"]
    if not fills:
        return None
    t = np.array([int(r["time_s"].split(".")[0]) * 10**9 + int(r["time_s"].split(".")[1]) for r in fills], dtype=np.int64)
    buy = np.array([r["side"] == "B" for r in fills])
    px, qty = np.array([float(r["price_usd"]) for r in fills]), np.array([float(r["qty"]) for r in fills])
    moments = [t - LEAD - b for b in BACK]
    placebo = [m - PLACEBO for m in moments]
    everything = np.concatenate(moments + placebo + [t + HORIZON])
    n = np.split(book_at(args.book_at, nasdaq, everything), 2 * len(BACK) + 1)
    later = n[-1]
    ok = (later[:, 0] > 0) & (later[:, 2] > 0) & (n[0][:, 0] > 0) & (n[0][:, 2] > 0)
    fees = np.where(buy, 0.0, px * float(cfg["flags"]["--sec-fee-per-million"]) / 1e6 + float(cfg["flags"]["--taf-per-share"]))
    worth = 100 * (np.where(buy, 1, -1) * ((later[:, 0] + later[:, 2]) / 2e4 - px) + cfg["tape_rebate_usd"][cfg["symbols"][sym]] - fees)
    outside, shifted = [], []
    for venue in OUTSIDE:
        o = np.split(book_at(args.book_at, os.path.join(args.data, venue, day, sym + "_ITCH50.bin"), everything[:-len(t)]), 2 * len(BACK))
        outside.append(outside_features(o[:len(BACK)], n[:len(BACK)], buy))
        shifted.append(outside_features(o[len(BACK):], n[len(BACK):2 * len(BACK)], buy))
    return dict(worth=worth[ok], qty=qty[ok], half_hour=(t[ok] // (1800 * 10**9)), own=own_features(n[:len(BACK)], buy)[ok],
                outside=np.hstack(outside)[ok], placebo=np.hstack(shifted)[ok], dropped=np.array([(~ok).sum()]))


def collect(args):
    with open(os.path.join(ROOT, "tools/frozen_config.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    os.makedirs(args.work, exist_ok=True)
    for day in TUNE + JUDGE:
        path = os.path.join(args.work, day + ".npz")
        if os.path.exists(path):
            continue
        with ThreadPoolExecutor(args.jobs) as pool:
            got = [r for r in pool.map(lambda s, d=day: rows(args, cfg, d, s), cfg["symbols"]) if r is not None]
        np.savez_compressed(path, **{k: np.concatenate([r[k] for r in got]) for k in got[0]})
        print(f"{day}: {sum(len(r['qty']) for r in got)} passive fills on {len(got)} names, {sum(int(r['dropped'][0]) for r in got)} left out (no mid)", flush=True)


# ---- the two models ------------------------------------------------------------------------------------
def load(work, days):
    return {d: dict(np.load(os.path.join(work, d + ".npz"))) for d in days}


def matrix(day, model):
    return day["own"] if model == "own" else np.hstack([day["own"], day[model]])


class Ridge:
    """Weighted by shares; features scaled on the training data."""

    def __init__(self, days, model, penalty):
        x, y, w = (np.concatenate([f(d) for d in days]) for f in (lambda d: matrix(d, model), lambda d: d["worth"], lambda d: d["qty"]))
        w = w / w.sum()
        self.model, self.mean = model, w @ x
        self.scale = np.sqrt(w @ (x - self.mean) ** 2) + 1e-9
        z = (x - self.mean) / self.scale
        self.base = w @ y
        self.beta = np.linalg.solve((z.T * w) @ z + np.eye(z.shape[1]) * penalty / len(y), (z.T * w) @ (y - self.base))

    def predict(self, day):
        return self.base + (matrix(day, self.model) - self.mean) / self.scale @ self.beta


def fit(days, model):
    def error(p):
        total = 0.0
        for d in days:
            r = Ridge([e for e in days if e is not d], model, p).predict(d) - d["worth"]
            total += float(d["qty"] @ r**2)
        return total
    penalty = min(PENALTIES, key=error)
    return Ridge(days, model, penalty), penalty


def saved(day, ridge):
    """Dollars saved by not having each fill the rule cancels; zero for the others."""
    return np.where(ridge.predict(day) < 0, -day["worth"] * day["qty"] / 100, 0.0)


def bootstrap(days, a, b, rounds=5000, seed=7):
    """95% interval of the mean daily difference a - b: half hours drawn anew within each day."""
    rng, blocks = np.random.default_rng(seed), []
    for i, d in enumerate(days):
        diff = a[i] - b[i]
        blocks.append(np.array([diff[d["half_hour"] == h].sum() for h in np.unique(d["half_hour"])]))
    means = sum(rng.choice(x, (rounds, len(x))).sum(axis=1) for x in blocks) / len(blocks)
    return np.percentile(means, [2.5, 97.5])


def report(names, train, test):
    models = {m: fit(train, m) for m in ("own", "outside", "placebo")}
    gain = {m: [saved(d, r) for d in test] for m, (r, _) in models.items()}
    print("penalties:", {m: p for m, (_, p) in models.items()})
    print("day       fills  all $     saved by own  + outside  + placebo   kept with outside: shares  $   cents/share")
    kept_all = []
    for i, name in enumerate(names):
        d, r = test[i], models["outside"][0]
        keep = r.predict(d) >= 0
        kept, total = float((d["worth"] * d["qty"])[keep].sum() / 100), float(d["worth"] @ d["qty"] / 100)
        kept_all.append(kept)
        print(f"{name} {len(d['qty']):6d} {total:9.0f} {gain['own'][i].sum():12.0f} {gain['outside'][i].sum():10.0f} {gain['placebo'][i].sum():10.0f}"
              f" {d['qty'][keep].sum():20.0f} {kept:7.0f} {100 * kept / max(d['qty'][keep].sum(), 1):8.3f}")
    verdict = {}
    for m in ("outside", "placebo"):
        per_day = [float((a - b).sum()) for a, b in zip(gain[m], gain["own"])]
        low, high = bootstrap(test, gain[m], gain["own"])
        verdict[m] = min(per_day) > 0 and low > 0
        print(f"{m}: more saved than own, a day {[round(x) for x in per_day]}, mean {np.mean(per_day):.0f}, 95% {low:.0f} to {high:.0f}")
    adds = verdict["outside"] and not verdict["placebo"]
    print("1. outside prices add something:", "yes" if adds else "no")
    print("2. worth another look:", "yes" if adds and min(kept_all) > 0 else "no")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("what", choices=("collect", "tune", "judge"))
    ap.add_argument("--work", default="results/outside")
    ap.add_argument("--data", default=os.path.join(ROOT, "data/itch"))
    ap.add_argument("--backtest", default="build/backtest")
    ap.add_argument("--book-at", default="build/book_at")
    ap.add_argument("--jobs", type=int, default=3)
    args = ap.parse_args()
    if args.what == "collect":
        return collect(args)
    tune = load(args.work, TUNE)
    if args.what == "judge":
        return report(JUDGE, list(tune.values()), list(load(args.work, JUDGE).values()))
    for day in TUNE:  # each tuning day scored by a model of the other four
        report([day], [d for k, d in tune.items() if k != day], [tune[day]])
    return None


if __name__ == "__main__":
    main()
