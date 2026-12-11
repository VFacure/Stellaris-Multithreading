"""Writes FEATURES.md: every feature with a plain summary, whether the release runs it, its development default and
its recorded test group.

Usage: features_table.py [--check]
  default: write FEATURES.md at the project root
  --check: exit 1 when FEATURES.md is not what this script would write (tests/test_merged_build.py runs it)

Sources, so the table cannot drift from the code:
- features, states and the stable set: the reviewed manifests in research/builds/;
- the summary: SUMMARIES below, in plain words for modders; a feature missing there falls back to the first sentence
  of the comment above its enumerator in src/smt_api.hpp (else the manifest note);
- defaults: release_defaults.hpp's rule, which tools/hook_overlaps.py mirrors (diagnostics, the write watch and the
  opt-in features off);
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
from hook_overlaps import EVIDENCE_GATED, INJECTOR_ONLY, OBSERVERS, QUALIFIED  # noqa: E402

BUILDS = ["4_6_0_6b23d65a", "4_4_6_bc451c72"]
# Features whose recorded test names another feature of the same group.
SIBLING_TESTS = {
    "strike_craft_skip": "strike_craft_speed_test",
    "offload_lean": "offload_test",
    "byte_compare": "kernels_test", "fleet_parallel_grain": "code_patch_test", "ai_survey_monthly": "ai_code_patches_test",
    "ai_ship_regen_weekly": "ship_daily_test", "cursor_eta_throttle": "path_cache_test", "path_keep_days": "path_cache_test", "route_line_throttle": "path_cache_test",
    "ai_construction_ships": "ai_mid_fixes_test",
    "ai_boss_threat_floor": "ai_mid_fixes_test", "ai_opportunist_wars": "ai_mid_fixes_test",
    "ai_war_plan_check": "ai_mid_fixes_test", "ai_build_plan_skip": "ai_build_plan_test",
}
# Tests that cover a feature beside its own group.
EXTRA_TESTS = {"ai_war_plan_check": ["ai_code_patches_test"],
               "ai_war_distance": ["ai_code_patches_test"]}

# One plain sentence per feature, for players and modders. No pipe characters: they would break the table.
SUMMARIES = {
    "country_write_watch": "Logs every write to another empire while one empire's daily update runs. A diagnostic.",
    "byte_compare": "Faster byte comparison, same results.",
    "string_equal": "Faster equality check for strings of 16 to 128 bytes, same results.",
    "economic_batch": "Runs the economy's parallel pass through a wrapper that can limit its chunk size; by default it keeps the engine's.",
    "task_context": "Reads each thread's task context directly instead of through the engine's lookup.",
    "task_trace": "Times the engine's parallel passes for profiling. Changes nothing in the game.",
    "modifier_scratch": "A faster path for a common modifier lookup; anything it can't answer goes to the engine.",
    "resource_scale": "The engine's resource scaling math, rewritten with the same results.",
    "define_tuning": "Raises TRIGGERED_MODIFIER_UPDATE_DELAY (5 to 10), AUTOMATE_FLEET_SEARCH_COOLDOWN_DAYS (30 to 60) and DEFAULT_CHANGE_JOB_THRESHOLD (1.05 to 1.10) in memory, unless a mod already changed them.",
    "fleet_trace": "Times the fleet and ship work on worker threads. Changes nothing in the game.",
    "weekly_ai": "AI empires plan once a week, on their own weekday. Players, and AI empires fighting a war, plan daily.",
    "fleet_parallel_grain": "Ship updates are split one fleet per chunk, so a few huge fleets don't leave threads idle.",
    "combat_no_copy": "Ships in combat read their fleet's combat list in place instead of copying it.",
    "render_cap": "At most 10 frames a second while the game runs; every frame while paused.",
    "weekly_jobs": "AI colonies reshuffle jobs on their owner's weekday instead of daily.",
    "research_cadence": "AI empires at peace update their research speed once a week; players and empires at war, every time.",
    "combat_skip_empty": "Fleets out of combat no longer get an empty entry in the combat map every tick.",
    "fleet_power_cache": "Fleet power shown in the UI is reused for up to a second. The AI and the simulation always compute it.",
    "mega_afford_cache": "An AI looking for a megastructure site checks what it can afford once per type, not once per system.",
    "save_fast_writer": "Save text goes straight into the save buffer when that's all the engine would do anyway.",
    "tick_batch": "At the fastest speed, a game day takes 2 frames instead of 5.",
    "fleet_upgrade_cache": "The fleet upgrade button's cost and \"can afford\" check are reused for up to a second while you don't click or type.",
    "fleet_reinforce_throttle": "With the fleet manager open, its reinforcement pass runs at most once a second.",
    "save_fast_format": "Numbers in saves are written by plain integer code instead of printf, after a check at start-up that both agree.",
    "tooltip_cache": "A tooltip is rebuilt only when the mouse moves, a key or button changes, the day changes or 250 ms pass.",
    "modifier_cascade_gate": "When a country's modifiers are rebuilt, its planets, pops and ships are refreshed only if something changed.",
    "cursor_path_cache": "\"Can the selected fleets move there\" for the cursor and map hover is reused for up to half a second.",
    "mimalloc_heap": "The game's memory allocations go through mimalloc.",
    "colony_monthly_batch": "A colony's modifiers are settled once at the end of its monthly update, not after every pop change.",
    "ai_war_distance": "The AI's war score applies the distance penalty only to jumps beyond WAR_DECLARATION_MALUS_DISTANCE, as the define intends.",
    "ai_survey_monthly": "The AI forgets the systems its science ships couldn't survey every month, not once a year.",
    "ship_exp_idle": "Ships out of combat skip the daily experience update; they can't gain any then.",
    "ai_ship_regen_weekly": "Full-strength AI ships at peace recompute their repair rates once a week instead of daily.",
    "modifier_coalesce": "An AI country's modifiers are rebuilt at most once a game day; its planets and ships are at most a day behind.",
    "flag_simd": "Flag checks scan the flag list eight entries at a time.",
    "ai_weight_cache": "During one AI update, each scripted weight is scored once per subject.",
    "logistics_class_cache": "The fleet upkeep pass remembers each pair of owners' logistics answer for the rest of the pass.",
    "path_day_cache": "AI fleets' repeated path requests are answered from a cache for the day, reset when hyperlanes or borders change. Player fleets always compute.",
    "cursor_eta_throttle": "The cursor's travel-time path is kept for 250 ms instead of searched again every frame.",
    "ai_unmet_monthly": "AI empires that haven't met a player plan once a month instead of once a week.",
    "rule_cache": "During one AI update, each game rule is checked once per scope.",
    "ai_colony_ships": "A colony ship idle for 180 days no longer stops the AI building another.",
    "ai_construction_ships": "An idle construction ship looks farther for work after 60 days, and farther still after 120.",
    "ai_boss_threat_floor": "A hostile boss counts as at least its real fleet power when the AI weighs threats.",
    "ai_opportunist_wars": "An opportunist AI weighing a war counts the enemies its target is already fighting.",
    "ai_war_plan_check": "A war the game's rules forbid scores 0 in the AI's war plans, and a stopped preparation makes the AI re-plan.",
    "ai_build_plan_keep": "The AI's monthly build plan lasts the month; items it can't build yet wait instead of being thrown away.",
    "ai_build_plan_skip": "The AI's weekly build pass skips an item it can't order instead of stopping there.",
    "numeric_resource_amount": "Resource amounts no longer overflow above 2,147,483,647.",
    "pulse_spread": "AI empires' monthly and yearly pulses fire on their own day instead of all on the first.",
    "ai_threat_day_cache": "The AI's system threat sums are kept for a day. Players and the hostile_military_power trigger always compute.",
    "galaxy_offscreen_skip": "Systems off the screen in the galaxy view aren't prepared or updated until they come back into view.",
    "scripted_trigger_cache": "During one AI update, a scripted trigger asked again for the same scope reuses its answer.",
    "ai_decisions_weekly": "AI empires weigh their decisions only on their planning days, at war too.",
    "path_keep_days": "AI fleet paths are kept across days until something they depend on changes.",
    "save_split": "Saves are written on several threads, byte for byte the same. The first save of each session is checked both ways.",
    "phase_clock": "Times each part of the game day for benchmarks. Changes nothing in the game.",
    "route_line_throttle": "The route lines of your selected fleets are kept for 250 ms instead of recomputed every frame.",
    "freed_block_guard": "Watches freed memory to catch the code that writes to it. A diagnostic.",
    "spam_guard": "Cuts engine work that repeats without getting anywhere, such as a spinning ethics repair, down to a few tries a day.",
    "script_watch": "Logs which events cost the most script time, and the mod behind each.",
    "fleet_ceiling": "No country can start a new warship once it uses 4,000 naval capacity. Built ships stay, and event fleets still spawn.",
    "fleet_hibernate": "Idle AI ships (at peace or away from any front, no orders, full strength) update on their empire's weekday instead of daily.",
    "map_end_guard": "Crash guard: puts back a broken end marker in the engine's id sets before they're walked.",
    "isqrt_exact": "Integer square roots in ship movement use the CPU's square root instruction, same results.",
    "asset_read_ahead": "Textures the game loaded in earlier sessions are read into memory in the background at start, to cut stutter.",
    "modifier_scan": "Modifier lookups check four modifiers at a time, same results.",
    "resource_table_memo": "Ship upkeep steps reuse their result when every input repeats.",
    "war_front_cadence": "AI empires at war stay on the daily rhythm only while the war actually reaches them.",
    "strike_craft_speed": "Strike craft top speeds are worked out on worker threads before the main loop needs them.",
    "planet_icon_resources": "The system view's planet icon resource tables are worked out on worker threads.",
    "ship_step_skip": "Ships out of combat with no hangar skip a per-tick step that does nothing for them.",
    "aura_apply_skip": "Fleets whose auras didn't change skip the aura update.",
    "engine_task_threads": "The engine's parallel passes use all hardware threads, not only physical cores.",
    "strike_craft_skip": "Strike craft with nothing to do skip their update.",
    "pass_grain": "The engine's parallel passes hand out work in smaller pieces, so threads finish closer together.",
    "fleet_prefetch": "Two fleet loops in each tick ask for memory a few fleets ahead.",
    "component_weights": "The ship designer's component weights are worked out on worker threads.",
    "tech_scan": "When an empire draws new research options, each tech's checks run on worker threads.",
    "hangar_refill": "Carriers out of combat refill their hangars on worker threads.",
    "offload_lean": "Worker threads write their results in place, so the main thread does less to collect them.",
    "strike_angle_wrap": "Strike craft turn angles are wrapped with one multiplication instead of a loop, same results.",
    "micro_prefetch": "The fleet engagement loop and two ship loops ask for memory a few items ahead.",
    "fixed_sine": "The engine's sine and cosine without slow 64-bit divisions, same results.",
    "combat_map_lean": "Fleets out of combat skip the combat map lookup, and fleets in combat read it without a copy.",
    "daily_ship_prefetch": "The daily ship update asks for memory a few ships ahead.",
    "mega_scores": "The AI's megastructure site search scores its systems on worker threads.",
    "strike_craft_prefetch": "The strike craft loop asks for memory a few craft ahead.",
}
# Features re-implemented from other projects (CREDITS.md).
FROM_PERF = {"save_fast_writer", "save_fast_format", "modifier_cascade_gate", "colony_monthly_batch", "flag_simd",
             "ai_weight_cache", "rule_cache", "fleet_power_cache", "fleet_upgrade_cache", "fleet_reinforce_throttle",
             "tooltip_cache", "cursor_path_cache", "fleet_parallel_grain", "combat_no_copy", "render_cap"}
FROM_ENGINE_FIXES = {"combat_skip_empty", "mimalloc_heap", "ai_war_distance", "ai_survey_monthly", "ai_colony_ships",
                     "ai_construction_ships", "ai_boss_threat_floor", "ai_opportunist_wars", "ai_war_plan_check",
                     "ai_build_plan_keep", "ai_build_plan_skip", "numeric_resource_amount", "mega_afford_cache",
                     "tick_batch"}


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


def summary(name: str, notes: dict[str, str], feature: dict) -> str:
    text = SUMMARIES.get(name) or first_sentence(notes.get(name) or feature.get("note", ""))
    text = text[:1].upper() + text[1:]
    if name in FROM_PERF:
        text += " From stellaris-perf."
    elif name in FROM_ENGINE_FIXES:
        text += " From stellaris-engine-fixes."
    return text.replace("|", "/")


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
        default = ("off (diagnostic, injector only)" if name in INJECTOR_ONLY else "off (diagnostic)" if name in OBSERVERS else
                   "off (opt-in)" if name in EVIDENCE_GATED else "on") \
            if offered else "not offered"
        exe = tagged.get(name) or SIBLING_TESTS.get(name)
        if not exe or exe not in names:
            missing.append(name)
            continue
        groups = [exe] + EXTRA_TESTS.get(name, [])
        stable = "yes" if name in release.get("stable", {}).get("features", []) else "no"
        rows.append((word, value, f"| `{name}` | {summary(name, notes, feature)} | {stable} | {default} | "
                     f"{', '.join(f'`{g}`' for g in groups)} |"))
    if missing:
        raise SystemExit(f"no recorded test group for: {', '.join(missing)}")
    rows.sort()
    on = sum(1 for _, _, r in rows if "| on |" in r)
    stable_count = sum(1 for _, _, r in rows if "| yes |" in r)
    stable_set = set(release.get("stable", {}).get("features", []))
    opt_in = ("are in the release but start off in development builds" if EVIDENCE_GATED <= stable_set
              else "start off in development builds")
    lines = [
        "# Features",
        "",
        "Every feature in the mod, what it does, and the test that covers it.",
        "",
        f"Stable says whether the release runs the feature. The release runs all {stable_count} of those together, or",
        "none of them, and has no settings file. Development builds can turn features on and off in `stellaris_mt.ini`;",
        f"Dev default is how they start there ({on} are on). Opt-in features {opt_in}.",
        "Diagnostics only measure or log.",
        "",
        "This file is generated by `tools/features_table.py` from the build manifests and the recorded tests in",
        f"`tools/test.ps1`. Stable and Dev default are read from the {release['game_label']} manifest. Don't edit",
        "this file by hand: `tests/test_merged_build.py` fails while it's out of date. Dev default comes from",
        "`release_features()` in `src/release_defaults.hpp`, and `tools/hook_overlaps.py` checks that every feature",
        "installs alongside every other.",
        "",
        "| Feature | What it does | Stable | Dev default | Test |",
        "|---|---|---|---|---|",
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
