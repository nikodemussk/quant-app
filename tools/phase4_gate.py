#!/usr/bin/env python3
"""Phase 4 gate: the whole stack, end to end, on recorded data.

    python3 tools/phase4_gate.py [--engine build/mm_engine] [--jar warm/out/quant-warm.jar]
                                 [--day data/itch/subsets/20190130] [--keep 1]

Without that recorded day it generates four synthetic ones with synth_gen (next to the engine), so the gate always runs.

Starts mm_engine (replaying four symbols) and the warm path, then drives the console's REST API as two operators
signed in with their own accounts (alice, a trader, and bob, an approver) and checks:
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
import http.cookiejar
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

tmp = tempfile.mkdtemp(prefix="phase4-")
SYMS = ["INTC", "CSCO", "AMD", "QQQ"]
if not os.path.exists(os.path.join(args.day, "INTC_ITCH50.bin")):
    synth = os.path.join(os.path.dirname(args.engine) or ".", "synth_gen")
    if not os.path.exists(synth):
        print(f"phase4_gate: skipped, no data in {args.day} and no {synth}")
        sys.exit(0)
    print(f"phase4_gate: no data in {args.day}, using synthetic days")
    args.day = os.path.join(tmp, "day")
    os.makedirs(args.day)
    for i, s in enumerate(SYMS):
        d = os.path.join(tmp, "synth")
        os.makedirs(d, exist_ok=True)
        subprocess.run([synth, d, str(42 + i), "15"], check=True, stdout=subprocess.DEVNULL)
        shutil.move(os.path.join(d, "SYNTH_ITCH50.bin"), os.path.join(args.day, s + "_ITCH50.bin"))

PASSWORDS = {"alice": "gate-only-secret-one", "bob": "gate-only-secret-two", "vic": "gate-only-secret-three"}
USERS = os.path.join(tmp, "users.json")
for name, role in (("alice", "trader"), ("bob", "approver"), ("vic", "viewer")):
    subprocess.run(["java", "-cp", args.jar, "com.quantapp.warm.auth.UserAdmin", "add", name, "--role", role, "--users", USERS, "--password-stdin"],
                   input=PASSWORDS[name] + "\n", text=True, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
sessions = {}  # (port, user) -> opener with that user's cookie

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


def opener(user, port):
    """The user's signed-in session on that port, signing in the first time."""
    if user is None:
        return urllib.request.build_opener()
    if (port, user) not in sessions:
        o = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))
        req = urllib.request.Request(f"http://127.0.0.1:{port}/api/login", data=json.dumps({"user": user, "password": PASSWORDS[user]}).encode(),
                                     headers={"Content-Type": "application/json"})
        o.open(req, timeout=10).read()
        sessions[(port, user)] = o
    return sessions[(port, user)]


def api(path, body=None, port=None, user="alice"):
    url = f"http://127.0.0.1:{port or args.port}{path}"
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(url, data=data, headers={"Content-Type": "application/json"}, method="POST" if body is not None else "GET")
    try:
        with opener(user, port or args.port).open(req, timeout=10) as r:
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
    eng = subprocess.Popen([args.engine, "--root", args.day, "--symbols", ",".join(SYMS), "--run-dir", run, "--speed", str(speed),
                            "--start-at", start_at], stdout=open(os.path.join(run, "engine.log"), "w"), stderr=subprocess.STDOUT)
    time.sleep(0.5)
    warm = subprocess.Popen(["java", "-jar", args.jar, "--run-dir", run, "--port", str(port), "--console", args.console,
                             "--users", USERS, "--sessions-dir", os.path.join(run, "sessions"),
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


print(f"phase4_gate: run directory {tmp}")
run, eng, warm = start(tmp, "main", 120, "09:40", args.port, [])
try:
    st = wait(lambda s: all(x.get("working", 0) > 0 for x in s["symbols"]), 60)
    check(st is not None, "engine and warm path up; all four symbols quoting")
    by = lambda s: {x["symbol"]: x for x in s["symbols"]}

    # 1. kill switch: every resting order cancelled, nothing sent afterwards
    r = api("/api/kill", {"reason": "gate test"}, user="alice")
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
    seen = st["engine"]["killId"]
    check(not api("/api/rearm", {"reason": "auto", "killId": seen}, user=None).get("ok"), "nobody re-arms without signing in")
    check(not api("/api/rearm", {"reason": "auto", "killId": seen}, user="vic").get("ok"), "a viewer cannot re-arm")
    check(not api("/api/rearm", {"reason": "", "killId": seen}, user="bob").get("ok"), "re-arming without a reason is refused")
    check(not api("/api/rearm", {"reason": "book checked"}, user="bob").get("ok"), "re-arming without saying which kill is refused")
    api("/api/kill", {"reason": "a second look"}, user="alice")  # after bob looked
    api("/api/rearm", {"reason": "book checked", "killId": seen}, user="bob")
    st = wait(lambda s: any(c["action"] == "rearm" and c["status"] == "REJECTED" for c in s["commands"]) and s["engine"]["killId"] > seen, 5)
    check(st is not None and st["engine"]["killed"], "a re-arm for the first kill does not clear the second")
    seen = (st or api("/api/state"))["engine"]["killId"]
    check(api("/api/rearm", {"reason": "book checked, positions flat enough", "killId": seen}, user="bob").get("ok"), "bob re-arms with a reason")
    st = wait(lambda s: not s["engine"]["killed"] and sum(x.get("working", 0) for x in s["symbols"]) > 0, 10)
    check(st is not None, "quoting resumes after the re-arm")

    # 3. four eyes on a limit increase
    r = api("/api/params", {"symbol": "INTC", "changes": {"maxPosition": 3000}, "reason": "more room"}, user="alice")
    prop = r.get("result", [{}])[0]
    check(r.get("ok") and prop.get("status") == "PENDING_APPROVAL", "alice's increase of INTC maxPosition to 3000 waits for approval")
    pid = prop.get("id")
    r = api(f"/api/proposals/{pid}/approve", {"operator": "bob"}, user="alice")
    check(not r.get("ok"), "alice cannot approve her own proposal, not even by claiming to be bob")
    r = api("/api/params", {"symbol": "INTC", "changes": {"maxPosition": 4000}, "reason": "bob's own"}, user="bob")
    own = api(f"/api/proposals/{r['result'][0]['id']}/approve", {"operator": "alice"}, user="bob")
    check(not own.get("ok") and "four eyes" in own.get("error", ""), "nor can an approver approve their own")
    r = api(f"/api/proposals/{pid}/approve", {}, user="bob")
    check(r.get("ok"), "bob approves it")
    st = wait(lambda s: by(s)["INTC"]["params"]["maxPosition"] == 3000, 5)
    check(st is not None, "the engine reports INTC maxPosition 3000")
    check(by(st or api("/api/state"))["CSCO"]["params"]["maxPosition"] == 2000, "other symbols unchanged")

    # Flatten: our quotes come back first, then the position goes, whatever it is by then
    held = wait(lambda s: any(x["position"] != 0 for x in s["symbols"]), 60)
    sym = next((x["symbol"] for x in (held or api("/api/state"))["symbols"] if x["position"] != 0), "INTC")
    check(api("/api/flatten", {"symbol": sym}, user="alice").get("ok"), f"alice flattens {sym}")
    st = wait(lambda s: by(s)[sym]["position"] == 0 and by(s)[sym]["working"] == 0, 5)
    time.sleep(1)
    check(st is not None and by(api("/api/state"))[sym]["position"] == 0, "it ends flat, and stays flat")
    api("/api/enable", {"symbol": sym, "on": True}, user="alice")

    # 4. the engine's own validation
    r = api("/api/params", {"symbol": "AMD", "changes": {"quoteQty": 250}, "reason": "odd lot test"}, user="alice")
    pid = r.get("result", [{}])[0].get("id")
    api(f"/api/proposals/{pid}/approve", {}, user="bob")
    st = wait(lambda s: any(c["action"] == "approve" and c["status"] == "REJECTED" for c in s["commands"]), 5)
    check(st is not None and by(st)["AMD"]["params"]["quoteQty"] == 200, "an approved odd-lot quote size is still rejected by the engine")

    # 5. a strategy change applies at once
    r = api("/api/params", {"symbol": "QQQ", "changes": {"gamma": 0.08, "skewTicksAtMax": 2}, "reason": "tune"}, user="alice")
    check(r.get("ok") and r["result"][0].get("status") == "SENT", "gamma/skew change is sent without approval")
    st = wait(lambda s: abs(by(s)["QQQ"]["params"]["gamma"] - 0.08) < 1e-12, 5)
    check(st is not None, "the engine reports QQQ gamma 0.08")

    # operator switch per symbol
    api("/api/enable", {"symbol": "CSCO", "on": False}, user="alice")
    st = wait(lambda s: not by(s)["CSCO"]["operatorOn"] and by(s)["CSCO"]["working"] == 0, 5)
    check(st is not None, "turning CSCO off pulls its quotes")
    api("/api/enable", {"symbol": "CSCO", "on": True}, user="alice")
    st = wait(lambda s: by(s)["CSCO"]["working"] > 0, 15)
    check(st is not None, "turning it back on resumes quoting")

    # event overlay set by hand: pause, caution, clear
    r = api("/api/overlay", {"symbol": "QQQ", "level": 2, "reason": "gate test"}, user="alice")
    st = wait(lambda s: by(s)["QQQ"]["overlay"] == 2 and by(s)["QQQ"]["working"] == 0 and not by(s)["QQQ"]["quoting"], 5)
    check(r.get("ok") and st is not None, "an event pause on QQQ pulls its quotes; the operator switch is untouched")
    check(st is not None and by(st)["QQQ"]["operatorOn"] and by(st)["INTC"]["overlay"] == 0, "other symbols carry on")
    api("/api/overlay", {"symbol": "QQQ", "level": 1, "reason": "gate test"}, user="alice")
    st = wait(lambda s: by(s)["QQQ"]["overlay"] == 1 and by(s)["QQQ"]["working"] > 0 and max(by(s)["QQQ"]["ourBidQty"], by(s)["QQQ"]["ourAskQty"]) == 100
              and (by(s)["QQQ"]["ourBidQty"] == 0 or by(s)["QQQ"]["ourBid"] < by(s)["QQQ"]["bid"] - 1e-9)
              and (by(s)["QQQ"]["ourAskQty"] == 0 or by(s)["QQQ"]["ourAsk"] > by(s)["QQQ"]["ask"] + 1e-9), 15)
    check(st is not None, "caution quotes half size (100) and behind the touch")
    api("/api/overlay", {"symbol": "QQQ", "level": 0, "reason": "gate test"}, user="alice")
    st = wait(lambda s: by(s)["QQQ"]["overlay"] == 0 and max(by(s)["QQQ"]["ourBidQty"], by(s)["QQQ"]["ourAskQty"]) == 200, 15)
    check(st is not None, "clearing it restores full size")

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
    rep = api("/api/report")
    check(abs(rep["total"]["netPnlUsd"] - sum(x["netPnlUsd"] for x in rep["symbols"])) < 1e-6 and rep["total"]["fills"] > 0,
          f"daily report: net ${rep['total']['netPnlUsd']:.2f} on {rep['total']['fills']} fills")
    sid = api("/api/sessions")["sessions"][0]["id"]
    tl = api(f"/api/sessions/{sid}/timeline?symbol=INTC&limit=5000")
    check(len(tl["snapshots"]) > 50 and any(d["reason"] == "kill switch" and d["action"] == "pulled" for d in tl["decisions"])
          and any(e["type"] == "audit" and e["action"] == "kill" for e in tl["log"]),
          f"the recorded session replays: {len(tl['snapshots'])} INTC snapshots, {len(tl['decisions'])} decisions, the kill among them")
    page = urllib.request.urlopen(f"http://127.0.0.1:{args.port}/", timeout=5).read().decode()
    check("<div id=\"root\">" in page, "console served at /")
finally:
    stop(warm, eng)
rec = os.path.join(run, "sessions")
reports = [os.path.join(rec, d, "report.md") for d in os.listdir(rec)] if os.path.isdir(rec) else []
check(bool(reports) and os.path.exists(reports[0]), "stopping the warm path leaves the daily report on disk")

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
run3, eng3, warm3 = start(tmp, "fomc", 90, "13:45", args.port + 2, ["--ingest", "replay-only"])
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
