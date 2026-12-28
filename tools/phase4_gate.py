#!/usr/bin/env python3
"""Phase 4 gate: the whole stack, end to end, on recorded data.

    python3 tools/phase4_gate.py [--engine build/mm_engine] [--jar warm/out/quant-warm.jar]
                                 [--day data/itch/subsets/20190130] [--keep 1]

Starts mm_engine (replaying four symbols) and the warm path, then drives the console's REST API as two operators
(alice and bob) and checks:
  1. the kill switch cancels every resting order, and nothing is sent until someone re-arms it   (the roadmap gate)
  2. re-arming needs a person and a reason; quoting resumes after it
  3. raising a limit needs a second person; the proposer cannot approve it; the engine applies the approved value
  4. the engine refuses a bad value even after approval (defence in depth)
  5. a strategy change applies at once
  6. the aggregate risk layer trips the kill switch by itself when a drawdown limit is crossed (second run)
  7. the audit log's hash chain verifies, the warm path's own position/PnL agree with the engine's, and the tick
     store received rows
Exits 0 when every check passes.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

ap = argparse.ArgumentParser()
ap.add_argument("--engine", default="build/mm_engine")
ap.add_argument("--jar", default="warm/out/quant-warm.jar")
ap.add_argument("--console", default="warm/console-dist")
ap.add_argument("--day", default="data/itch/subsets/20190130")
ap.add_argument("--port", type=int, default=18080)
ap.add_argument("--keep", default="0")
args = ap.parse_args()

if not os.path.exists(os.path.join(args.day, "INTC_ITCH50.bin")):
    print(f"phase4_gate: skipped, no data in {args.day}")
    sys.exit(0)

failures = []
passed = 0


def check(ok, what):
    global passed
    if ok:
        passed += 1
        print(f"  ok    {what}")
    else:
        failures.append(what)
        print(f"  FAIL  {what}")


def api(path, body=None, port=None):
    url = f"http://127.0.0.1:{port or args.port}{path}"
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(url, data=data, headers={"Content-Type": "application/json"}, method="POST" if body is not None else "GET")
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.loads(r.read())
    except urllib.error.HTTPError as e:
        return json.loads(e.read())


def wait(pred, timeout, port=None):
    end = time.time() + timeout
    st = None
    while time.time() < end:
        try:
            st = api("/api/state", port=port)
            if st.get("symbols") and pred(st):
                return st
        except Exception:
            pass
        time.sleep(0.2)
    return None


def start(tmp, name, speed, start_at, port, extra):
    run = os.path.join(tmp, name)
    os.makedirs(run)
    eng = subprocess.Popen([args.engine, "--root", args.day, "--symbols", "INTC,CSCO,AMD,QQQ", "--run-dir", run, "--speed", str(speed),
                            "--start-at", start_at], stdout=open(os.path.join(run, "engine.log"), "w"), stderr=subprocess.STDOUT)
    time.sleep(0.5)
    warm = subprocess.Popen(["java", "-jar", args.jar, "--run-dir", run, "--port", str(port), "--console", args.console,
                             "--tickstore-dir", os.path.join(run, "ticks"), "--events-dir", os.path.join(run, "events"), "--instruments", "warm/config/instruments.csv", "--max-drawdown-usd", "2500"]
                            + (extra if "--ingest" in extra else extra + ["--ingest", "replay-only"]),
                            stdout=open(os.path.join(run, "warm.log"), "w"), stderr=subprocess.STDOUT)
    return run, eng, warm


def stop(*procs):
    for p in procs:
        p.terminate()
    for p in procs:
        try:
            p.wait(5)
        except subprocess.TimeoutExpired:
            p.kill()


tmp = tempfile.mkdtemp(prefix="phase4-")
print(f"phase4_gate: run directory {tmp}")
run, eng, warm = start(tmp, "main", 120, "09:40", args.port, [])
try:
    st = wait(lambda s: all(x.get("working", 0) > 0 for x in s["symbols"]), 60)
    check(st is not None, "engine and warm path up; all four symbols quoting")
    by = lambda s: {x["symbol"]: x for x in s["symbols"]}

    # 1. kill switch: every resting order cancelled, nothing sent afterwards
    r = api("/api/kill", {"operator": "alice", "reason": "gate test"})
    check(r.get("ok"), "alice trips the kill switch")
    st = wait(lambda s: all(x.get("killed") and x.get("working") == 0 for x in s["symbols"]), 5)
    check(st is not None, "within 5 s every symbol is killed with zero working orders")
    sent_before = {k: v["ordersSent"] for k, v in by(st or api("/api/state")).items()}
    time.sleep(3)
    st = api("/api/state")
    check(all(by(st)[k]["ordersSent"] == v for k, v in sent_before.items()), "no order sent in the 3 s after the kill (replay running at 120x)")
    check(all(x["working"] == 0 for x in st["symbols"]), "still nothing resting")
    check(any(e["kind"] == "kill_switch" for e in st["events"]), "the engine journalled the kill")

    # 2. re-arm rules
    check(not api("/api/rearm", {"operator": "risk", "reason": "auto"}).get("ok"), "the system cannot re-arm")
    check(not api("/api/rearm", {"operator": "bob", "reason": ""}).get("ok"), "re-arming without a reason is refused")
    check(api("/api/rearm", {"operator": "bob", "reason": "book checked, positions flat enough"}).get("ok"), "bob re-arms with a reason")
    st = wait(lambda s: not s["engine"]["killed"] and sum(x.get("working", 0) for x in s["symbols"]) > 0, 10)
    check(st is not None, "quoting resumes after the re-arm")

    # 3. four eyes on a limit increase
    r = api("/api/params", {"operator": "alice", "symbol": "INTC", "changes": {"maxPosition": 3000}, "reason": "more room"})
    prop = r.get("result", [{}])[0]
    check(r.get("ok") and prop.get("status") == "PENDING_APPROVAL", "alice's increase of INTC maxPosition to 3000 waits for approval")
    pid = prop.get("id")
    r = api(f"/api/proposals/{pid}/approve", {"operator": "alice"})
    check(not r.get("ok") and "four eyes" in r.get("error", ""), "alice cannot approve her own proposal")
    r = api(f"/api/proposals/{pid}/approve", {"operator": "bob"})
    check(r.get("ok"), "bob approves it")
    st = wait(lambda s: by(s)["INTC"]["params"]["maxPosition"] == 3000, 5)
    check(st is not None, "the engine reports INTC maxPosition 3000")
    check(by(st or api("/api/state"))["CSCO"]["params"]["maxPosition"] == 2000, "other symbols unchanged")

    # 4. the engine's own validation
    r = api("/api/params", {"operator": "alice", "symbol": "AMD", "changes": {"quoteQty": 250}, "reason": "odd lot test"})
    pid = r.get("result", [{}])[0].get("id")
    api(f"/api/proposals/{pid}/approve", {"operator": "bob"})
    st = wait(lambda s: any(c["action"] == "approve" and c["status"] == "REJECTED" for c in s["commands"]), 5)
    check(st is not None and by(st)["AMD"]["params"]["quoteQty"] == 200, "an approved odd-lot quote size is still rejected by the engine")

    # 5. a strategy change applies at once
    r = api("/api/params", {"operator": "alice", "symbol": "QQQ", "changes": {"gamma": 0.08, "skewTicksAtMax": 2}, "reason": "tune"})
    check(r.get("ok") and r["result"][0].get("status") == "SENT", "gamma/skew change is sent without approval")
    st = wait(lambda s: abs(by(s)["QQQ"]["params"]["gamma"] - 0.08) < 1e-12, 5)
    check(st is not None, "the engine reports QQQ gamma 0.08")

    # operator switch per symbol
    api("/api/enable", {"operator": "alice", "symbol": "CSCO", "on": False})
    st = wait(lambda s: not by(s)["CSCO"]["operatorOn"] and by(s)["CSCO"]["working"] == 0, 5)
    check(st is not None, "turning CSCO off pulls its quotes")
    api("/api/enable", {"operator": "alice", "symbol": "CSCO", "on": True})
    st = wait(lambda s: by(s)["CSCO"]["working"] > 0, 15)
    check(st is not None, "turning it back on resumes quoting")

    # event overlay set by hand: pause, caution, clear
    r = api("/api/overlay", {"operator": "alice", "symbol": "QQQ", "level": 2, "reason": "gate test"})
    st = wait(lambda s: by(s)["QQQ"]["overlay"] == 2 and by(s)["QQQ"]["working"] == 0 and not by(s)["QQQ"]["quoting"], 5)
    check(r.get("ok") and st is not None, "an event pause on QQQ pulls its quotes; the operator switch is untouched")
    check(st is not None and by(st)["QQQ"]["operatorOn"] and by(st)["INTC"]["overlay"] == 0, "other symbols carry on")
    api("/api/overlay", {"operator": "alice", "symbol": "QQQ", "level": 1, "reason": "gate test"})
    st = wait(lambda s: by(s)["QQQ"]["overlay"] == 1 and by(s)["QQQ"]["working"] > 0 and max(by(s)["QQQ"]["ourBidQty"], by(s)["QQQ"]["ourAskQty"]) == 100
              and (by(s)["QQQ"]["ourBidQty"] == 0 or by(s)["QQQ"]["ourBid"] < by(s)["QQQ"]["bid"] - 1e-9)
              and (by(s)["QQQ"]["ourAskQty"] == 0 or by(s)["QQQ"]["ourAsk"] > by(s)["QQQ"]["ask"] + 1e-9), 15)
    check(st is not None, "caution quotes half size (100) and behind the touch")
    api("/api/overlay", {"operator": "alice", "symbol": "QQQ", "level": 0, "reason": "gate test"})
    st = wait(lambda s: by(s)["QQQ"]["overlay"] == 0 and max(by(s)["QQQ"]["ourBidQty"], by(s)["QQQ"]["ourAskQty"]) == 200, 15)
    check(st is not None, "clearing it restores full size")
    check(not api("/api/overlay", {"operator": "risk", "symbol": "QQQ", "level": 1}).get("ok"), "the risk layer cannot set overlays")

    # 7. audit, reconciliation, tick store
    time.sleep(1.5)
    a = api("/api/audit")
    actions = [e["action"] for e in a["entries"]]
    check(a["intact"], "audit hash chain verifies")
    check(all(x in actions for x in ("kill", "rearm", "propose", "approve", "params", "ack")), f"audit has every action ({sorted(set(actions))})")
    check(any("REFUSED" in e["outcome"] for e in a["entries"]), "the refused self-approval is in the audit log")
    st = api("/api/state")
    check(st["reconciliation"]["breaks"] == 0 and st["reconciliation"]["checks"] > 100,
          f"warm path's positions and PnL match the engine's ({st['reconciliation']['checks']} checks, {st['reconciliation']['breaks']} breaks)")
    ticks = os.path.join(run, "ticks")
    lines = sum(len(open(os.path.join(ticks, f)).readlines()) for f in os.listdir(ticks)) if os.path.isdir(ticks) else 0
    check(lines > 0, f"tick store received {lines} rows")
    page = urllib.request.urlopen(f"http://127.0.0.1:{args.port}/", timeout=5).read().decode()
    check("<div id=\"root\">" in page, "console served at /")
finally:
    stop(warm, eng)

# 6. aggregate risk trips the kill switch by itself
print("  -- second run: tight drawdown limit")
run2, eng2, warm2 = start(tmp, "risk", 1000, "09:35", args.port + 1, ["--max-drawdown-usd", "1"])
try:
    st = wait(lambda s: s["engine"]["killed"], 90, port=args.port + 1)
    check(st is not None and any(e["kind"] == "risk" for e in st["events"]), "a $1 drawdown limit makes the risk layer trip the kill switch")
    a = api("/api/audit", port=args.port + 1)
    check(any(e["operator"] == "risk" and e["action"] == "kill" for e in a["entries"]), "the audit log names the risk layer as the operator")
    st = wait(lambda s: all(x["working"] == 0 for x in s["symbols"]), 5, port=args.port + 1)
    check(st is not None, "and every resting order is gone")
finally:
    stop(warm2, eng2)

# 8. the information layer acts on a scheduled event, on the replayed day's clock
print("  -- third run: FOMC statement at 14:00 on the replayed day")
run3, eng3, warm3 = start(tmp, "fomc", 120, "13:56", args.port + 2, ["--ingest", "replay-only"])
try:
    p3 = args.port + 2
    st = wait(lambda s: sum(x.get("working", 0) for x in s["symbols"]) >= 4, 60, port=p3)
    check(st is not None and all(x["overlay"] == 0 for x in st["symbols"]), "before the window every symbol quotes normally")
    st = wait(lambda s: all(x.get("overlay") == 2 and x.get("working") == 0 for x in s["symbols"]), 60, port=p3)
    check(st is not None, "from 13:58 every symbol is paused for the FOMC statement")
    check(st is not None and any(w["level"] == 2 and "FOMC" in w["reason"] for w in st["info"]["windows"]), "the console shows the open window and its reason")
    st = wait(lambda s: all(x.get("overlay") == 1 for x in s["symbols"]) and sum(x.get("working", 0) for x in s["symbols"]) > 0, 120, port=p3)
    check(st is not None, "after 14:05 the pause ends; the 14:30 press conference keeps caution on from 14:30")
    a = api("/api/audit", port=p3)
    check(any(e["operator"] == "events" and e["action"] == "overlay" for e in a["entries"]), "the audit log names the information layer as the operator")
finally:
    stop(warm3, eng3)

if args.keep != "1":
    shutil.rmtree(tmp, ignore_errors=True)
print(f"phase4_gate: {passed} checks passed, {len(failures)} failed")
sys.exit(1 if failures else 0)
