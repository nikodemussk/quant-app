#!/usr/bin/env python3
"""Run the frozen configuration on a new day, once, and write down what happened.

    python3 tools/fresh_day.py data/itch/subsets/20190829 [--backtest build/backtest] [--jobs 2] [--allow-missing 1]
    python3 tools/fresh_day.py --status                       show the log and check its hash chain
    python3 tools/fresh_day.py --freeze "why it changed"      accept the current config and engine as the frozen ones

A new day is evidence only if nothing was chosen after seeing it. So this refuses to run when
  - tools/frozen_config.json is not the configuration recorded as frozen;
  - the engine no longer trades the way it did when frozen (a small built-in session must give the same fills);
  - the day, or the same data under another folder name, has been used before;
  - names are missing (--allow-missing 1 accepts that and records which).
The attempt is logged before the backtest starts, so looking and not logging is not possible with this tool. The log
(docs/fresh_days.jsonl) is append-only and hash-chained: commit it. It is a guard against fooling yourself, not
against someone determined to edit files."""
import argparse
import datetime as dt
import hashlib
import json
import os
import random
import struct
import subprocess
import sys
import tempfile
from collections import deque
from concurrent.futures import ThreadPoolExecutor

from ledger import SEC_PER_MILLION, TAF_PER_SHARE, load_run
from pnl_attribution import PARTS, attribute

HERE = os.path.dirname(os.path.abspath(__file__))


def digest(obj):
    return hashlib.sha256(json.dumps(obj, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


# ---- the log -------------------------------------------------------------------------------------
def read_log(path):
    entries, prev = [], "0" * 64
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            for n, line in enumerate(f, 1):
                e = json.loads(line)
                h = e.pop("hash")
                if e["prev"] != prev or digest(e) != h:
                    sys.exit(f"REFUSED: {path} line {n} breaks the hash chain: the log was edited")
                e["hash"] = prev = h
                entries.append(e)
    return entries


def append(path, entries, kind, **fields):
    e = {"n": len(entries) + 1, "utc": dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"), "kind": kind, **fields,
         "prev": entries[-1]["hash"] if entries else "0" * 64}
    e["hash"] = digest(e)
    with open(path, "a", encoding="utf-8") as f:
        f.write(json.dumps(e) + "\n")
        f.flush()
        os.fsync(f.fileno())
    entries.append(e)


# ---- running the engine --------------------------------------------------------------------------
def run_symbol(binary, path, sym, out, flags):
    cmd = [binary, "--itch", path, "--symbols", sym, "--out", out] + [x for kv in flags.items() for x in kv]
    p = subprocess.run((["nice", "-n", "10"] if os.name == "posix" else []) + cmd, capture_output=True, text=True, check=False)
    prefix = os.path.join(out, sym)
    if p.returncode or not os.path.exists(prefix + "_summary.json"):
        raise RuntimeError(f"backtest failed on {sym}: {p.stderr[-300:]}")
    return load_run(prefix)


def write_canary(path, seed=3, events=400_000):
    """A deterministic one-tick market in ITCH 5.0. Python's random() is the same on every platform."""
    rnd, t, oid, px = random.Random(seed).random, 34_200 * 10**9, 0, 200_000
    book = {"B": {}, "S": {}}
    with open(path, "wb") as f:
        def msg(kind, body):
            m = kind + struct.pack(">HH", 1, 0) + t.to_bytes(6, "big") + body
            f.write(struct.pack(">H", len(m)) + m)

        def add(side, p):
            nonlocal oid
            oid += 1
            q = 100 * (1 + int(rnd() * 5))
            book[side].setdefault(p, deque()).append([oid, q])
            msg(b"A", struct.pack(">Q", oid) + side.encode() + struct.pack(">I", q) + b"CANARY  " + struct.pack(">I", p))
        msg(b"R", b"CANARY  Q" + b"\0" * 19)
        for i in range(1, 6):
            for _ in range(4):
                add("B", px - 100 * i)
                add("S", px + 100 * (i - 1))
        for _ in range(events):
            t += int(2 * rnd() * 23_400e9 / events)
            if t >= 57_600 * 10**9:
                break
            bid, ask = max(book["B"]), min(book["S"])
            u, side = rnd(), "B" if rnd() < 0.5 else "S"
            if u < 0.50:
                d = int(rnd() * 4) * 100
                add(side, (ask - 100 - d) if side == "B" else (bid + 100 + d))
                continue
            p = (bid if side == "B" else ask) if u > 0.72 else sorted(book[side], reverse=side == "B")[int(rnd() * rnd() * len(book[side]))]
            level = book[side][p]
            if len(book[side]) == 1 and len(level) == 1:  # never empty a side
                continue
            if u > 0.97:  # an order displayed a tick away from the price it trades at; or one never displayed at all
                o = level[-1]
                better = p + 100 if side == "B" else p - 100
                if u > 0.985:
                    msg(b"P", struct.pack(">QcI", 0, b"B", 100) + b"CANARY  " + struct.pack(">IQ", better, 1))
                    continue
                q = min(o[1], 100)
                o[1] -= q
                msg(b"C", struct.pack(">QIQcI", o[0], q, 1, b"Y", better))
                if o[1] == 0:
                    level.pop()
            elif u > 0.72:  # a trade against the front of the queue
                o = level[0]
                q = min(o[1], 100 * (1 + int(rnd() * 5)))
                o[1] -= q
                msg(b"E", struct.pack(">QIQ", o[0], q, 1))
                if o[1] == 0:
                    level.popleft()
            else:
                o = level[int(rnd() * len(level))]
                level.remove(o)
                msg(b"D", struct.pack(">Q", o[0]))
            if not level:
                del book[side][p]


# The canary trades near $20, so limits meant for real names would never bind and a change in how the engine applies them
# would go unnoticed. Each one in use gets a session of its own, tight enough to matter. (The daily stop has none: the canary
# never loses. tests/portfolio_tests.cpp covers it.)
CANARY_LIMITS = {"--select-max-price": "21.01", "--max-pos-usd": "8000"}


def canary_sessions(flags):
    flags = {k: v for k, v in flags.items() if k not in ("--tape-rebates", "--tapes")}  # an invented stock is listed on no tape
    return [flags] + [{**flags, limit: tight} for limit, tight in CANARY_LIMITS.items() if limit in flags]


def fingerprint(binary, flags):
    """(hash of every fill the engine makes in the canary sessions, number of fills)."""
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "c.bin")
        write_canary(path)
        sessions = [run_symbol(binary, path, "CANARY", tmp, f).fills for f in canary_sessions(flags)]
    if len(sessions[0]) < 50:
        sys.exit("the built-in session produced too few fills to identify the engine")
    return digest([[[round(f.t * 1e9), f.sign, f.px, f.qty, f.maker] for f in fills] for fills in sessions]), sum(map(len, sessions))


def data_id(files):
    h = hashlib.sha256()
    for sym, path in sorted(files.items()):
        h.update(sym.encode() + b"\0")
        with open(path, "rb") as f:
            for chunk in iter(lambda: f.read(1 << 20), b""):
                h.update(chunk)
    return h.hexdigest()


def file_ids(files):
    return {s: data_id({s: p})[:16] for s, p in files.items()}


def show_status(log):
    for e in log:
        print(e["utc"], e["kind"], e.get("day", ""), f"net ${e['net_usd']:,.2f}" if "net_usd" in e else e.get("reason", ""))
    print(f"{len(log)} entries, hash chain intact")


def freeze(path, log, cfg, backtest, reason):
    fp, n = fingerprint(backtest, cfg["flags"])
    append(path, log, "freeze", reason=reason, config=digest(cfg), engine=fp)
    print(f"frozen: config {digest(cfg)[:12]}, engine {fp[:12]} ({n} canary fills)")


def refuse(why):
    sys.exit("REFUSED: " + why)


def trading_day(folder):
    day = os.path.basename(os.path.normpath(folder))
    try:
        weekday = dt.datetime.strptime(day, "%Y%m%d").weekday()
    except ValueError:
        refuse(f"the folder must be named YYYYMMDD, not {day}")
    if weekday > 4:
        refuse(f"{day} is a weekend")
    return day


def last_freeze(log, cfg):
    frozen = next((e for e in reversed(log) if e["kind"] == "freeze"), None)
    if frozen is None:
        refuse("nothing has been frozen yet (--freeze)")
    if digest(cfg) != frozen["config"]:
        refuse("tools/frozen_config.json differs from the frozen configuration. Restore it, or --freeze the new one BEFORE looking at any new day.")
    return frozen


def recordings(folder, symbols, allow_missing):
    """({symbol: file}, [missing symbols])"""
    files = {s: p for s in symbols if os.path.exists(p := os.path.join(folder, s + "_ITCH50.bin"))}
    missing = [s for s in symbols if s not in files]
    if not files or (missing and not allow_missing):
        refuse(f"no data for {', '.join(missing)}")
    return files, missing


def require_unused(log, day, ids):
    """The day has no result yet, and its data was not used under another name."""
    for e in log:
        if e["kind"] in ("used", "result") and e["day"] == day:
            refuse(f"{day} has already been used; its result is no longer out of sample")
        if e["kind"] == "started":
            same = [s for s, h in ids.items() if e["files"].get(s) == h]
            if same and e["day"] != day:
                refuse(f"this is the data of {e['day']} under another name ({', '.join(same[:3])})")
            if e["day"] == day and e["files"] != ids:
                refuse(f"{day} was started before with different data")


def trade(files, cfg, backtest, jobs):
    with tempfile.TemporaryDirectory() as tmp, ThreadPoolExecutor(jobs) as pool:
        return dict(pool.map(lambda s: (s, run_symbol(backtest, files[s], s, tmp, cfg["flags"])), files))


def result(day, runs, cfg):
    """What goes into the log: money after each name's own rebate, and the parts at the flat rebate."""
    take = float(cfg["flags"]["--take-fee"])
    per = {s: round(r.net(cfg["tape_rebate_usd"][cfg["symbols"][s]], take, SEC_PER_MILLION, TAF_PER_SHARE) / 1e4, 4) for s, r in runs.items()}
    att = [attribute(r) for r in runs.values()]
    return {"day": day, "net_usd": round(sum(per.values()), 2), "predicted_usd": cfg["predicted_net_usd_per_day"],
            "net_flat_rebate_usd": round(sum(x["net"] for x in att) / 1e4, 2),
            "parts_flat_rebate_usd": {k: round(sum(x[k] for x in att) / 1e4, 2) for k in PARTS}, "per_symbol_usd": per,
            "kill_switch": [s for s, r in runs.items() if r.summary["kill_switch"]]}


def show_result(r, log):
    print(f"{r['day']}: net ${r['net_usd']:,.2f} on {len(r['per_symbol_usd'])} names (predicted ${r['predicted_usd']:,} a day, in sample)")
    print("  at the flat rebate: " + ", ".join(f"{k} {v:,.2f}" for k, v in r["parts_flat_rebate_usd"].items()))
    res = [e["net_usd"] for e in log if e["kind"] == "result"]
    print(f"  fresh days so far: {len(res)}, total ${sum(res):,.2f}. {len(res)} observation(s): see docs/STATISTICS.md before concluding anything.")


def run_day(folder, a, log, cfg):
    day = trading_day(folder)
    frozen = last_freeze(log, cfg)
    files, missing = recordings(folder, cfg["symbols"], a.allow_missing)
    ids = file_ids(files)
    require_unused(log, day, ids)
    fp, _ = fingerprint(a.backtest, cfg["flags"])
    if fp != frozen["engine"]:
        refuse("this engine does not trade like the frozen one (the built-in session gave different fills)")
    append(a.log, log, "started", day=day, config=digest(cfg), engine=fp, files=ids, missing=missing)
    r = result(day, trade(files, cfg, a.backtest, a.jobs), cfg)
    append(a.log, log, "result", **r)
    show_result(r, log)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("day", nargs="?")
    ap.add_argument("--backtest", default="build/backtest")
    ap.add_argument("--config", default=os.path.join(HERE, "frozen_config.json"))
    ap.add_argument("--log", default=os.path.join(HERE, "..", "docs", "fresh_days.jsonl"))
    ap.add_argument("--jobs", type=int, default=2)
    ap.add_argument("--allow-missing", type=int, default=0)
    ap.add_argument("--status", action="store_true")
    ap.add_argument("--freeze", metavar="REASON")
    a = ap.parse_args()
    log = read_log(a.log)
    with open(a.config, encoding="utf-8") as f:
        cfg = json.load(f)
    if a.status:
        show_status(log)
    elif a.freeze:
        freeze(a.log, log, cfg, a.backtest, a.freeze)
    elif a.day:
        run_day(a.day, a, log, cfg)
    else:
        ap.error("give a day folder, --status or --freeze")


if __name__ == "__main__":
    main()
