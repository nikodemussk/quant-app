#!/usr/bin/env python3
"""The Java side of the shared-memory ring: MappedRing.java against ShmRing.tla, and how good that check is.

    python3 formal/eval_java.py          # the checks: RingModelTest, its traces read by TLC, Java against C++ (seconds)
    python3 formal/eval_java.py bugs     # plants each bug below in a copy of MappedRing.java and counts who notices (three minutes)

Needs JDK 21; for the traces formal/get_tools.sh, for C++ a compiler or build/ring_peer. Everything is compiled in a
temporary directory. Bugs are printed as `bug <tab> checker <tab> verdict <tab> seconds <tab> detail`."""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from tools import HERE, tlc, tlc_jar  # noqa: E402

ROOT = HERE.parent
BUILD = ROOT / os.environ.get("QA_BUILD", "build")
MAIN, TEST = ROOT / "warm/src/main/java", ROOT / "warm/src/test/java"
RING = "com/quantapp/warm/ipc/MappedRing.java"
ENV = {k: v for k, v in os.environ.items() if k not in ("JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS")}
JOBS = min(2, int(os.environ.get("JOBS", 2)))
LENS = {4: "{1, 2, 3}", 8: "{1, 2, 3, 5}"}  # words in the ring: record lengths, as in the claims shm-crashes and shm-8

# The bugs were fixed before the first run of RingModelTest and are not changed to suit it.
# Each: name, what it is, and the exact pieces of text to replace.
BUGS: list[tuple[str, str, tuple[tuple[str, str], ...]]] = [
    ("forgets-padding", "the full check forgets the padding at the end of the file", ((" = need <= toEnd ? need : toEnd + need;", " = need;"),)),
    ("tail-without-padding", "the published position leaves the padding out", (("            tail += toEnd;\n", ""),)),
    ("frees-early", "the reader frees the batch before the handler has read it",
     (("        int n = 0;\n        while", "        int n = 0;\n        LONGS.setRelease(buf, HEAD, tail);\n        while"),)),
    ("tail-before-payload", "the tail is published before the payload is written",
     (("        buf.put(HEADER + off + RECORD_HEADER, payload, payload.position(), len);\n", ""),
      ("        LONGS.setRelease(buf, TAIL, tail + need);\n",
       "        LONGS.setRelease(buf, TAIL, tail + need);\n        buf.put(HEADER + off + RECORD_HEADER, payload, payload.position(), len);\n"))),
    ("tail-opaque", "memory order: the tail is written with setOpaque", (("LONGS.setRelease(buf, TAIL, tail + need)", "LONGS.setOpaque(buf, TAIL, tail + need)"),)),
    ("tail-plain", "memory order: the tail is written with a plain set", (("LONGS.setRelease(buf, TAIL, tail + need)", "LONGS.set(buf, TAIL, tail + need)"),)),
    ("tail-read-opaque", "memory order: the reader reads the tail with getOpaque",
     (("final long tail = (long) LONGS.getAcquire(buf, TAIL);", "final long tail = (long) LONGS.getOpaque(buf, TAIL);"),)),
    ("one-word-too-many", "the full check lets one word too many in", (("tail + total - head > capacity)", "tail + total - head > capacity + 8)"),)),
    ("one-word-too-few", "the full check refuses a record that fits exactly", (("tail + total - head > capacity)", "tail + total - head >= capacity)"),)),
    ("no-wrap", "a record that does not fit before the end is written over it", (("if (need > toEnd) {", "if (toEnd == 0) {"),)),
    ("ignores-full", "the full check is gone", (("if (tail + total - head > capacity) { dropped++; return false; }", ""),)),
    ("pad-type-stale", "the padding record keeps the type of an older record", (("            buf.putInt(HEADER + off + 4, 0);\n", ""),)),
    ("length-not-rounded", "the header holds the length before rounding up to 8", (("buf.putInt(HEADER + off, need);", "buf.putInt(HEADER + off, RECORD_HEADER + len);"),)),
    ("frees-unread", "a read that stops at maxRecords frees everything it saw", (("LONGS.setRelease(buf, HEAD, head);", "LONGS.setRelease(buf, HEAD, tail);"),)),
]
HARMLESS: list[tuple[str, str, tuple[tuple[str, str], ...]]] = [
    ("tail-volatile", "the tail is written with setVolatile, stronger than needed", (("LONGS.setRelease(buf, TAIL, tail + need)", "LONGS.setVolatile(buf, TAIL, tail + need)"),)),
    ("payload-first", "the payload is written before the header; both before the tail",
     (("        buf.putInt(HEADER + off, need);\n        buf.putInt(HEADER + off + 4, type);\n", ""),
      ("        LONGS.setOpaque(buf, BEAT, System.currentTimeMillis() * 1_000_000L);\n        LONGS.setRelease(buf, TAIL",
       "        buf.putInt(HEADER + off, need);\n        buf.putInt(HEADER + off + 4, type);\n        LONGS.setOpaque(buf, BEAT, System.currentTimeMillis() * 1_000_000L);\n        LONGS.setRelease(buf, TAIL"))),
]


def run(*cmd: object, timeout: int = 90) -> tuple[bool, str]:
    try:
        r = subprocess.run([str(c) for c in cmd], env=ENV, capture_output=True, text=True, timeout=timeout)
        return r.returncode == 0, r.stdout + r.stderr
    except subprocess.TimeoutExpired:
        return False, "FAIL: hangs"


def need(done: tuple[bool, str]) -> None:
    if not done[0]:
        raise SystemExit(done[1])


def javac(out: Path, files: list[Path], path: str = "") -> tuple[bool, str]:
    out.mkdir(exist_ok=True)
    return run("javac", "--release", "21", "-cp", path or out, "-d", out, *files)


def java(path: str, test: str, *args: object) -> tuple[bool, str]:
    return run("java", "-cp", path, f"com.quantapp.warm.{test}", *args)


def tool(name: str, source: str, d: Path) -> Path | None:
    """A C++ program: the built one, or compiled here."""
    if (BUILD / name).exists():
        return BUILD / name
    return d / name if run(os.environ.get("CXX", "g++"), "-std=c++23", "-O2", f"-I{ROOT}", ROOT / source, "-o", d / name, "-pthread")[0] else None


def explained(words: int, text: str) -> tuple[bool, str]:
    """Does ShmRing.tla allow these runs?"""
    a = tlc("ShmRingTrace", f"SPECIFICATION TraceSpec\nCONSTANTS Cap = {words} Lens = {LENS[words]} Items = 1000 Crashes = 1000\n"
            "INVARIANTS NoTornRead NothingUnreadIsOverwritten Bounded NoLoss ExactlyOnce\n", {"TraceData.tla": text}, deadlock=True)
    lines = len(re.findall(r'<<"', text))
    if a.verdict == "holds":
        return True, f"{len(text.splitlines()) - 3} runs, {lines} lines, {a.states} states"
    at = {v: (re.findall(rf"^/\\ {v} = (\d+)", a.output, re.M) or "?")[-1] for v in "ni"}
    return False, f"{a.verdict} {a.what}: run {at['n']}, line {at['i']}"


def altered(text: str) -> dict[str, str]:
    """One line of one run changed: the model must reject each."""
    def last(pattern: str, new: str) -> str:
        m = list(re.finditer(pattern, text))[-1]
        return text[: m.start()] + m.expand(new) + text[m.end():]
    return {"a refused write that succeeded": last(r'<<"F",', '<<"W",'), "a write that was refused": last(r'<<"W",', '<<"F",'),
            "another record": last(r'<<"H",(\d+),', r'<<"H",1\1,'), "a record left out": last(r'<<"H",[^>]*>>,<<"D",[^>]*>>,', ""),
            "a batch freed although the reader died": last(r'<<"X",0,\d+,(\d+)>>', r'<<"X",0,\1,\1>>'),
            "a tail without its padding": last(r'(<<"\w",\d+,\d+,)7>>,<<"W",2,(\d+),10>>', r'\g<1>7>>,<<"W",2,\2,9>>')}


def ordered(source: str) -> tuple[bool, str]:
    """x86 hides a missing release or acquire and Java has no ThreadSanitizer, so this reads the text: it is a rule, not a test."""
    read, write = (source.split(f"public {head}(")[1].split("\n    }\n")[0] for head in ("int read", "boolean write"))
    strong = {"set": ("setRelease", "setVolatile"), "get": ("getAcquire", "getVolatile")}
    wrong = [f"{call}({at}) in {name}" for name, body, other in (("read", read, "TAIL"), ("write", write, "HEAD"))
             for call, at in re.findall(r"LONGS\.(\w+)\(buf, (HEAD|TAIL)", body)
             if call not in strong[call[:3]] and (call[:3] == "set" or at == other)]
    seen = f"{read}{write}".count("LONGS.")
    return not wrong and seen >= 6, ", ".join(wrong) or "each side publishes with release and reads the other with acquire"


def java_checks() -> list[tuple[str, bool, str]]:
    if not shutil.which("javac"):
        return [("Java ring", True, "skipped: no JDK")]
    out = []
    with tempfile.TemporaryDirectory(prefix="java_ring_") as tmp:
        d = Path(tmp)
        need(javac(d / "c", [MAIN / RING, TEST / "com/quantapp/warm/RingModelTest.java"]))
        good, text = java(d / "c", "RingModelTest")
        counts = [int(x.replace(",", "")) for x in re.findall(r"([\d,]+) steps", text)]
        out.append(("Java ring beside the model", good, f"{sum(counts):,} steps, compared after each" if good else text.strip()[-300:]))
        out.append(("memory order in MappedRing.java (text only)", *ordered((MAIN / RING).read_text())))
        for words in LENS if tlc_jar() else ():
            need(java(d / "c", "RingModelTest", "trace", words, d / "t.tla"))
            text = (d / "t.tla").read_text()
            out.append((f"Java ring of {words} words explained by TLC", *explained(words, text)))
        if tlc_jar():
            wrong = [k for k, v in altered(text).items() if explained(words, v)[0]]
            out.append(("altered runs of the Java ring", not wrong, f"accepted: {wrong}" if wrong else f"all {len(altered(text))} rejected"))
        peer = tool("ring_peer", "formal/link/ring_peer.cpp", d)
        good, text = java(d / "c", "RingModelTest", "peer", peer) if peer else (True, "skipped: no C++ compiler")
        out.append(("Java ring against the C++ ring", good, text.strip()[-300:]))
    return out


def planted(text: str, edits: tuple[tuple[str, str], ...]) -> str:
    for old, new in edits:
        if text.count(old) != 1:
            raise SystemExit(f"MappedRing.java: the text to replace occurs {text.count(old)} times: {old!r}")
        text = text.replace(old, new)
    return text


def bugs() -> None:
    with tempfile.TemporaryDirectory(prefix="java_bugs_") as tmp:
        d = Path(tmp)
        need(javac(d / "main", sorted(MAIN.rglob("*.java"))))
        need(javac(d / "test", sorted(TEST.rglob("*.java")), str(d / "main")))
        peer, codec = tool("ring_peer", "formal/link/ring_peer.cpp", d), tool("ipc_selftest", "apps/ipc_selftest/ipc_selftest.cpp", d)
        original = (MAIN / RING).read_text()

        def judge(bug: tuple[str, str, tuple[tuple[str, str], ...]]) -> list[str]:
            name, _, edits = bug
            own = d / name
            own.mkdir()
            (own / "MappedRing.java").write_text(planted(original, edits))
            need(javac(own / "c", [own / "MappedRing.java"], str(d / "main")))
            path = f"{own}/c:{d}/main:{d}/test"

            def cross() -> tuple[bool, str]:  # as tools/ci.sh does it
                need(run(codec, "write", own / "ipc"))
                first = java(path, "WarmSelfTest", "codec", own / "ipc")
                return first if not first[0] else run(codec, "check", own / "ipc")

            tests = {"RingModelTest": lambda: java(path, "RingModelTest"), "WarmSelfTest": lambda: java(path, "WarmSelfTest"),
                     "text rule": lambda: ordered((own / "MappedRing.java").read_text())}
            if peer:
                tests["RingModelTest peer"] = lambda: java(path, "RingModelTest", "peer", peer)
            if codec:
                tests["WarmSelfTest codec"] = cross
            rows = []
            for checker, test in tests.items():
                start = time.monotonic()
                good, text = test()
                why = next((x.strip() for x in text.splitlines() if re.search("FAIL|Exception|Error|ring_peer:|ipc_selftest:", x)), text)
                rows.append(f"{name}\t{checker}\t{'missed' if good else 'caught'}\t{time.monotonic() - start:.1f}\t{'' if good else why[:150]}")
            return rows

        with ThreadPoolExecutor(JOBS) as pool:
            for kind, some in (("", [("nothing-changed", "", ()), *HARMLESS]), ("bug", BUGS)):
                for rows in pool.map(judge, some):
                    for row in rows:
                        print(row if kind else "harmless: " + row.replace("\tmissed\t", "\tquiet\t").replace("\tcaught\t", "\tfalse alarm\t"), flush=True)


def main() -> int:
    if sys.argv[1:] == ["bugs"]:
        bugs()
        return 0
    if sys.argv[1:]:
        print(__doc__)
        return 2
    results = java_checks()
    for name, ok, text in results:
        print(f"{'ok  ' if ok else 'FAIL'} {name:<44} {text}")
    return not all(ok for _, ok, _ in results)


if __name__ == "__main__":
    sys.exit(main())
