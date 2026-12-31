"""Fails if an inner layer depends on an outer one.

C++ (domain/, application/): only the C++ standard library and each other, never an OS, socket, platform or adapter header;
and domain/ never includes application/.
Python (PYTHON_CONTEXTS): domain imports only the standard library's calculations, application only domain. 
Java (the warm path): each package may use only the packages listed for it, so dependencies point inwards and cannot form a
circle. A new arrow is a decision: add it here. Run in CI before the build.
"""
import ast
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
MAY_INCLUDE = {"domain": ("domain/",), "application": ("domain/", "application/")}
FORBIDDEN_SYSTEM = {"windows.h", "pthread.h", "sched.h", "sys/socket.h", "unistd.h", "intrin.h", "x86intrin.h"}
PYTHON_CONTEXTS = ("longterm", "rates", "assetbacked", "etf", "mbs", "shopwatch", "statements", "retail", "quality")  # separate research contexts; none may use another
PURE_MODULES = {"bisect", "collections", "dataclasses", "datetime", "math", "statistics", "typing"}
MAY_IMPORT = {"domain": {"domain"}, "application": {"domain", "application"}}
WARM = ROOT / "warm/src/main/java/com/quantapp/warm"
WARM_MAY_USE = {
    "model": set(), "json": set(), "tickstore": set(),
    "position": {"model"}, "risk": {"model"}, "refdata": {"model"}, "report": {"model", "risk"},
    "control": {"model", "json"}, "ingest": {"json"},
    "ipc": {"model", "control"}, "ingest.social": {"ingest", "json"}, "alert": {"json"}, "session": {"json", "model"},
    "backtest": {"json", "session"}, "auth": {"json", "control"},
    "web": {"auth", "backtest", "control", "json", "model", "report", "session"},
    "app": None,  # puts everything together, so it may use everything; nothing may use it
}


def cpp_violations(layer):
    for f in sorted((ROOT / layer).rglob("*.hpp")):
        for n, line in enumerate(f.read_text(encoding="utf-8").splitlines(), 1):
            m = re.match(r'\s*#\s*include\s*([<"])([^>"]+)[>"]', line)
            if not m:
                continue
            quote, name = m.groups()
            if quote == '"' and not name.startswith(MAY_INCLUDE[layer]):
                yield f"{f.relative_to(ROOT)}:{n}: {layer}/ may not include {name}"
            if name in FORBIDDEN_SYSTEM:
                yield f"{f.relative_to(ROOT)}:{n}: OS header in the core: {name}"


def imported(node, layer):
    """(is it our own package, top name) of an import statement in <context>/<layer>/."""
    if isinstance(node, ast.Import):
        return [(False, a.name.split(".")[0]) for a in node.names]
    if node.level == 0:
        return [(False, node.module.split(".")[0])]
    if node.level == 1:
        return [(True, layer)]
    return [(True, node.module.split(".")[0])] if node.module else [(True, a.name) for a in node.names]


def python_violations(layer):
    for f in sorted(f for c in PYTHON_CONTEXTS for f in (ROOT / c / layer).glob("*.py")):
        for node in ast.walk(ast.parse(f.read_text(encoding="utf-8"))):
            if isinstance(node, (ast.Import, ast.ImportFrom)):
                for ours, name in imported(node, layer):
                    if name not in (MAY_IMPORT[layer] if ours else PURE_MODULES):
                        yield f"{f.relative_to(ROOT)}:{node.lineno}: {layer}/ may not import {name}"


def warm_violations():
    for f in sorted(WARM.rglob("*.java")):
        package = ".".join(f.relative_to(WARM).parts[:-1])
        if package not in WARM_MAY_USE:
            yield f"{f.relative_to(ROOT)}: package {package} is not in WARM_MAY_USE"
            continue
        # Anywhere in the code, not only in imports: a full name works without one.
        for n, line in enumerate(f.read_text(encoding="utf-8").splitlines(), 1):
            for used in re.findall(r"com\.quantapp\.warm\.((?:[a-z]+\.)*[a-z]+)\.(?:[A-Z*])", re.sub(r'"[^"]*"|^\s*\*.*', "", line)):
                allowed = WARM_MAY_USE[package]
                if used != package and allowed is not None and used not in allowed:
                    yield f"{f.relative_to(ROOT)}:{n}: {package} may not use {used}"


bad = [v for layer in ("domain", "application") for check in (cpp_violations, python_violations) for v in check(layer)]
bad += warm_violations()
print("\n".join(bad) if bad else "dependencies point inwards: domain/ and application/ in C++ and the Python research contexts, and the warm path's packages")
sys.exit(1 if bad else 0)
