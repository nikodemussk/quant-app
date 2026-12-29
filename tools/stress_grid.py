#!/usr/bin/env python3
"""Sweep latency, market impact, rebate and fees together, and find where the strategy stops making money.

    python3 tools/stress_grid.py --data data/itch/subsets/20190130 --data data/itch/subsets/20190730 [--symbols A,B]
        [--latencies-us 5,50,200,500,2000] [--impacts-s 0,60,600] [--rebates-c 0,0.05,0.10,0.13,0.18,0.20,0.25,0.30]
        [--fee-scales 0,1,2] [--backtest build/backtest] [--jobs 2] [--out results/stress] [--extra "--qty 100"]

Only latency and impact change what gets filled, so only those are replayed. Rebate, taker fee and regulatory fees do
not reach any quoting decision in the default configuration, so they are priced from the fill ledger, exactly. Flags that
break that (--edge-gate, --toxicity, --select, --stop-loss-usd) and runs near the engine's loss stop are refused. `--verify 1` proves it by replaying two
corners of the grid with the real fees.

--data is a folder of <SYM>_ITCH50.bin files for one day; repeat it to add days (results are summed).
Writes grid.csv (every cell), breakeven.csv and a self-contained stress.html."""
import argparse
import csv
import json
import os
import shlex
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

from ledger import SEC_PER_MILLION, TAF_PER_SHARE, e4, fees_drive_quotes, load_run


def floats(s):
    return [float(x) for x in s.split(",") if x]


def replay(binary, path, sym, out, lats, impact, extra, fees=()):
    cmd = [binary, "--itch", path, "--symbols", sym, "--out", out, "--sweep-latency", ",".join(f"{x:g}" for x in lats),
           "--impact-half-life-s", f"{impact:g}", *fees, *extra]
    if hasattr(os, "nice"):
        cmd = ["nice", "-n", "10"] + cmd
    p = subprocess.run(cmd, capture_output=True, text=True, check=False)
    res = {lat: os.path.join(out, sym + (f"_lat{int(lat)}us" if len(lats) > 1 else "")) for lat in lats}
    if p.returncode or not all(os.path.exists(x + "_summary.json") for x in res.values()):
        raise RuntimeError(f"backtest failed for {path}: {p.stderr[-400:]}")
    return res


def breakeven_c(gross_less_other, maker_shares):
    """Rebate (cents a share) at which net is zero; None when nothing was filled passively."""
    return None if maker_shares == 0 else -gross_less_other / maker_shares / 100.0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--data", action="append", required=True)
    ap.add_argument("--symbols", default="")
    ap.add_argument("--latencies-us", type=floats, default=[5, 50, 200, 500, 2000])
    ap.add_argument("--impacts-s", type=floats, default=[0, 60, 600])
    ap.add_argument("--rebates-c", type=floats, default=[0, 0.05, 0.10, 0.13, 0.18, 0.20, 0.25, 0.30])
    ap.add_argument("--fee-scales", type=floats, default=[0, 1, 2], help="multiples of today's SEC and FINRA fees")
    ap.add_argument("--take-fee", type=float, default=0.0030)
    ap.add_argument("--backtest", default="build/backtest")
    ap.add_argument("--jobs", type=int, default=2)
    ap.add_argument("--out", default="results/stress")
    ap.add_argument("--extra", default="", help="more backtest flags, passed through")
    ap.add_argument("--verify", type=int, default=0)
    ap.add_argument("--label", default="")
    a = ap.parse_args()
    extra = shlex.split(a.extra)
    kv = dict(zip(extra[::2], extra[1::2]))
    for flag in ("--edge-gate", "--toxicity", "--select", "--stop-loss-usd"):
        if kv.get(flag, "0") != "0":
            sys.exit(f"{flag} makes trading depend on the rebate, so fees cannot be priced after the fact")
    for flag in ("--rebate", "--take-fee", "--sec-fee-per-million", "--taf-per-share", "--latency-us", "--sweep-latency",
                 "--impact-half-life-s", "--itch", "--dir", "--portfolio", "--out", "--symbols"):
        if flag in kv:
            sys.exit(f"{flag} is set by the grid itself, not through --extra")
    if any(abs(r * 100 - round(r * 100)) > 1e-9 for r in a.rebates_c):
        sys.exit("rebates must be whole hundredths of a cent: the engine rounds finer ones")
    if any(x != int(x) for x in a.latencies_us):
        sys.exit("latencies must be whole microseconds")
    want = [s for s in a.symbols.split(",") if s]
    files = []
    for d in a.data:
        have = sorted(f[: -len("_ITCH50.bin")] for f in os.listdir(d) if f.endswith("_ITCH50.bin"))
        miss = set(want) - set(have)
        if miss or not have:
            sys.exit(f"{d}: no data for {', '.join(sorted(miss)) or 'any symbol'}")
        files += [(d, s) for s in (want or have)]
    os.makedirs(a.out, exist_ok=True)

    cells = {(lat, imp): [] for lat in a.latencies_us for imp in a.impacts_s}
    with tempfile.TemporaryDirectory(dir=a.out) as tmp, ThreadPoolExecutor(a.jobs) as pool:
        def one(job):
            i, (d, s), imp = job
            runs = replay(a.backtest, os.path.join(d, s + "_ITCH50.bin"), s, os.path.join(tmp, str(i)), a.latencies_us, imp, extra)
            return imp, {lat: load_run(p) for lat, p in runs.items()}
        jobs = [(i, f, imp) for i, (f, imp) in enumerate((f, imp) for f in files for imp in a.impacts_s)]
        for imp, runs in pool.map(one, jobs):
            for lat, run in runs.items():
                spread_fee = max(a.rebates_c) / 100 * run.maker_shares + abs(run.fees(0, a.take_fee)[2] / 1e4) * max(a.fee_scales)
                why = fees_drive_quotes(run.summary, extra_fee_usd=spread_fee)
                if why:
                    sys.exit(f"{run.prefix}: cannot reprice fees because {why}")
                run.fills = []  # aggregates are enough from here on
                cells[lat, imp].append(run)
        if a.verify:
            check(a, files[0], tmp, extra)

    rows, be = [], []
    for (lat, imp), runs in cells.items():
        maker = sum(r.maker_shares for r in runs)
        for k in a.fee_scales:
            base = sum(r.net(0, a.take_fee, SEC_PER_MILLION * k, TAF_PER_SHARE * k) for r in runs)
            be.append((lat, imp, k, breakeven_c(base, maker), base / 1e4, maker))
            rows += [(lat, imp, k, c, (base + e4(c / 100) * maker) / 1e4, maker) for c in a.rebates_c]
    with open(os.path.join(a.out, "grid.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(("latency_us", "impact_half_life_s", "fee_scale", "rebate_cents", "net_usd", "maker_shares"))
        w.writerows((f"{la:g}", f"{i:g}", f"{k:g}", f"{c:g}", f"{n:.4f}", m) for la, i, k, c, n, m in rows)
    with open(os.path.join(a.out, "breakeven.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(("latency_us", "impact_half_life_s", "fee_scale", "breakeven_rebate_cents", "net_without_rebate_usd", "maker_shares"))
        w.writerows((f"{la:g}", f"{i:g}", f"{k:g}", "" if b is None else f"{b:.4f}", f"{n:.4f}", m) for la, i, k, b, n, m in be)

    label = a.label or f"{len(a.data)} day(s), {len({s for _, s in files})} symbol(s): {', '.join(a.data)}"
    data = {"label": label, "lat": a.latencies_us, "imp": a.impacts_s, "fee": a.fee_scales, "reb": a.rebates_c,
            "net": {f"{la:g}|{i:g}|{k:g}|{c:g}": round(n, 2) for la, i, k, c, n, _ in rows},
            "be": {f"{la:g}|{i:g}|{k:g}": b for la, i, k, b, _, _ in be}}
    here = os.path.dirname(os.path.abspath(__file__))
    with open(os.path.join(here, "stress_grid.html"), encoding="utf-8") as f:
        page = f.read()
    with open(os.path.join(a.out, "stress.html"), "w", encoding="utf-8") as f:
        f.write(page.replace("/*DATA*/null", json.dumps(data).replace("<", "\\u003c")))

    mid = 1.0 if 1.0 in a.fee_scales else a.fee_scales[0]
    print(f"{label}\nbreak-even rebate, cents a share, at {mid:g}x sale fees (negative: profitable even paying to post)")
    print(f"{'latency us':>12}" + "".join(f"{'no impact' if i == 0 else f'{i:g} s impact':>15}" for i in a.impacts_s))
    lookup = {(la, i, k): b for la, i, k, b, _, _ in be}
    for la in a.latencies_us:
        print(f"{la:12g}" + "".join(f"{'no fills' if lookup[la, i, mid] is None else format(lookup[la, i, mid], '.3f'):>15}" for i in a.impacts_s))
    print(f"{len(files) * len(a.impacts_s)} replays, {len(rows)} grid cells -> {a.out}/stress.html, grid.csv, breakeven.csv")


def check(a, file, tmp, extra):
    """Replay with the real fee flags at the extreme corners and compare with the repriced ledger."""
    d, s = file
    path, imp = os.path.join(d, s + "_ITCH50.bin"), a.impacts_s[-1]
    base = replay(a.backtest, path, s, os.path.join(tmp, "v0"), a.latencies_us, imp, extra)
    for n, (c, k) in enumerate(((min(a.rebates_c), max(a.fee_scales)), (max(a.rebates_c), min(a.fee_scales)))):
        sec, taf = SEC_PER_MILLION * k, TAF_PER_SHARE * k
        real = replay(a.backtest, path, s, os.path.join(tmp, f"v{n + 1}"), a.latencies_us, imp, extra,
                      ("--rebate", f"{c / 100:.4f}", "--take-fee", f"{a.take_fee}", "--sec-fee-per-million", f"{sec}", "--taf-per-share", f"{taf}"))
        for lat in a.latencies_us:
            got = load_run(base[lat]).net(c / 100, a.take_fee, sec, taf) / 1e4
            exp = load_run(real[lat]).summary["net_pnl_usd"]
            if abs(got - exp) > 0.0101:
                sys.exit(f"VERIFY FAILED {s} latency {lat:g}: repriced {got:.4f}, replayed {exp}")
    print(f"verified: repriced fees equal {2 * len(a.latencies_us)} real replays of {s} to the cent")


if __name__ == "__main__":
    main()
