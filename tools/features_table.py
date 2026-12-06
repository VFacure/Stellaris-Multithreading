"""Writes FEATURES.md: every feature bit with its word, default, owner, state and recorded test group (I2).

Usage: features_table.py [--check]
  default: write FEATURES.md at the project root
  --check: exit 1 when FEATURES.md is not what this script would write (tests/test_merged_build.py runs it)

Sources, so the table cannot drift from the code:
- bits, words and states: the reviewed manifests in research/builds/;
- the one-line summary: the comment above each enumerator in src/smt_api.hpp (else the manifest note);
- defaults: release_defaults.hpp's rule, which tools/hook_overlaps.py mirrors (observers and the write watch off);
- owners: the work lane that built each bit range (features 1-64 are the original work, reviewed in V1);
- test groups: the recorded tests of tools/test.ps1 that name the feature, or SIBLING_TESTS for a feature that shares
  its group with another. A feature with no group fails the script.
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from hook_overlaps import EVIDENCE_GATED, INJECTOR_ONLY, OBSERVERS, QUALIFIED, RELEASE_OFF  # noqa: E402

BUILDS = ["4_6_0_6b23d65a", "4_4_6_bc451c72"]
# Features whose recorded test names another feature of the same group.
SIBLING_TESTS = {
    "strike_craft_skip": "strike_craft_speed_test",
    "offload_lean": "offload_test",
    "pool_wake_tree": "parallel_pool_test",
    "byte_compare": "kernels_test", "fleet_parallel_grain": "code_patch_test", "ai_survey_monthly": "ai_code_patches_test",
    "ai_ship_regen_weekly": "ship_daily_test", "lod_cold_regions": "fleet_hibernate_test", "cursor_eta_throttle": "path_cache_test", "path_keep_days": "path_cache_test", "route_line_throttle": "path_cache_test",
    "ai_construction_ships": "ai_mid_fixes_test",
    "ai_boss_threat_floor": "ai_mid_fixes_test", "ai_opportunist_wars": "ai_mid_fixes_test",
    "ai_war_plan_check": "ai_mid_fixes_test", "ai_build_plan_skip": "ai_build_plan_test",
    "piece_research": "country_pieces_test", "piece_projects": "country_pieces_test", "piece_detection": "country_pieces_test",
    "ships_monthly": "ships_monthly_test",
}
# The original features share the enum's header comment, so their summaries are written here.
ORIGINAL_SUMMARIES = {
    "byte_compare": "The engine's byte comparator served by a vectorized kernel with the same results.",
    "string_equal": "The engine's string equality served by an equality kernel for 16 to 128 bytes (V1: 11 to 41 % faster).",
    "economic_batch": "The economic container parallel-for runs through a wrapper that can cap its chunk; chunk 0 keeps the engine's size.",
    "task_context": "The per-thread task context lookup reads its two TLS fields directly and leaves initialization to the engine.",
    "task_trace": "Timing spans of the engine's parallel passes for the profiling kit; observes only.",
    "modifier_scratch": "The modifier scratch getter answers hits from its inline slots and leaves misses to the engine.",
    "resource_scale": "The engine's fixed-point resource scaling, re-implemented with the same results.",
}
# Tests that cover a feature beside its own group.
EXTRA_TESTS = {"research_split": ["research_split_test"], "ai_war_plan_check": ["ai_code_patches_test"],
               "ai_war_distance": ["ai_code_patches_test"]}


# Features that took a bit outside their lane's range, once the ranges were no longer binding (smt_api.hpp).
OWNERS = {"fixed_sine": "lane 3", "inline_id_scan": "lane 3", "strike_target_lists": "lane 3"}


def owner(word: int, value: int, name: str = "") -> str:
    if name in OWNERS:
        return OWNERS[name]
    bit = value.bit_length() - 1
    if word == 2:
        return "lane 1" if bit <= 20 else "lane 2" if bit <= 41 else "lane 3"
    if value <= 64:
        return "original (V1 review)"
    if 128 <= value <= 1024 or 19 <= bit <= 22 or 32 <= bit <= 39:
        return "lane 1"
    if 2048 <= value <= 16384 or 23 <= bit <= 26 or 40 <= bit <= 47:
        return "lane 2"
    return "lane 3"


def summaries() -> dict[str, str]:
    """The comment block right above each enumerator of smt_api.hpp, first sentence."""
    text = (ROOT / "src" / "smt_api.hpp").read_text(encoding="utf-8")
    found, block = {}, []
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("//"):
            block.append(stripped[2:].strip())
            continue
        names = re.findall(r"\b([a-z][a-z0-9_]*)\s*=\s*(?:1ull\s*<<|\d)", stripped)
        for name in names:
            sentence = " ".join(block)
            sentence = re.sub(r"^(Astra)[^.]*?(\([^)]*\))?\.\s*", "", sentence)
            found.setdefault(name, sentence)
        block = []
    return found


def first_sentence(text: str) -> str:
    text = re.sub(r"\s+", " ", text).strip()
    cut = re.search(r"(?<=[a-z0-9)])\. ", text)
    text = text[: cut.start() + 1] if cut else text
    return text if len(text) <= 180 else text[:177].rstrip() + "..."


def recorded_tests() -> tuple[dict[str, str], dict[str, str]]:
    text = (ROOT / "tools" / "test.ps1").read_text(encoding="utf-8")
    by_feature, names = {}, {}
    for name, exe, feature in re.findall(r"Invoke-RecordedTest '([^']*)' \"[^\"]*?([A-Za-z_]+)\.exe\" @\([^)]*\)(?: '([a-z_0-9]*)')?", text):
        names.setdefault(exe, name)
        if feature:
            by_feature.setdefault(feature, exe)
    return by_feature, names


def render() -> str:
    manifests = {b: json.loads((ROOT / "research" / "builds" / b / "manifest.json").read_text(encoding="utf-8")) for b in BUILDS}
    release = manifests[BUILDS[0]]
    tagged, names = recorded_tests()
    notes = summaries()
    rows, missing = [], []
    for name, feature in release["features"].items():
        word, value = feature.get("word", 1), feature["bit"]
        offered = feature.get("state") in QUALIFIED
        default = ("off (injector only)" if name in INJECTOR_ONLY else "off (observer)" if name in OBSERVERS else
                   "off (waits for the A3 sitting)" if name in EVIDENCE_GATED else
                   "off (release default)" if name in RELEASE_OFF else "on") \
            if offered else "not offered"
        exe = tagged.get(name) or SIBLING_TESTS.get(name)
        if not exe or exe not in names:
            missing.append(name)
            continue
        groups = [exe] + EXTRA_TESTS.get(name, [])
        old = manifests[BUILDS[1]]["features"].get(name, {}).get("state", "absent")
        summary = ORIGINAL_SUMMARIES.get(name) or first_sentence(notes.get(name) or feature.get("note", ""))
        summary = summary[:1].upper() + summary[1:]
        stable = "yes" if name in release.get("stable", {}).get("features", []) else "no"
        rows.append((word, value, f"| `{name}` | {word} | {value.bit_length() - 1} | {default} | {owner(word, value, name)} | "
                     f"{feature.get('state')} | {old} | {', '.join(f'`{g}`' for g in groups)} | {summary} | {stable} |"))
    if missing:
        raise SystemExit(f"no recorded test group for: {', '.join(missing)}")
    rows.sort()
    on = sum(1 for _, _, r in rows if "| on |" in r)
    lines = [
        "# Features",
        "",
        "Every feature bit of the DLL, generated by `tools/features_table.py` from the reviewed manifests, `src/smt_api.hpp`",
        "and `tools/test.ps1`. Do not edit it by hand: run the script, and `tests/test_merged_build.py` fails while this file",
        "is stale.",
        "",
        "**The release defaults** are one function, `release_features()` in `src/release_defaults.hpp`: every feature the",
        "running build offers, except the observers (`task_trace`, `fleet_trace`), which only time spans, and the",
        "injector-only `country_write_watch`, a diagnostic, and the evidence-gated features (default `off (waits for the",
        "A3 sitting)` below), each of which waits for the sitting to read clean for it, and the release-off features",
        "(default `off (release default)`): the 1.4 release turns them off and keeps them in the settings file. The",
        "settings file lists the observers and the evidence-gated features only when one is on. `tools/build.ps1` writes",
        "them into the build folder's `stellaris_mt.ini` with `smt_settings.exe`, which the loader reads, and",
        "`smt_inject PID DLL defaults` starts the same set. `tools/hook_overlaps.py` checks that all of them, and every",
        "feature at once, install without a double detour or an overlapping write.",
        "",
        f"On 4.6.0 ({BUILDS[0]}) {on} features start by default. Word 1 is `Feature`, word 2 `Feature2` (`smt_api.hpp`); the",
        "bit is the power of two inside its word. The lane column names the work lane that built the feature. The test group is the recorded test of",
        "`tools/test.ps1` that covers the feature; the merged-build test (`test_merged_build.py`) covers all of them together.",
        "",
        "**The stable set** is the manifest's `stable` list for each build: the features a stable release starts, all of them",
        "or none, with no settings file (`SMT_InitializeStable`; docs/DIRECTION.md, All or nothing). The last column says",
        "whether a feature is in it on 4.6.0.",
        "",
        "| Feature | Word | Bit | Default | Lane | 4.6.0 | 4.4.6 | Test group | What it does | Stable |",
        "|---|---|---|---|---|---|---|---|---|---|",
        *[r for _, _, r in rows],
        "",
    ]
    return "\n".join(lines)


def main() -> int:
    text = render()
    target = ROOT / "FEATURES.md"
    if "--check" in sys.argv[1:]:
        current = target.read_text(encoding="utf-8") if target.exists() else ""
        if current != text:
            print("FEATURES.md is stale: run tools/features_table.py", file=sys.stderr)
            return 1
        print("FEATURES.md is current")
        return 0
    target.write_text(text, encoding="utf-8", newline="\n")
    print(f"wrote {target}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
