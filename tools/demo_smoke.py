#!/usr/bin/env python3
"""Checks a running demo through the console's REST API (read-only requests after signing in).

    python3 tools/demo_smoke.py --port 8080 --symbols ZSIDX,ZSBNK   [--timeout 60]
    python3 tools/demo_smoke.py --port 8080 --health                exit 0 once the engine is connected

Signs in as QA_DEMO_USER with the password in QA_DEMO_PASSWORD (tools/demo.sh makes both up on each start).
Passes when the console page loads and every symbol has quoted and been filled, the warm path's positions match the
engine's with no reconciliation break, no kill switch is tripped, and the audit log verifies.
"""
import argparse
import http.cookiejar
import json
import os
import sys
import time
import urllib.request

ap = argparse.ArgumentParser()
ap.add_argument("--port", type=int, default=8080)
ap.add_argument("--symbols", default="")
ap.add_argument("--timeout", type=float, default=60)
ap.add_argument("--health", action="store_true")
args = ap.parse_args()
# Local requests must not go through an HTTP proxy the environment may define.
opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))


def get(path):
    with opener.open(f"http://127.0.0.1:{args.port}{path}", timeout=5) as r:
        return r.read().decode()


def sign_in():
    body = json.dumps({"user": os.environ["QA_DEMO_USER"], "password": os.environ["QA_DEMO_PASSWORD"]}).encode()
    req = urllib.request.Request(f"http://127.0.0.1:{args.port}/api/login", data=body, headers={"Content-Type": "application/json"})
    opener.open(req, timeout=10).read()


def state():
    return json.loads(get("/api/state"))


if args.health:
    try:
        sign_in()
        s = state()
        sys.exit(0 if s.get("engine", {}).get("connected") and s.get("symbols") else 1)
    except (OSError, ValueError):
        sys.exit(1)

sign_in()
want = set(args.symbols.split(","))
quoted, filled = set(), set()
agreed = False
start = time.time()
s = {}
while time.time() - start < args.timeout:
    s = state()
    for r in s["symbols"]:
        if r.get("quoting") and r.get("ourBid") and r.get("ourAsk"):
            quoted.add(r["symbol"])
        if r.get("fills", 0) > 0 and r.get("makerShares", 0) > 0:
            filled.add(r["symbol"])
    # "pending" is normal while fills are in flight; one moment where every symbol agrees is what we need.
    agreed = agreed or (filled >= want and all(r.get("reconciled") == "agree" for r in s["symbols"]))
    if quoted >= want and filled >= want and agreed:
        break
    time.sleep(0.2)

checks = [
    ("console page loads", "<div id=\"root\"" in get("/")),
    (f"{len(quoted & want)} of {len(want)} symbols quoted both sides", quoted >= want),
    (f"{len(filled & want)} of {len(want)} symbols were filled passively", filled >= want),
    ("the warm path's positions and PnL agree with the engine's", agreed),
    (f"no reconciliation breaks in {s['reconciliation']['checks']} checks", s["reconciliation"]["checks"] > 0 and s["reconciliation"]["breaks"] == 0),
    ("kill switch not tripped", not s["engine"]["killed"]),
    ("audit log verifies", json.loads(get("/api/audit"))["intact"]),
]
for ok, what in ((c[1], c[0]) for c in checks):
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
fills = sum(r.get("fills", 0) for r in s["symbols"])
print(f"demo smoke: exchange time {s['engine'].get('clock')}, {fills} fills, {time.time() - start:.1f} s")
sys.exit(0 if all(c[1] for c in checks) else 1)
