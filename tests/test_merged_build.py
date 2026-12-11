"""The merged build: release defaults and the all-features hook check.

Usage: test_merged_build.py BUILD_DIRECTORY

- smt_settings writes, for 4.6.0, exactly the release defaults derived here from the manifest alone: every qualified
  feature named, every one on except the observers, and the injector-only write watch not named. The build folder's
  stellaris_mt.ini is that file, byte for byte. With --bench it turns on the features waiting for evidence and the
  subsystem clock too, as the whole-start test needs. Usage errors and unknown builds are refused.
- smt_inject accepts `defaults` in place of the mask and refuses a misspelling, and `defaults` with a watch choice.
- tools/hook_overlaps.py passes for both reviewed builds, with the release defaults and with every feature on, and
  reports the write watch's heap fence and mimalloc_heap as refused together.
- Mutations of a copied manifest are each caught: a second detour on a hooked routine, a code patch in a detour's
  prologue, two written ranges that overlap, a written range the check does not map, and a range written inside a
  routine that a later feature hashes again when it installs. Each such check's "reads beneath our patches" flag is
  its source's.
- FEATURES.md is current (tools/features_table.py).
"""
from __future__ import annotations

import copy
import ctypes
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import hook_overlaps  # noqa: E402

# Child processes never open a console window: started from a parent without a console (a hidden shell), each
# console program would get its own window on the screen. With a console, children share it as usual.
NO_WINDOW = (subprocess.CREATE_NO_WINDOW if sys.platform == 'win32' and not ctypes.windll.kernel32.GetConsoleWindow()
             else 0)

BUILDS = ["4_6_0_6b23d65a", "4_4_6_bc451c72"]
RELEASE = "4_6_0_6b23d65a"


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    sys.exit(1)


def check(ok: bool, message: str) -> None:
    if not ok:
        fail(message)


def manifest(build: str) -> dict:
    return json.loads((ROOT / "research" / "builds" / build / "manifest.json").read_text(encoding="utf-8"))


SPAM_GUARD_DEFAULTS = {"threshold": "64", "budget": "2", "every_days": "30", "detect": "on", "cut": "on"}
SCRIPT_WATCH_DEFAULTS = {"top": "10", "every_days": "30", "sampled": "0"}
FLEET_CEILING_DEFAULTS = {"naval_capacity": "4000"}


def parse_ini(text: str) -> dict[str, bool]:
    values, spam, watch, fleet, section = {}, {}, {}, {}, None
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith(";"):
            continue
        if line.startswith("["):
            check(line in ("[features]", "[spam_guard]", "[script_watch]", "[fleet_ceiling]"), f"unknown section {line}")
            section = line
            continue
        name, _, value = (part.strip() for part in line.partition("="))
        if section == "[spam_guard]":
            check(name in SPAM_GUARD_DEFAULTS and name not in spam, f"bad spam_guard line {line}")
            spam[name] = value
            continue
        if section == "[fleet_ceiling]":
            check(name in FLEET_CEILING_DEFAULTS and name not in fleet, f"bad fleet_ceiling line {line}")
            fleet[name] = value
            continue
        if section == "[script_watch]":
            check(name in SCRIPT_WATCH_DEFAULTS and name not in watch, f"bad script_watch line {line}")
            watch[name] = value
            continue
        check(section == "[features]", f"setting outside [features]: {line}")
        check(name not in values and value in ("on", "off"), f"bad line {line}")
        values[name] = value == "on"
    # The spam guard's numbers are written, at the release defaults, exactly when the guard is offered.
    check(spam == (SPAM_GUARD_DEFAULTS if "spam_guard" in values else {}), f"the [spam_guard] section: {spam}")
    # The script watch's numbers likewise, exactly when the watch is offered.
    check(watch == (SCRIPT_WATCH_DEFAULTS if "script_watch" in values else {}), f"the [script_watch] section: {watch}")
    # The fleet ceiling's naval capacity likewise, exactly when the ceiling is offered.
    check(fleet == (FLEET_CEILING_DEFAULTS if "fleet_ceiling" in values else {}), f"the [fleet_ceiling] section: {fleet}")
    return values


def main() -> int:
    out = Path(sys.argv[1]).resolve()
    settings, inject = out / "smt_settings.exe", out / "smt_inject.exe"
    cases = mutations = 0

    # Release defaults, derived from the manifest without the C++ tables.
    m = manifest(RELEASE)
    offered = {n for n, f in m["features"].items() if f.get("state") in hook_overlaps.QUALIFIED}
    # Developer tools and unvalidated features are not written while off; every other offered feature is written, on.
    expected_named = offered - hook_overlaps.INJECTOR_ONLY - hook_overlaps.OBSERVERS - hook_overlaps.EVIDENCE_GATED
    expected_on = expected_named
    written = subprocess.run([str(settings), RELEASE], capture_output=True, creationflags=NO_WINDOW)
    check(written.returncode == 0, f"smt_settings {RELEASE} exits 0, got {written.returncode}")
    values = parse_ini(written.stdout.decode("ascii"))
    check(set(values) == expected_named, f"named features differ: {sorted(set(values) ^ expected_named)}")
    check({n for n, on in values.items() if on} == expected_on, "the features on are the release defaults")
    check(not any(values[n] for n in hook_overlaps.OBSERVERS if n in values), "observers are off")
    # The words `smt_inject ... defaults` starts: the manifest's bits of the release set, in their words.
    words = [0, 0]
    for name in expected_on:
        words[m["features"][name].get("word", 1) - 1] |= m["features"][name]["bit"]
    mask = subprocess.run([str(settings), RELEASE, "--mask"], capture_output=True, text=True, creationflags=NO_WINDOW)
    check(mask.returncode == 0 and mask.stdout.strip() == f"{words[0]:#x},{words[1]:#x}",
          f"the release mask is the manifest's release set: {mask.stdout.strip()} vs {words[0]:#x},{words[1]:#x}")
    cases += 1
    check((out / "stellaris_mt.ini").read_bytes() == written.stdout, "the build folder's stellaris_mt.ini is the release file")
    cases += 4
    with tempfile.TemporaryDirectory() as scratch:
        target = Path(scratch) / "stellaris_mt.ini"
        check(subprocess.run([str(settings), RELEASE, str(target)], creationflags=NO_WINDOW).returncode == 0 and target.read_bytes() == written.stdout,
              "smt_settings writes the same file to a path")
        check(subprocess.run([str(settings), RELEASE, str(Path(scratch) / "missing" / "x.ini")],
                             capture_output=True, creationflags=NO_WINDOW).returncode == 4, "an unwritable path is exit 4")
        # --bench (the suite's whole-start test): the release defaults, the features waiting for evidence and the clock.
        bench = Path(scratch) / "bench.ini"
        check(subprocess.run([str(settings), RELEASE, str(bench), "--bench"], creationflags=NO_WINDOW).returncode == 0,
              "smt_settings --bench exits 0")
        bench_values = parse_ini(bench.read_text(encoding="ascii"))
        bench_on = expected_on | (offered & (hook_overlaps.EVIDENCE_GATED | hook_overlaps.PROFILE))
        check({n for n, on in bench_values.items() if on} == bench_on and set(bench_values) == bench_on,
              f"--bench turns on the release defaults, the features waiting for evidence and the clock: "
              f"{sorted({n for n, on in bench_values.items() if on} ^ bench_on)}")
        check(subprocess.run([str(settings), RELEASE, str(bench), "--every"], capture_output=True,
                             creationflags=NO_WINDOW).returncode == 2, "another option is a usage error")
        cases += 2
    check(subprocess.run([str(settings)], capture_output=True, creationflags=NO_WINDOW).returncode == 2, "no build id is a usage error")
    check(subprocess.run([str(settings), "9_9_9_deadbeef"], capture_output=True, creationflags=NO_WINDOW).returncode == 3, "an unknown build is exit 3")
    cases += 4

    # smt_inject parses `defaults`; this process is not Stellaris, so a parsed request ends at "unsupported executable".
    me = str(os.getpid())
    dll = str(out / "stellaris_mt.dll")
    check(subprocess.run([str(inject), me, dll, "defaults"], capture_output=True, creationflags=NO_WINDOW).returncode == 4, "`defaults` is parsed")
    check(subprocess.run([str(inject), me, dll, "defaults", "0"], capture_output=True, creationflags=NO_WINDOW).returncode == 4, "`defaults` with chunk 0")
    check(subprocess.run([str(inject), me, dll, "default"], capture_output=True, creationflags=NO_WINDOW).returncode == 2, "a misspelling is refused")
    check(subprocess.run([str(inject), me, dll, "defaults", "0", "research"], capture_output=True, creationflags=NO_WINDOW).returncode == 2,
          "`defaults` with a watch choice is refused (the write watch is not a default)")
    cases += 4

    # The hook check on both reviewed builds, both feature sets.
    for build in BUILDS:
        b = manifest(build)
        for everything in (False, True):
            result = hook_overlaps.check(b, hook_overlaps.feature_set(b, everything, None))
            check(not result["problems"], f"{build} {'all' if everything else 'defaults'}: {result['problems']}")
            cases += 1
    everything = hook_overlaps.check(m, hook_overlaps.feature_set(m, True, None))
    check(any({"mimalloc_heap", "country_write_watch"} <= set(r["features"]) for r in everything["refused_pairs"]),
          "the write watch's heap fence and mimalloc_heap are reported as refused together")
    defaults = hook_overlaps.check(m, hook_overlaps.feature_set(m, False, None))
    check(not defaults["refused_pairs"], "no refused pair among the release defaults")
    check(any(n.startswith("code_patches") and "ai_war_plan_check" in n for n in defaults["stacked_writes"]),
          "the war distance patch is listed inside the war score detour")
    cases += 3

    # Mutations are checked with what a player runs: the release defaults. (Every feature at once would bring in the
    # injector-only write watch, whose heap fence the check reports as a refused pair instead.)
    def mutated(edit) -> list[str]:
        copy_of = copy.deepcopy(m)
        edit(copy_of)
        return hook_overlaps.check(copy_of, hook_overlaps.feature_set(copy_of, False, None))["problems"]

    def caught(problems: list[str], word: str, what: str) -> None:
        nonlocal mutations
        check(any(word in p for p in problems), f"mutation not caught: {what} ({problems})")
        mutations += 1

    caught(mutated(lambda x: x["fleet_power_cache"]["power"].update(rva=x["weekly_ai"]["planner"]["rva"])),
           "double detour", "a second detour on the weekly AI planner")
    war = next(i for i, p in enumerate(m["code_patches"]) if p["feature"] == "ai_war_distance")
    caught(mutated(lambda x: x["code_patches"][war].update(site=hex(int(x["ai_mid_fixes"]["war_plan"]["score"]["rva"], 16) + 2))),
           "prologue", "the war distance patch moved into the war score detour's prologue")
    caught(mutated(lambda x: x["ai_build_plan"]["skip"].update(site=hex(int(x["ai_build_plan"]["keep"]["site"], 16) + 1))),
           "overlap", "the build plan's two runs overlapping")
    caught(mutated(lambda x: x["render_cap"].update(new_patch={"site": "0x2ee500", "original": "9090"})),
           "does not map", "a written range the check does not map")
    caught(mutated(lambda x: x["galaxy_offscreen_skip"]["run"].update(
               site=hex(int(x["render_cap"]["micro_update"]["rva"], 16) + 0x40))),
           "subsystem clock", "a run moved into the micro update, which the clock checks, without the clock's test")
    # A run moved into a square root's routine, which isqrt_exact hashes again when it installs, after the runs are
    # written: harmless while that check reads beneath our patches, caught the moment it does not.
    square_root = m["isqrt_exact"]["sites"][0]["routine"]
    moved = lambda x: x["galaxy_offscreen_skip"]["run"].update(site=hex(int(square_root["rva"], 16) + 0x20))  # noqa: E731
    check(not any("hashes that routine again" in p for p in mutated(moved)),
          "a run inside a square root's routine is allowed while isqrt_exact checks beneath our patches")
    saved = list(hook_overlaps.RECHECKED_AT_INSTALL)
    hook_overlaps.RECHECKED_AT_INSTALL[:] = [(f, p, b and f != "isqrt_exact") for f, p, b in saved]
    try:
        caught(mutated(moved), "hashes that routine again",
               "a run moved into a square root's routine, with isqrt_exact's check not beneath our patches")
    finally:
        hook_overlaps.RECHECKED_AT_INSTALL[:] = saved

    # The fault the game showed: strike_angle_wrap's check, when it did not read beneath our patches, met isqrt_exact's
    # jump inside its body (every feature on, so both are).
    saved = list(hook_overlaps.RECHECKED_AT_INSTALL)
    hook_overlaps.RECHECKED_AT_INSTALL[:] = [(f, p, b and f != "strike_angle_wrap") for f, p, b in saved]
    try:
        caught(hook_overlaps.check(m, hook_overlaps.feature_set(m, True, None))["problems"], "hashes that routine again",
               "the angle wrap's body check without our patches beneath, beside the square root's jump in that body")
    finally:
        hook_overlaps.RECHECKED_AT_INSTALL[:] = saved

    # Each install-time check's flag is its source's: a check that reads beneath our patches calls the reader.
    for checker, _, beneath in hook_overlaps.RECHECKED_AT_INSTALL:
        source = (ROOT / "src" / f"{checker}.cpp").read_text(encoding="utf-8")
        check(("reviewed_beneath_our_patches" in source) == beneath,
              f"{checker}: RECHECKED_AT_INSTALL says beneath={beneath}, its source says otherwise")
        cases += 1

    # FEATURES.md is what tools/features_table.py writes from the manifests, smt_api.hpp and test.ps1.
    import features_table  # noqa: E402
    check((ROOT / "FEATURES.md").read_text(encoding="utf-8") == features_table.render(),
          "FEATURES.md is stale: run tools/features_table.py")
    cases += 1

    print(f"merged build: {cases} checks, {mutations} mutations caught")
    return 0


if __name__ == "__main__":
    sys.exit(main())
