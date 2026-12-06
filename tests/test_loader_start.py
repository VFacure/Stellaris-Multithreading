"""The DLL's own guard against a start before the game's C runtime (backlog I10).

Usage: test_loader_start.py FIXTURE_DIRECTORY

The loader test (tests/loader_test.cpp) runs the loader in a stand-in that starts like the game. The DLL's guard cannot
run there, because the DLL refuses any executable but the reviewed build before it reaches the guard. So this checks,
statically, the two things the guard rests on, and that each mutation of them is caught:

- In SMT_Initialize, `runtime_not_started` is returned after the build is known (supported_host) and before anything
  calls the game or installs a hook: before MH_Initialize and before every configure_* call.
- The 4.6.0 adapter's runtime heap global (`HeapSwapLayout::crt_heap_rva`) is the one tools/loader_start.py proved,
  from the executable, to be _malloc_base's HeapAlloc heap and zero until the runtime starts (loader_start_fixture.json).

Mutations, on in-memory copies: the guard removed; the guard moved after MH_Initialize; the guard moved after the first
configure call; the adapter's heap global off by eight.
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EXTENSION = ROOT / "src" / "extension.cpp"
BASE_WINMAIN = 0x221efa0  # 4.6.0's; a later build's place comes from tests/ported_addresses.json
GUARD = "return smt::runtime_not_started;"


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    sys.exit(1)


def initialize_body(source: str) -> str:
    start = source.find('SMT_Initialize(void* parameter) {')
    if start < 0:
        return ""
    depth, i = 0, source.index("{", start)
    for j in range(i, len(source)):
        depth += {"{": 1, "}": -1}.get(source[j], 0)
        if depth == 0:
            return source[i:j + 1]
    return ""


def guard_problem(source: str) -> str | None:
    body = initialize_body(source)
    if not body:
        return "SMT_Initialize not found"
    guard = body.find(GUARD)
    if guard < 0:
        return "SMT_Initialize never returns runtime_not_started"
    host = body.find("smt::supported_host()")
    if host < 0 or host > guard:
        return "the guard comes before the build is known"
    hooks = body.find("MH_Initialize()")
    if hooks < 0 or hooks < guard:
        return "the guard comes after MH_Initialize"
    configure = re.search(r"smt::configure_\w+\(", body)
    if configure and configure.start() < guard:
        return f"the guard comes after {configure.group(0)}"
    return None


def adapter_heap(adapter: str) -> int | None:
    # The mimalloc heap layout: five routines, then the runtime heap global, then the two trigger instance routines
    # (instance_lock.hpp), then the modifier links (modifier_links.hpp).
    routine = r'\{0x[0-9a-f]+,\d+,"[0-9a-f]{64}"\}'
    match = re.search(r'\{(' + routine + r',){5}(0x[0-9a-f]+),' + routine + ',' + routine + ',' + routine, adapter)
    return int(match.group(2), 16) if match else None


def heap_problem(adapter: str, fixture: dict) -> str | None:
    proved = int(fixture["runtime_heap"]["crt_heap"], 16)
    found = adapter_heap(adapter)
    if found is None:
        return "the adapter has no runtime heap global"
    if found != proved:
        return f"the adapter's runtime heap global {found:#x} is not the proved {proved:#x}"
    if not fixture["runtime_heap"].get("zero_until_runtime_start"):
        return "the runtime heap global is not proved zero until the runtime starts"
    return None


def main() -> None:
    if len(sys.argv) != 2:
        fail("usage: test_loader_start.py FIXTURE_DIRECTORY")
    fixture = json.loads((Path(sys.argv[1]) / "loader_start_fixture.json").read_text(encoding="utf-8"))
    build = fixture.get("build_id", "4_6_0_6b23d65a")
    ported = json.loads((ROOT / "tests" / "ported_addresses.json").read_text(encoding="utf-8")).get(build, {})
    winmain = int(ported.get(hex(BASE_WINMAIN), hex(BASE_WINMAIN)), 16)
    if fixture.get("winmain") != hex(winmain) or fixture.get("game_launched") is not False:
        fail(f"the fixture is not the statically derived start of {build}")
    source = EXTENSION.read_text(encoding="utf-8")
    adapter = (ROOT / "src" / "adapters" / build / "adapter.generated.hpp").read_text(encoding="utf-8")
    problem = guard_problem(source) or heap_problem(adapter, fixture)
    if problem:
        fail(problem)

    guard_line = next(line for line in source.splitlines(keepends=True) if GUARD in line)
    body = initialize_body(source)
    first_configure = re.search(r"\n[^\n]*smt::configure_\w+\([^\n]*\n", body).group(0)
    mutations = {
        "the guard removed": source.replace(GUARD, "return smt::ok;"),
        "the guard after MH_Initialize": source.replace(guard_line, "").replace(
            "if(MH_Initialize()!=MH_OK) return SMT_FAILED(smt::hook_error);",
            "if(MH_Initialize()!=MH_OK) return SMT_FAILED(smt::hook_error);\n" + guard_line),
        "the guard after the first configure call": source.replace(guard_line, "").replace(
            first_configure, first_configure + guard_line),
    }
    caught = 0
    for why, mutated in mutations.items():
        if mutated == source:
            fail(f"mutation not applied: {why}")
        if guard_problem(mutated) is None:
            fail(f"mutation not caught: {why}")
        caught += 1
    proved = int(fixture["runtime_heap"]["crt_heap"], 16)
    shifted = adapter.replace(f"{proved:#x},{{", f"{proved + 8:#x},{{")  # the global, before the instance routines
    if shifted == adapter or heap_problem(shifted, fixture) is None:
        fail("mutation not caught: the adapter's heap global off by eight")
    caught += 1
    print(f"loader start guard: runtime_not_started before every game call and hook; the adapter's heap global is the "
          f"proved {proved:#x}; {caught} of 4 mutations caught")


if __name__ == "__main__":
    main()
