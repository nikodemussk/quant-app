#!/usr/bin/env python3
"""Fault injection on real processes: kill the engine, kill the warm path, and check what is left.

    python3 tests/fault_injection.py crash --day DIR --symbols A,B,C [--trials 30]
    python3 tests/fault_injection.py warm  --day DIR --symbols A,B,C [--trials 20] [--timeout-ms 500]

crash  needs only mm_engine. An uninterrupted run is the reference (the replay is deterministic). Each trial
       SIGKILLs the engine at a random moment and compares three independent accounts: this file's own reading
       of the journal, the reference run, and the fills already published on the telemetry ring. Then it
       restarts the engine (in every third trial after also tearing bytes off the journal's end) and compares
       recovery.json; then crashes and recovers it a second time.
warm   needs Java. Each trial SIGKILLs the warm path while the engine quotes and times how long until no
       order works (engine's own snapshots, read from the ring). Then a new warm path attaches to the same
       engine, must agree with its books, and a person re-arms. Also: a hung warm path, a killed engine under
       a living warm path, a missing warm path, a second engine, a damaged journal.
--day holds <SYM>_ITCH50.bin files (synth_gen output works). Exits 0 when everything holds.
"""
import argparse, http.cookiejar, json, mmap, os, random, secrets, shutil, signal, statistics, struct, subprocess, sys, tempfile, time, urllib.error, urllib.request, zlib

ap = argparse.ArgumentParser()
ap.add_argument("mode", choices=["crash", "warm"])
ap.add_argument("--day", required=True)
ap.add_argument("--symbols", required=True)
ap.add_argument("--engine", default="build/mm_engine")
ap.add_argument("--jar", default="warm/out/quant-warm.jar")
ap.add_argument("--trials", type=int, default=20)
ap.add_argument("--timeout-ms", type=int, default=500)
ap.add_argument("--speed", default="60")
ap.add_argument("--port", type=int, default=18120)
ap.add_argument("--seed", type=int, default=1)
args = ap.parse_args()
random.seed(args.seed)
SYMS = args.symbols.split(",")
bad = 0
count = 0


def check(ok, what, quiet=False):
    global bad, count
    count += 1
    bad += not ok
    if not ok or not quiet:
        print(("  ok    " if ok else "  FAIL  ") + what, flush=True)
    return ok


def engine(run, *extra, speed="0", day=None, symbols=None):
    os.makedirs(run, exist_ok=True)
    return subprocess.Popen([args.engine, "--root", day or args.day, "--symbols", symbols or args.symbols, "--run-dir", run, "--speed", speed,
                             "--start-at", "09:31", *extra], stdout=open(run + "/engine.log", "a"), stderr=subprocess.STDOUT)


def kill9(p):
    p.send_signal(signal.SIGKILL)
    p.wait()


def until(f, timeout, step=0.01):
    end = time.time() + timeout
    while time.time() < end:
        v = f()
        if v:
            return v
        time.sleep(step)
    return None


def size(path):
    return os.path.getsize(path) if os.path.exists(path) else 0


def read_journal(raw, n=None):
    """Fills per symbol, last exchange time, bytes of whole records. Written from the format, not from the C++."""
    fills, last_ts, off = {i: [] for i in range(n or len(SYMS))}, 0, 64
    first = {}  # every engine starts its order ids at the clock, so they are compared from the first one on
    while off + 24 <= len(raw):
        ln, crc, _seq, typ, sym, _ = struct.unpack_from("<IIQHHI", raw, off)
        if ln < 24 or off + ln > len(raw) or zlib.crc32(raw[off + 8:off + ln]) != crc:
            break
        if typ == 2:
            ts, px, qty, fee, _after, oid, kind, side, detail = struct.unpack_from("<qqqqqQBBB", raw, off + 24)
            last_ts = max(last_ts, ts)
            if oid:
                first.setdefault(sym, oid)
            if kind == 4:
                fills[sym].append((ts, oid - first[sym], side, detail, px, qty, fee))
        elif typ in (3, 4, 5, 6):
            last_ts = max(last_ts, struct.unpack_from("<q", raw, off + 24)[0])
        off += ln
    return fills, last_ts, off


def books(fs):
    pos = sum(q * (1 - 2 * s) for _, _, s, _, _, q, _ in fs)
    return pos, -sum(p * q * (1 - 2 * s) for _, _, s, _, p, q, _ in fs), sum(f * q for *_, q, f in fs), len(fs)


def ring_records(run, start=0, name="telemetry.ring"):
    """Passive look at a ring: does not consume. Returns ([(type, payload)], tail)."""
    with open(f"{run}/{name}", "rb") as f:
        m = mmap.mmap(f.fileno(), 0, prot=mmap.PROT_READ)
        cap, = struct.unpack_from("<Q", m, 8)
        tail, = struct.unpack_from("<Q", m, 256)
        out, pos = [], max(start, 0 if tail <= cap else tail)
        while pos < tail:
            ln, typ = struct.unpack_from("<II", m, 512 + pos % cap)
            if typ:
                o = 512 + pos % cap + 8
                out.append((typ, m[o:o + ln - 8]))
            pos += ln
        m.close()
    return out, tail


def crash():
    tmp = tempfile.mkdtemp(prefix="qa-crash-")
    # Fast but paced: a whole day in about 2 s, so a random kill lands anywhere in it.
    fast = "12000"
    ref = engine(tmp + "/ref", "--no-warm", "1", "--exit-when-done", "1")
    check(ref.wait(300) == 0, "reference run finished")
    want, _, _ = read_journal(open(tmp + "/ref/engine.journal", "rb").read())
    print(f"  reference: {sum(map(len, want.values()))} fills", flush=True)
    torn = unproven = nonflat = 0
    points = []
    for t in range(args.trials):
        run = f"{tmp}/t{t}"
        e = engine(run, "--no-warm", "1", "--exit-when-done", "1", speed=fast)
        until(lambda: size(run + "/engine.journal") > 64, 10, 0.001)
        time.sleep(random.uniform(0.05, 1.9))
        if e.poll() is not None:
            print(f"  trial {t}: finished before the kill, not counted")
            continue
        kill9(e)
        j = run + "/engine.journal"
        raw = open(j, "rb").read()
        fills, last_ts, whole = read_journal(raw)
        points.append(last_ts / 3.6e12)
        ok = check(whole == len(raw), f"trial {t}: SIGKILL left whole records only", True)
        for i in fills:
            ok &= check(fills[i] == want[i][:len(fills[i])], f"trial {t}: {SYMS[i]} journal is a prefix of the reference", True)
            # A report can be stamped later than the last message seen, so compare against what was already past.
            due = [f for f in want[i] if f[0] < last_ts - 100_000_000]
            ok &= check(len(fills[i]) >= len(due), f"trial {t}: {SYMS[i]} no fill missing ({len(fills[i])} of {len(due)})", True)
        sent = {i: 0 for i in fills}
        for typ, p in ring_records(run)[0]:
            if typ == 3:
                sent[struct.unpack_from("<H", p, 8)[0]] += 1
        ok &= check(all(sent[i] <= len(fills[i]) for i in fills), f"trial {t}: nothing published that is not journalled", True)
        if t % 3 == 2:  # what a power cut could do: lose part of the last write
            torn += 1
            os.truncate(j, len(raw) - random.randint(1, min(300, len(raw) - 64)))
            fills, last_ts, _ = read_journal(open(j, "rb").read())
        for again in range(2):
            if os.path.exists(run + "/recovery.json"):
                os.remove(run + "/recovery.json")
            e = engine(run, "--no-warm", "1", speed="1")  # or the tape would run on into the 15:59:30 flatten
            got = until(lambda: os.path.exists(run + "/recovery.json") and open(run + "/recovery.json").read().endswith("}}\n"), 60)
            time.sleep(0.3)
            kill9(e)
            if not check(bool(got), f"trial {t}: recovery {again + 1} completed", True):
                continue
            r = json.load(open(run + "/recovery.json"))["symbols"]
            for i, s in enumerate(SYMS):
                x = r[s]
                ok &= check((x["position"], x["cash_e4"], x["fees_e4"], x["fills"]) == books(fills[i]),
                            f"trial {t}: {s} recovery {again + 1}: position, cash, fees and fill count exact", True)
                if again:
                    ok &= check(x["unproven_orders"] == [], f"trial {t}: open orders resolved once", True)
                else:
                    unproven += len(x["unproven_orders"])
                    nonflat += x["position"] != 0
            recs = [p for typ, p in ring_records(run)[0] if typ == 2]
            ok &= check(all(struct.unpack_from("<I", p, 20)[0] & 8 for p in recs[-len(SYMS):]), f"trial {t}: killed after recovery", True)
            after, _, _ = read_journal(open(j, "rb").read())
            ok &= check(after == fills, f"trial {t}: no trading while killed", True)
        if ok:
            shutil.rmtree(run)
    check(bad == 0 and len(points) >= args.trials * 0.8, f"{len(points)} crashes at {min(points):.2f}h..{max(points):.2f}h exchange time, {torn} with a torn tail, "
          f"each recovered twice; {nonflat} symbol recoveries with a position, {unproven} unproven orders cancelled")
    if not bad:
        shutil.rmtree(tmp)


# ---- warm path ------------------------------------------------------------------------------------
def warm_path(run):
    return subprocess.Popen(["java", "-jar", args.jar, "--run-dir", run, "--port", str(args.port), "--ingest", "off", "--users", run + "/users.json",
                             "--sessions-dir", run + "/sessions", "--tickstore-dir", run + "/ticks",
                             "--max-drawdown-usd", "1000000"], stdout=open(run + "/warm.log", "a"), stderr=subprocess.STDOUT)


PASSWORD = secrets.token_urlsafe(18)  # for this run only
JAR = http.cookiejar.CookieJar()
OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}), urllib.request.HTTPCookieProcessor(JAR))


def add_user(users):
    subprocess.run(["java", "-cp", args.jar, "com.quantapp.warm.auth.UserAdmin", "add", "tester", "--role", "trader", "--users", users,
                    "--password-stdin"], input=PASSWORD + "\n", text=True, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def request(path, body):
    req = urllib.request.Request(f"http://127.0.0.1:{args.port}{path}", data=None if body is None else json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json"})
    try:
        with OPENER.open(req, timeout=5) as r:
            return r.status, json.loads(r.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())
    except OSError:
        return 0, {}


def api(path, body=None):
    code, r = request(path, body)
    if code == 401 and request("/api/login", {"user": "tester", "password": PASSWORD})[0] == 200:
        code, r = request(path, body)  # sessions live in memory, so a restarted warm path wants a new sign-in
    return r if code else {}


def state(pred, timeout=20):
    def f():
        s = api("/api/state")
        return s if len(s.get("symbols", [])) == len(SYMS) and all("position" in x for x in s["symbols"]) and pred(s) else None
    return until(f, timeout, 0.05)


def rearm():
    def go():  # look at the kill, re-arm that one, and see it happen: a kill in between refuses it
        kill = api("/api/state").get("engine", {}).get("killId", 0)
        return (api("/api/rearm", {"reason": "fault injection", "killId": kill}).get("ok")
                and until(lambda: not api("/api/state").get("engine", {}).get("killed", True), 1, 0.05))
    return until(go, 10, 0.1)


working = lambda s: sum(x.get("working", 0) for x in s["symbols"])
agrees = lambda s: all(x["reconciled"] == "agree" for x in s["symbols"])


def snapshots(run, start):
    recs, tail = ring_records(run, start)
    return [(struct.unpack_from("<q", p, 8)[0], *struct.unpack_from("<HHI", p, 16)) for typ, p in recs if typ == 2], tail


def time_to_zero(run, mark, t0, wait):
    """ns from t0 (wall) to the first moment every symbol reports nothing working, and whether it stayed so."""
    seen, last, zero = [], {}, None
    until(lambda: False, wait)
    for wall, sym, n, _flags in snapshots(run, mark)[0]:
        if wall < t0:
            continue
        last[sym] = n
        if len(last) == len(SYMS):
            if zero is None and not any(last.values()):
                zero = wall
            elif zero is not None and any(last.values()):
                return None
    return None if zero is None else (zero - t0) / 1e6


def warm():
    tmp = tempfile.mkdtemp(prefix="qa-warm-")
    run = tmp + "/main"
    os.makedirs(run)
    add_user(run + "/users.json")
    # nothing trades before a warm path was ever there
    e = engine(run, "--warm-timeout-ms", str(args.timeout_ms), speed=args.speed)
    time.sleep(1.5)
    check(e.poll() is None and not any(n for _, _, n, _ in snapshots(run, 0)[0]) and books(read_journal(open(run + "/engine.journal", "rb").read())[0][0])[3] == 0,
          "without a warm path the engine waits and sends nothing")
    second = subprocess.run([args.engine, "--root", args.day, "--symbols", args.symbols, "--run-dir", run], capture_output=True, timeout=30)
    check(second.returncode == 4, "a second engine in the same run directory is refused")
    w = warm_path(run)
    times = []
    held = {}
    try:
        check(state(lambda s: working(s) > 0), "warm path attached, engine quoting")
        for t in range(args.trials):
            time.sleep(random.uniform(0.2, 0.8))
            if not state(lambda s: working(s) > 0):
                check(False, f"trial {t}: not quoting")
                break
            hang = t % 5 == 4
            mark = snapshots(run, 0)[1] if t == 0 else ring_records(run, 1 << 62)[1]
            t0 = time.time_ns()
            w.send_signal(signal.SIGSTOP if hang else signal.SIGKILL)
            ms = time_to_zero(run, mark, t0, args.timeout_ms / 1000 + 0.6)
            if not check(ms is not None, f"trial {t}: every order gone and none came back", True):
                break
            times.append(ms)
            if hang:
                w.send_signal(signal.SIGCONT)
            else:
                w.wait()
                w = warm_path(run)
            s = state(lambda s: s["engine"]["killed"] and working(s) == 0 and agrees(s))
            check(bool(s), f"trial {t}: {'resumed' if hang else 'new'} warm path sees a killed engine and agrees with its books", True)
            check(any("lost the warm path" in v["text"] for v in (s or {"events": []})["events"]), f"trial {t}: the reason is shown", True)
            time.sleep(0.3)
            check(bool(state(lambda s: s["engine"]["killed"] and working(s) == 0, 1)), f"trial {t}: it does not resume by itself", True)
            check(bool(rearm()), f"trial {t}: a person re-arms", True)
        times.sort()
        check(len(times) == args.trials and max(times) < args.timeout_ms + 150,
              f"warm path death to zero working orders, timeout {args.timeout_ms} ms, {len(times)} trials: median {statistics.median(times):.1f} ms, "
              f"min {times[0]:.1f}, max {times[-1]:.1f}")

        # the other way round: the engine dies under a living warm path
        good = 0
        for t in range(5):
            check(bool(state(lambda s: working(s) > 0)), f"engine crash {t}: quoting before", True)
            api("/api/params", {"symbol": SYMS[0], "changes": {"maxPosition": 1500 - 100 * t}, "reason": "must survive"})
            time.sleep(random.uniform(0.5, 1.2))
            kill9(e)
            fills, _, _ = read_journal(open(run + "/engine.journal", "rb").read())
            e = engine(run, "--warm-timeout-ms", str(args.timeout_ms), speed=args.speed)
            s = state(lambda s: s["engine"]["connected"] and s["engine"]["killed"] and agrees(s) and
                      [x["position"] for x in s["symbols"]] == [books(fills[i])[0] for i in fills] and [x["fills"] for x in s["symbols"]] == [len(fills[i]) for i in fills])
            ok = check(bool(s), f"engine crash {t}: same warm path, books agree with the pre-crash journal", True)
            ok &= check(bool(s) and s["symbols"][0]["params"]["maxPosition"] == 1500 - 100 * t, f"engine crash {t}: parameter change kept", True)
            ok &= check(bool(rearm()) and bool(state(lambda s: working(s) > 0 and agrees(s))), f"engine crash {t}: quoting again after a re-arm", True)
            good += ok
        check(good == 5, f"{good} of 5 engine crashes under a living warm path: restarted, reconciled, limits kept, re-armed")
        s = api("/api/state")
        check(s["reconciliation"]["breaks"] == 0, f"no reconciliation breaks in {s['reconciliation']['checks']} checks")
    finally:
        for p in (w, e):
            p.kill()
            p.wait()
    # speed 0: the engine never sleeps, the watchdog must still run
    run0 = tmp + "/hot"
    hot = []
    os.makedirs(run0 + "/day")
    for i in range(24):  # enough symbols for the run to outlast the kill
        hot.append(f"H{i}")
        os.symlink(os.path.abspath(f"{args.day}/{SYMS[i % len(SYMS)]}_ITCH50.bin"), f"{run0}/day/H{i}_ITCH50.bin")
    e = engine(run0, "--warm-timeout-ms", "100", "--exit-when-done", "1", day=run0 + "/day", symbols=",".join(hot))
    w = warm_path(run0)
    try:
        until(lambda: size(run0 + "/engine.journal") > 100_000, 30, 0.002)
        w.kill()
        log = until(lambda: "WARM PATH LOST" in open(run0 + "/engine.log").read(), 5)
        check(bool(log), "at speed 0 the watchdog trips too")
        fills = read_journal(open(run0 + "/engine.journal", "rb").read(), len(hot))[0]
        e.wait(60)
        after = read_journal(open(run0 + "/engine.journal", "rb").read(), len(hot))[0]
        extra = sum(len(after[i]) - len(fills[i]) for i in fills)
        maker = sum(1 for i in fills for f in after[i][len(fills[i]):] if f[3] == 0)
        check(extra == 0, f"and no fill after it: a killed engine does not even run the scheduled flatten ({extra} fills, {maker} passive)")
    finally:
        w.kill(); w.wait()
        if e.poll() is None:
            e.kill()
        e.wait()
    # damage in the middle of a journal
    j = run + "/engine.journal"
    raw = bytearray(open(j, "rb").read())
    raw[len(raw) // 2] ^= 1
    open(j, "wb").write(raw)
    r = subprocess.run([args.engine, "--root", args.day, "--symbols", args.symbols, "--run-dir", run, "--no-warm", "1"], capture_output=True, timeout=30)
    check(r.returncode == 3 and b"CORRUPT" in r.stderr, "a damaged journal stops the start")
    if not bad:
        shutil.rmtree(tmp)
    else:
        print("  kept", tmp)


crash() if args.mode == "crash" else warm()
print(f"fault_injection {args.mode}: {count - bad} checks passed, {bad} failed")
sys.exit(1 if bad else 0)
