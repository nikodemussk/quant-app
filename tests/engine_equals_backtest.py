#!/usr/bin/env python3
"""Does the trading engine do what the backtest measured? Fill by fill, on recorded days.

    python3 tests/engine_equals_backtest.py [--bin build] [--data data/itch/subsets] [--days 20190130,20190730] [--symbols AMD,QQQ,INTC,CSCO]

Runs mm_engine as a whole program with its default settings and reads the fills from its journal. The backtest, given the
engine's safety settings, must have the same fills: time, side, price and size. With count_in_flight switched off the
backtest must differ on at least one name, or the comparison would not notice whether the engine has it on."""
import argparse
import csv
import os
import struct
import subprocess
import sys
import tempfile

FILE_HEADER, REC, ORDER = 64, struct.Struct("<IIQHHI"), struct.Struct("<qqqqqQBBB5x")  # engine_journal.hpp
TYPE_ORDER, KIND_FILL = 2, 4
SAFETY = ["--strict-pull", "1", "--flatten-when-killed", "0"]


def engine_fills(path, names):
    raw, at, out = open(path, "rb").read(), FILE_HEADER, {n: [] for n in names}
    while at < len(raw):
        size, _, _, kind, sym, _ = REC.unpack_from(raw, at)
        if kind == TYPE_ORDER:
            ts, price, qty, _, _, _, what, side, taker = ORDER.unpack_from(raw, at + REC.size)
            if what == KIND_FILL:
                out[names[sym]].append((f"{ts / 1e9:.6f}", "BS"[side], price, qty, bool(taker)))
        at += size
    return out


def backtest_fills(binary, day, names, count, tmp):
    out = os.path.join(tmp, f"bt{count}")
    result = {}
    for n in names:
        subprocess.run([binary, "--itch", f"{day}/{n}_ITCH50.bin", "--symbols", n, "--out", out, "--count-in-flight", count, *SAFETY], check=True, capture_output=True)
        with open(f"{out}/{n}_fills.csv", newline="") as f:
            result[n] = [(f"{float(r['time_s']):.6f}", r["side"], round(float(r["price_usd"]) * 10_000), int(r["qty"]), r["liquidity"] == "take") for r in csv.DictReader(f)]
    return result


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="build")
    ap.add_argument("--data", default="data/itch/subsets")
    ap.add_argument("--days", default="20190130,20190730")
    ap.add_argument("--symbols", default="AMD,QQQ,INTC,CSCO")
    a = ap.parse_args()
    bad = ran = noticed = 0
    for day in a.days.split(","):
        root = f"{a.data}/{day}"
        names = [n for n in a.symbols.split(",") if os.path.exists(f"{root}/{n}_ITCH50.bin")]
        if not names:
            print(f"skipped: no {root}")
            continue
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([f"{a.bin}/mm_engine", "--root", root, "--symbols", ",".join(names), "--run-dir", tmp, "--speed", "0", "--no-warm", "1",
                            "--exit-when-done", "1", "--new-session", "1"], check=True, capture_output=True)
            engine = engine_fills(f"{tmp}/engine.journal", names)
            on, off = (backtest_fills(f"{a.bin}/backtest", root, names, c, tmp) for c in "10")
        for n in names:
            same = engine[n] == on[n] and len(on[n]) > 0
            ran, bad, noticed = ran + 1, bad + (not same), noticed + (on[n] != off[n])
            print(f"{'ok  ' if same else 'FAIL'} {day} {n:<5} engine {len(engine[n])} fills, backtest {len(on[n])}{'' if on[n] == off[n] else ', without count_in_flight they differ'}")
    if ran and not noticed:
        print("FAIL: none of these days shows whether count_in_flight is on")
    return 1 if bad or (ran and not noticed) else 0


if __name__ == "__main__":
    sys.exit(main())
