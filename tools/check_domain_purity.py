"""Fails if an inner layer depends on an outer one.

C++ (domain/, application/): only the C++ standard library and each other, never an OS, socket, platform or adapter header;
and domain/ never includes application/.
Python (longterm/): domain imports only the standard library's calculations, application only domain. Run in CI before the build.
"""
import ast
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
MAY_INCLUDE = {"domain": ("domain/",), "application": ("domain/", "application/")}
FORBIDDEN_SYSTEM = {"windows.h", "pthread.h", "sched.h", "sys/socket.h", "unistd.h", "intrin.h", "x86intrin.h"}
PURE_MODULES = {"collections", "dataclasses", "datetime", "math", "statistics", "typing"}
MAY_IMPORT = {"domain": {"domain"}, "application": {"domain", "application"}}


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
    """(is it our own package, top name) of an import statement in longterm/<layer>/."""
    if isinstance(node, ast.Import):
        return [(False, a.name.split(".")[0]) for a in node.names]
    if node.level == 0:
        return [(False, node.module.split(".")[0])]
    if node.level == 1:
        return [(True, layer)]
    return [(True, node.module.split(".")[0])] if node.module else [(True, a.name) for a in node.names]


def python_violations(layer):
    for f in sorted((ROOT / "longterm" / layer).glob("*.py")):
        for node in ast.walk(ast.parse(f.read_text(encoding="utf-8"))):
            if isinstance(node, (ast.Import, ast.ImportFrom)):
                for ours, name in imported(node, layer):
                    if name not in (MAY_IMPORT[layer] if ours else PURE_MODULES):
                        yield f"{f.relative_to(ROOT)}:{node.lineno}: {layer}/ may not import {name}"


bad = [v for layer in ("domain", "application") for check in (cpp_violations, python_violations) for v in check(layer)]
print("\n".join(bad) if bad else "domain/ and application/ are clean, in C++ and in longterm/")
sys.exit(1 if bad else 0)
