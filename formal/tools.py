"""Running TLC and Lean: where they are, and what their answers mean."""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
TLA, LEAN = HERE / "tla", HERE / "lean"


def tlc_jar() -> Path | None:
    p = Path(os.environ.get("TLA2TOOLS", HERE / ".tools" / "tla2tools.jar"))
    return p if p.is_file() and shutil.which("java") else None


def lean_binary() -> str | None:
    own = HERE / ".tools" / "lean" / "bin" / "lean"
    return os.environ.get("LEAN") or (str(own) if own.exists() else shutil.which("lean"))


@dataclass(frozen=True)
class Answer:
    verdict: str        # "holds", "violated", "deadlock", "error"
    what: str = ""      # the property violated, or the first error
    states: int = 0     # distinct states
    steps: int = 0      # length of the counterexample
    seconds: float = 0.0
    output: str = ""


def tlc(module: str, config: str, extra: dict[str, str] | None = None, deadlock: bool = False, timeout: int = 300) -> Answer:
    """Checks one model. `extra` replaces or adds module files, by name."""
    jar = tlc_jar()
    assert jar is not None
    with tempfile.TemporaryDirectory(prefix="tlc_") as d:
        for f in TLA.glob("*.tla"):
            shutil.copy(f, d)
        for name, text in (extra or {}).items():
            Path(d, name).write_text(text)
        Path(d, "tmp").mkdir()
        Path(d, "model.cfg").write_text(config)
        env = {k: v for k, v in os.environ.items() if k not in ("JAVA_TOOL_OPTIONS", "_JAVA_OPTIONS")}
        cmd = ["java", "-XX:+UseParallelGC", "-XX:ParallelGCThreads=2", f"-Xmx{os.environ.get('TLC_HEAP', '3g')}", f"-Djava.io.tmpdir={d}/tmp", "-cp", str(jar), "tlc2.TLC",
               "-workers", "1", "-metadir", f"{d}/meta", "-config", "model.cfg"] + ([] if deadlock else ["-deadlock"]) + [f"{module}.tla"]
        start = time.monotonic()
        try:
            out = subprocess.run(cmd, cwd=d, env=env, capture_output=True, text=True, timeout=timeout).stdout
        except subprocess.TimeoutExpired:
            return Answer("error", f"no answer in {timeout} s", seconds=timeout)
        took = time.monotonic() - start
    found = re.findall(r"([\d,]+) distinct states found", out)
    states = int(found[-1].replace(",", "")) if found else 0
    steps = len(re.findall(r"^State \d+:", out, re.M))
    if m := re.search(r"(?:Invariant|Action property) (\S+) is violated", out):
        return Answer("violated", m[1], states, steps, took, out)
    if "Temporal properties were violated" in out:
        return Answer("violated", "liveness", states, steps, took, out)
    if "Deadlock reached" in out:
        return Answer("deadlock", "", states, steps, took, out)
    if "No error has been found" in out:
        return Answer("holds", "", states, 0, took, out)
    first = next((line for line in out.splitlines() if "rror" in line), "no verdict")
    return Answer("error", first, states, steps, took, out)


def lean(name: str, text: str | None = None, timeout: int = 300) -> Answer:
    """Checks one proof file. A `sorry` or a new axiom does not count as a proof."""
    binary = lean_binary()
    assert binary is not None
    source = text if text is not None else (LEAN / name).read_text()
    theorems = re.findall(r"^theorem (\S+)", source, re.M)
    with tempfile.TemporaryDirectory(prefix="lean_") as d:
        f = Path(d, name)
        f.write_text(source + "\n" + "\n".join(f"#print axioms {t}" for t in theorems) + "\n")
        start = time.monotonic()
        try:
            r = subprocess.run([binary, name], cwd=d, capture_output=True, text=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return Answer("error", f"no answer in {timeout} s", seconds=timeout)
        took = time.monotonic() - start
    out = r.stdout + r.stderr
    used = set(re.findall(r"[\w.]+", " ".join(re.findall(r"depends on axioms: \[([^\]]*)\]", out))))
    if r.returncode != 0:
        line = re.search(r":(\d+):\d+: error", out)
        at = int(line[1]) if line else 0
        broken = [m[1] for m in re.finditer(r"^theorem (\S+)", source, re.M) if source[: m.start()].count("\n") < at]
        return Answer("violated", broken[-1] if broken else "does not compile", seconds=took, output=out)
    if used - {"propext", "Quot.sound", "Classical.choice"}:
        return Answer("error", f"rests on {sorted(used)}", seconds=took, output=out)
    return Answer("holds", f"{len(theorems)} theorems", states=len(theorems), seconds=took, output=out)
