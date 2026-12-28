"""Fails if domain/ or application/ include anything outside the hexagon's core.

The design rule: the domain and application layers include only the C++ standard library and
each other, never an OS, socket, platform or adapter header. Run in CI before the build.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
ALLOWED_PROJECT = ("domain/", "application/")
FORBIDDEN_SYSTEM = {"windows.h", "pthread.h", "sched.h", "sys/socket.h", "unistd.h", "intrin.h", "x86intrin.h"}

bad = []
for layer in ("domain", "application"):
    for f in (ROOT / layer).rglob("*.hpp"):
        for n, line in enumerate(f.read_text().splitlines(), 1):
            m = re.match(r'\s*#\s*include\s*[<"]([^>"]+)[>"]', line)
            if not m:
                continue
            inc = m.group(1)
            if '"' in line and not inc.startswith(ALLOWED_PROJECT):
                bad.append(f"{f.relative_to(ROOT)}:{n}: project include outside the core: {inc}")
            if inc in FORBIDDEN_SYSTEM:
                bad.append(f"{f.relative_to(ROOT)}:{n}: OS header in the core: {inc}")

print("\n".join(bad) if bad else "domain/ and application/ are clean")
sys.exit(1 if bad else 0)
