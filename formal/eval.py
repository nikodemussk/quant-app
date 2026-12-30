#!/usr/bin/env python3
"""How good are the checks? Plants every bug of bugs.py and counts who notices.

    python3 formal/eval.py models            # in the TLA+ and Lean models: about two minutes
    python3 formal/eval.py cpp GTEST_DIR     # in copies of the C++ code: the existing test suites against formal_link

GTEST_DIR holds googletest-src and the built libraries (build/_deps, build/lib). The repository itself is never changed.
Results are printed as lines `bug <tab> checker <tab> verdict <tab> seconds <tab> detail`."""
from __future__ import annotations

import os
import re
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bugs import BUGS, HARMLESS, Bug, Edit  # noqa: E402
from check import JOBS, LINK, ROOT, explain, fills, link, quotes, race_free, run_lean, sorted_lines, tla_states  # noqa: E402
from models import CLAIMS  # noqa: E402
from tools import LEAN, TLA, lean, tlc  # noqa: E402

SUITES = {"domain": ["domain_tests", "quoting_tests", "portfolio_tests"], "recovery": ["engine_recovery_tests"], "futures": ["futures_tests"],
          "connectivity": ["connectivity/connectivity_tests"], "fix": ["fix_tests"]}


def planted(text: str, e: Edit) -> str:
    if text.count(e[1]) != 1:
        raise SystemExit(f"{e[0]}: the text to replace occurs {text.count(e[1])} times: {e[1]!r}")
    return text.replace(e[1], e[2])


def in_tla(b: Bug) -> tuple[str, float, str]:
    text = {b.tla[0]: planted((TLA / b.tla[0]).read_text(), b.tla)}
    total, last = 0.0, ""
    for c in CLAIMS:
        if c.name in b.claims:
            a = tlc(c.module, c.config(), text)
            total += a.seconds
            if a.verdict in ("violated", "deadlock"):
                return "caught", total, f"{a.what} in {a.steps} steps"
            last = f"{a.verdict} {a.what if a.verdict == 'error' else ''}".strip()
    return "missed", total, last


def in_lean(b: Bug) -> tuple[str, float, str]:
    a = lean(b.lean[0], planted((LEAN / b.lean[0]).read_text(), b.lean))
    return ("caught" if a.verdict == "violated" else "missed"), a.seconds, (f"proof of {a.what} fails" if a.verdict == "violated" else a.verdict)


def in_cpp(b: Bug, gtest: Path) -> list[tuple[str, str, float, str]]:
    """The bug in the real code: an overlay directory comes first on the include path."""
    rows = []
    with tempfile.TemporaryDirectory(prefix="bug_") as tmp:
        d = Path(tmp)
        for file in {e[0] for e in b.cpp}:
            text = (ROOT / file).read_text()
            for e in b.cpp:
                if e[0] == file:
                    text = planted(text, e)
            (d / "src" / file).parent.mkdir(parents=True, exist_ok=True)
            (d / "src" / file).write_text(text)
        flags = ["-std=c++23", "-O1", f"-I{d}/src", f"-I{ROOT}", f"-I{gtest}/_deps/googletest-src/googletest/include",
                 f'-DQA_FIXTURES="{ROOT}/tests/fixtures"', f'-DQA_GOLDEN_DIR="{ROOT}/tests/golden"']

        def build(out: str, sources: list[str], *libs: str) -> str | None:
            r = subprocess.run([os.environ.get("CXX", "g++"), *flags, *(str(ROOT / s) for s in sources), "-o", str(d / out), *libs, "-pthread"], capture_output=True, text=True)
            return None if r.returncode == 0 else r.stderr

        def run(*cmd: str) -> tuple[bool, str]:
            try:
                r = subprocess.run([str(d / cmd[0]), *cmd[1:]], cwd=ROOT, capture_output=True, text=True, timeout=60, stdin=subprocess.DEVNULL)
                return r.returncode == 0, r.stdout
            except subprocess.TimeoutExpired:
                return False, "hangs"

        for suite, files in SUITES.items():
            start = time.monotonic()
            if err := build(suite, [f"tests/{f}.cpp" for f in files], f"-L{gtest}/lib", "-lgtest_main", "-lgtest"):
                rows.append((f"tests:{suite}", "caught", time.monotonic() - start, "does not compile: " + next((x for x in err.splitlines() if "error" in x), "")[-90:]))
                continue
            ok, out = run(suite, "--gtest_brief=1")
            failed = re.findall(r"^\[  FAILED  \] (\w+\.\w+) \(", out, re.M)
            rows.append((f"tests:{suite}", "missed" if ok else "caught", time.monotonic() - start, ", ".join(failed[:3]) or ("" if ok else "crashes or hangs")))
        start = time.monotonic()
        if (ROOT / "data/itch/subsets/20190730/CSCO_ITCH50.bin").exists():
            build("golden", ["tests/golden/golden_replay.cpp"])
            ok, out = run("golden")
            rows.append(("tests:golden", "missed" if ok else "caught", time.monotonic() - start, "" if ok else "journal differs"))
        start = time.monotonic()
        if err := build("formal_link", ["formal/link/link.cpp"]):
            rows.append(("formal", "caught", time.monotonic() - start, "does not compile"))
            return rows
        found = []
        if sorted_lines(run("formal_link", "states")[1]) != tla_states():
            found.append("state table")
        if sorted_lines(run("formal_link", "contracts")[1]) != sorted_lines(run_lean("Contract.lean")):
            found.append("contract table")
        f = fills(2_000, 7)
        r = subprocess.run([str(d / "formal_link"), "ledger"], input=f, capture_output=True, text=True)
        if r.stdout != run_lean("Ledger.lean", f):
            found.append("books")
        q = quotes(2_000, 7)
        r = subprocess.run([str(d / "formal_link"), "prices"], input=q, capture_output=True, text=True)
        if r.stdout != run_lean("Contract.lean", q, "prices"):
            found.append("prices")
        for part in ("rings", "journal"):
            if not run("formal_link", part)[0]:
                found.append(part)
        if any(e[0].startswith("platform/") for e in b.cpp) and not race_free([f"-I{d}/src", f"-I{ROOT}"])[0]:
            found.append("ThreadSanitizer")
        if not run("formal_link", "random", "1000", "1")[0]:
            found.append("random sessions")
        if not run("formal_link", "random", "1000", "1", "fixed")[0]:
            found.append("random sessions with count_in_flight")
        if not run("formal_link", "findings")[0]:
            found.append("counterexamples")
        day = ROOT / "data/itch/subsets/20190730/CSCO_ITCH50.bin"
        if day.exists():
            ok, out = run("formal_link", "trace", str(day), "800")
            try:
                a = explain(out.splitlines())
                if a.what != "NotExplained":
                    found.append("journal not explained")
            except (ValueError, KeyError):
                found.append("journal not explained")
        rows.append(("formal", "caught" if found else "missed", time.monotonic() - start, ", ".join(found)))
    return rows


def tampered() -> list[tuple[str, str, str]]:
    """One line of a real journal changed or left out: the model must reject every one."""
    lines = link("trace", str(ROOT / "data/itch/subsets/20190730/CSCO_ITCH50.bin"), "300").splitlines()
    at = {k: next(i for i, x in enumerate(lines) if x.startswith(k) and i > 60) for k in ("Fill", "Replaced", "ReplaceSent")}
    w = lines[at["Fill"]].split()
    w[4] = str(int(w[4]) + 100)
    r = lines[at["Replaced"]].split()
    r[3] = str(int(r[3]) + 100)
    changes = {"a fill is missing": lines[: at["Fill"]] + lines[at["Fill"] + 1:],
               "a fill is 100 shares larger": lines[: at["Fill"]] + [" ".join(w)] + lines[at["Fill"] + 1:],
               "a confirmation at another price": lines[: at["Replaced"]] + [" ".join(r)] + lines[at["Replaced"] + 1:],
               "a confirmation is missing": lines[: at["Replaced"]] + lines[at["Replaced"] + 1:],
               "a replace is missing": lines[: at["ReplaceSent"]] + lines[at["ReplaceSent"] + 1:],
               "a confirmation arrives twice": lines[: at["Replaced"]] + [lines[at["Replaced"]]] + lines[at["Replaced"]:],
               "nothing changed": lines}
    return [(k, "accepted" if explain(v).what == "NotExplained" else "rejected", "") for k, v in changes.items()]


def main() -> int:
    mode = sys.argv[1] if len(sys.argv) > 1 else ""
    if mode not in ("models", "cpp"):
        print(__doc__)
        return 2
    with ThreadPoolExecutor(JOBS) as pool:
        if mode == "models":
            jobs = [(b, "TLA+", in_tla) for b in BUGS if b.tla] + [(b, "Lean", in_lean) for b in BUGS if b.lean]
            for (b, tool, _), (verdict, sec, detail) in zip(jobs, pool.map(lambda j: j[2](j[0]), jobs)):
                print(f"{b.name}\t{tool}\t{verdict}\t{sec:.1f}\t{detail}", flush=True)
            jobs = [(b, "TLA+", in_tla) for b in HARMLESS] + [(b, "Lean", in_lean) for b in HARMLESS]
            for (b, tool, _), (verdict, sec, detail) in zip(jobs, pool.map(lambda j: j[2](j[0]), jobs)):
                print(f"harmless: {b.name}\t{tool}\t{'false alarm' if verdict == 'caught' else 'quiet'}\t{sec:.1f}\t{detail}", flush=True)
            if LINK.exists() and (ROOT / "data/itch/subsets/20190730/CSCO_ITCH50.bin").exists():
                for what, verdict, _ in tampered():
                    print(f"journal: {what}\tTLA+\t{verdict}\t\t")
        else:
            gtest = Path(sys.argv[2]).resolve()
            only = sys.argv[3:]
            bugs = [b for b in BUGS if b.cpp and (not only or b.name in only)]
            for b, rows in zip(bugs, pool.map(lambda b: in_cpp(b, gtest), bugs)):
                for checker, verdict, sec, detail in rows:
                    print(f"{b.name}\t{checker}\t{verdict}\t{sec:.1f}\t{detail}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
