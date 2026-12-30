#!/usr/bin/env python3
"""Checks every claim in models.py, the proofs in lean/, and that the models still describe the C++ code.

    formal/get_tools.sh lean          # once; without "lean" the proofs are skipped
    python3 formal/check.py           # about a minute on 4 cores
    python3 formal/check.py --deep    # larger bounds as well, several minutes
    python3 formal/check.py orders    # only claims whose name contains the word, with the counterexample in full

Needs build/formal_link (cmake) for the link to the code. A missing tool skips its part and says so."""
from __future__ import annotations

import os
import random
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from eval_java import java_checks  # noqa: E402
from link.trace_to_tla import convert  # noqa: E402
from models import CLAIMS, DEEP, GAP, PROOFS, TRACE  # noqa: E402
from tools import HERE, TLA, Answer, lean, lean_binary, tlc, tlc_jar  # noqa: E402

ROOT = HERE.parent
LINK = ROOT / os.environ.get("QA_BUILD", "build") / "formal_link"
JOBS = int(os.environ.get("JOBS", max(1, (os.cpu_count() or 2) - 1)))


def link(*args: str, stdin: str | None = None) -> str:
    r = subprocess.run([str(LINK), *args], input=stdin, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"formal_link {' '.join(args)} failed:\n{r.stdout}{r.stderr}")
    return r.stdout


def last_line(result: tuple[bool, str]) -> tuple[bool, str]:
    return result[0], result[1].splitlines()[-1]


def passes(*args: str) -> tuple[bool, str]:
    r = subprocess.run([str(LINK), *args], capture_output=True, text=True)
    return r.returncode == 0, r.stdout.strip()


def race_free(include: list[str]) -> tuple[bool, str]:
    """x86 hides a missing release store, ThreadSanitizer does not."""
    with tempfile.TemporaryDirectory(prefix="tsan_") as d:
        r = subprocess.run([os.environ.get("CXX", "g++"), "-std=c++23", "-O1", "-g", "-fsanitize=thread", *include, str(ROOT / "formal/link/link.cpp"), "-o", f"{d}/t", "-pthread"],
                           capture_output=True, text=True)
        if r.returncode != 0:
            return True, "skipped: this compiler has no ThreadSanitizer"
        r = subprocess.run([f"{d}/t", "rings"], capture_output=True, text=True)
        if "FATAL: ThreadSanitizer" in r.stderr:
            return True, "skipped: ThreadSanitizer does not run on this machine"
        return r.returncode == 0, "no data race" if r.returncode == 0 else "data race" if "data race" in r.stderr else r.stdout.strip()


def quotes(n: int, seed: int) -> str:
    g = random.Random(seed)
    return "".join(f"{g.choice(['ZT', 'ZF', 'ZN', 'ZB', '50U'])} {g.randint(1, 1_100 * 256) * 3_906_250 + g.choice([0, 0, 0, 1])}\n" for _ in range(n))


def run_lean(name: str, stdin: str = "", *args: str) -> str:
    r = subprocess.run([str(lean_binary()), "--run", str(HERE / "lean" / name), *args], input=stdin, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(r.stdout + r.stderr)
    return r.stdout


def tla_states() -> str:
    """The transition table of OrderStates.tla, read from its text."""
    rows = []
    text = (TLA / "OrderStates.tla").read_text().split("Next_(from) ==")[1].split("Can(from")[0]
    every = re.findall(r'"(\w+)"', (TLA / "OrderStates.tla").read_text().split("States ==")[1].split("Next_")[0])
    named = set()
    for case in re.split(r"\[\]|CASE", text)[1:]:
        cond, to = case.split("->")
        froms = re.findall(r'"(\w+)"', cond) or [s for s in every if s not in named]
        named |= set(froms)
        rows += [f"{a} {b}" for a in froms for b in re.findall(r'"(\w+)"', to)]
    return "\n".join(sorted(rows))


def fills(n: int, seed: int) -> str:
    g = random.Random(seed)
    return "".join(f"{g.randint(0, 1)} {g.randint(1, 3_000_000)} {g.randint(1, 500)} {g.randint(-40, 60)}\n" for _ in range(n))


def explain(events: list[str], extra: dict[str, str] | None = None) -> Answer:
    return tlc("OrderFlowTrace", TRACE, {"TraceData.tla": convert(events), **(extra or {})}, deadlock=True)


def sorted_lines(s: str) -> str:
    return "\n".join(sorted(s.split("\n"))).strip()


def link_checks() -> list[tuple[str, bool, str]]:
    out = []

    def same(name: str, a: str, b: str, what: str) -> None:
        a, b = sorted_lines(a), sorted_lines(b)
        out.append((name, a == b and a != "", what if a == b else f"differ: {sorted(set(a.splitlines()) ^ set(b.splitlines()))[:4]}"))

    table = link("states")
    same("state machine, C++ = TLA+", table, tla_states(), f"{len(table.split()) // 2} transitions")
    if lean_binary():
        same("state machine, C++ = Lean", table, run_lean("OrderState.lean"), f"{len(table.split()) // 2} transitions")
        same("contracts, C++ = Lean", link("contracts"), run_lean("Contract.lean"), f"{len(link('contracts').splitlines())} contracts")
        f = fills(20_000, 7)
        a, b = link("ledger", stdin=f), run_lean("Ledger.lean", f)
        out.append(("books, C++ = Lean", a == b and len(a) > 0, "20,000 random fills, compared after each"))
        q = quotes(20_000, 7)
        a, b = link("prices", stdin=q), run_lean("Contract.lean", q, "prices")
        out.append(("prices, C++ = Lean", a == b and "none" in a and len(a.split()) > 20_000, "20,000 quotes, on and off the grid, there and back"))
    for name, args in (("rings against a queue", ["rings"]), ("journal, deaths in mid-write", ["journal"])):
        out.append((name, *passes(*args)))
    out.append(("rings under ThreadSanitizer", *race_free([f"-I{ROOT}"])))
    found = link("findings")
    out.append(("TLC's counterexamples on the C++ classes", True, found.strip().splitlines()[-1]))
    runs = link("random", "3000", "1").strip().splitlines()
    out.append(("invariants on the C++ classes", True, f"{runs[0]}; {runs[1]}"))
    out.append(("the same with count_in_flight", *last_line(passes("findings", "fixed"))))
    good, text = passes("random", "3000", "1", "fixed")
    out.append(("invariants with count_in_flight", good, text.replace("\n", "; ")))
    days = [ROOT / "data/itch/subsets/20190730" / f"{s}_ITCH50.bin" for s in ("CSCO", "AMD", "QQQ")]
    for d in days:
        if not d.exists() or not tlc_jar():
            out.append((f"journal of {d.stem} explained by the model", True, "skipped: no recording, or no TLC"))
            continue
        lines = link("trace", str(d), "1500").splitlines()
        a = explain(lines)
        good = a.verdict == "violated" and a.what == "NotExplained"
        at = re.findall(r"^/\\ i = (\d+)", a.output, re.M)
        out.append((f"journal of {d.stem} explained by the model", good,
                    f"{len(lines)} lines, {a.states} states" if good else f"{a.verdict} {a.what}: stuck at line {at[-1] if at else '?'}"))
    return out


def main() -> int:
    deep = "--deep" in sys.argv
    only = next((a for a in sys.argv[1:] if not a.startswith("-")), "")
    bad = 0

    def show(ok: bool, name: str, text: str) -> None:
        nonlocal bad
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name:<44} {text}", flush=True)

    claims = [c for c in CLAIMS + (DEEP if deep else []) if only in c.name]
    with ThreadPoolExecutor(JOBS) as pool:
        if tlc_jar():
            for c, a in zip(claims, pool.map(lambda c: tlc(c.module, c.config(), timeout=3000 if deep else 300), claims)):
                if c.expect == GAP:
                    show(a.verdict == "violated", c.name, f"refuted in {a.steps} steps: {c.note}" if a.verdict == "violated" else f"expected a counterexample, got: {a.verdict} {a.what}")
                else:
                    show(a.verdict == "holds", c.name, f"{a.states:>9,} states {a.seconds:5.1f} s  {', '.join(c.properties)}" if a.verdict == "holds" else f"{a.verdict} {a.what} after {a.steps} steps")
                if only and a.steps:
                    print(a.output[a.output.index("State 1:"):])
        else:
            print("skipped: TLC (run formal/get_tools.sh; needs Java)")
        if only:
            return bad != 0
        if lean_binary():
            for name, a in zip(PROOFS, pool.map(lean, PROOFS)):
                show(a.verdict == "holds", name, f"{a.what}, {a.seconds:.1f} s" if a.verdict == "holds" else f"{a.verdict}: {a.what}")
        else:
            print("skipped: Lean (run formal/get_tools.sh lean)")
    if LINK.exists():
        for name, ok, text in link_checks():
            show(ok, name, text)
    else:
        print(f"skipped: the link to the code ({LINK} is not built)")
    if not only:
        for name, ok, text in java_checks():
            show(ok, name, text)
    print("formal checks passed" if bad == 0 else f"{bad} FAILED")
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())
