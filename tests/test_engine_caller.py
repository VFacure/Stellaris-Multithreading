"""Every caller a detour reads goes through smt::engine_caller (src/engine_caller.hpp).

Usage: test_engine_caller.py

The failure it catches: a detour that picks its behaviour by `__builtin_return_address(0)` alone goes blind when the
per-subsystem clock redirects its call site through the relay (it sees the relay's return point, never the engine
site). tests/engine_caller_test.cpp proves engine_caller; this rule makes every detour use it. The rule is also broken
in memory and the check must then fail.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
READ = "__builtin_return_address"
WRAPPED = re.compile(r"engine_caller\(\s*__builtin_return_address\(")


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    sys.exit(1)


def raw_reads(sources: dict[str, str]) -> list[str]:
    """`file:line` of every read of a return address that is not engine_caller's argument."""
    found = []
    for name, text in sources.items():
        for number, line in enumerate(text.splitlines(), 1):
            code = line.split("//", 1)[0]
            if code.count(READ) > len(WRAPPED.findall(code)):
                found.append(f"{name}:{number}")
    return found


def main() -> int:
    sources = {}
    for path in sorted((ROOT / "src").rglob("*")):
        if path.suffix in (".cpp", ".hpp", ".h", ".c") and path.name != "engine_caller.hpp":
            sources[str(path.relative_to(ROOT))] = path.read_text(encoding="utf-8", errors="replace")
    readers = [name for name, text in sources.items() if WRAPPED.search(text)]
    if not readers:
        fail("no source reads its caller through engine_caller; the check looks in the wrong place")
    bad = raw_reads(sources)
    if bad:
        fail("a detour reads its caller without engine_caller (blind behind the clock's relay): " + ", ".join(bad))
    # The rule broken in memory: one wrapped read made raw again.
    name = readers[0]
    broken = dict(sources)
    broken[name] = WRAPPED.sub("(__builtin_return_address(", sources[name], count=1)
    if not raw_reads(broken):
        fail(f"a raw caller read put back into {name} is not caught")
    print(f"test_engine_caller: passed ({len(readers)} files read their caller through engine_caller)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
