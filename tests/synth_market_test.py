#!/usr/bin/env python3
"""Tests the synthetic market generator and the demo script. Run from anywhere:

    python3 tests/synth_market_test.py [--build build] [--port 18110] [--skip-demo]

Needs the synth_market, market_stats and synth_gen targets in --build. Takes about 15 s.
"""
import argparse
import hashlib
import os
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

ap = argparse.ArgumentParser()
ap.add_argument("--build", default="build")
ap.add_argument("--port", type=int, default=18110)
ap.add_argument("--skip-demo", action="store_true")
args = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
SYMS = "ZSIDX,ZSBNK,ZSTEL,ZSCAR,ZSOIL,ZSCHP,ZSBIO,ZSNET"
failed = 0


def check(ok, what):
    global failed
    failed += not ok
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")


def run(*cmd):
    return subprocess.run(cmd, capture_output=True, text=True)


def digest(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


with tempfile.TemporaryDirectory() as tmp:
    gen, a, b, c, one = args.build + "/synth_market", tmp + "/a", tmp + "/b", tmp + "/c", tmp + "/one"
    for root, extra in ((a, []), (b, []), (c, ["--seed", "43"]), (one, ["--symbols", "ZSBIO"])):
        r = run(gen, "--root", root, *extra)
        check(r.returncode == 0, f"generator runs {' '.join(extra)}")
    files = [s + "_ITCH50.bin" for s in SYMS.split(",")]
    check(all(digest(f"{a}/{f}") == digest(f"{b}/{f}") for f in files), "same seed, same bytes")
    check(all(digest(f"{a}/{f}") != digest(f"{c}/{f}") for f in files), "another seed, another day")
    check(digest(a + "/ZSBIO_ITCH50.bin") == digest(one + "/ZSBIO_ITCH50.bin"), "a symbol does not depend on which others are generated")
    check(run(gen, "--root", a, "--symbols", "INTC").returncode != 0, "a real ticker is refused")
    r = run(args.build + "/market_stats", a, SYMS)
    check(r.returncode == 0, "every message decodes and the book never crosses")
    rows = {}
    for line in r.stdout.splitlines()[2:10]:
        cells = [x.strip() for x in line.strip("| ").split("|")]
        rows[cells[0]] = [float(x) for x in cells[1:]]
    check(all(rows[s][2] > 80 for s in SYMS.split(",")[:6]), "six names trade one tick wide over 80% of the time")
    check(all(rows[s][1] > 2 for s in ("ZSBIO", "ZSNET")), "two names trade wider than two ticks")
    check(all(rows[s][7] > 0.3 for s in SYMS.split(",")[1:]), "every name follows the index (1-minute correlation above 0.3)")
    check(all(rows[s][8] > rows[s][9] for s in SYMS.split(",")[1:]), "the index leads every name, not the reverse")
    r = run(args.build + "/synth_gen", tmp + "/new/dir", "1", "1")
    check(r.returncode == 0 and os.path.exists(tmp + "/new/dir/SYNTH_ITCH50.bin"), "synth_gen creates its output folder")

if not args.skip_demo:
    r = run("tools/demo.sh", "--smoke", "--port", str(args.port), "--jobs", "2")
    check(r.returncode == 0, "demo --smoke passes")
    if r.returncode:
        print(r.stdout[-3000:], r.stderr[-3000:])
    # Ctrl+C: SIGINT to the whole foreground process group, as a terminal sends it.
    with tempfile.TemporaryFile("w+") as out:
        p = subprocess.Popen(["tools/demo.sh", "--port", str(args.port), "--jobs", "2"], stdout=out, stderr=out, start_new_session=True)
        up = False
        for _ in range(240):
            out.seek(0)
            if "Console:" in out.read():
                up = True
                break
            if p.poll() is not None:
                break
            time.sleep(0.25)
        check(up, "demo starts and prints the console URL")
        if up:
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
            check(b'id="root"' in opener.open(f"http://127.0.0.1:{args.port}/", timeout=5).read(), "the console is served")
            busy = run("tools/demo.sh", "--port", str(args.port), "--jobs", "2")
            check(busy.returncode != 0 and "not free" in busy.stderr, "a busy port is refused with a clear message")
            with open("run/demo/pids") as f:
                pids = [int(x) for x in f.read().split()]
            os.killpg(p.pid, signal.SIGINT)
            try:
                code = p.wait(15)
            except subprocess.TimeoutExpired:
                code = None
                os.killpg(p.pid, signal.SIGKILL)
            check(code == 0, f"Ctrl+C exits cleanly (exit code {code})")
            check(not any(os.path.exists(f"/proc/{x}") for x in pids), "engine and warm path are gone")
            with socket.socket() as s:
                s.settimeout(1)
                check(s.connect_ex(("127.0.0.1", args.port)) != 0, "the port is free again")

print(f"synth_market_test: {'all checks passed' if not failed else str(failed) + ' failed'}")
sys.exit(1 if failed else 0)
