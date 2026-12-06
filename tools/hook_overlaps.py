"""Hook-order and double-detour check for the merged build.

Every routine the DLL detours with MinHook and every byte range it writes in place (code patches, mid-routine runs, call
redirects, live patches) is listed below as `extension.cpp` installs it, and resolved against a build's reviewed
manifest. With a feature set chosen (the release defaults, or every feature the build offers), the check fails when:

- two different hook entries resolve to the same routine (MinHook would refuse the second, and SMT_Initialize would
  return hook_error), unless the DLL refuses that pair itself or one hook serves both features;
- a written byte range overlaps another written range;
- a written byte range overlaps the first 16 bytes of a detoured routine (MinHook copies those into its trampoline, so
  a patch there would be lost or would corrupt the trampoline);
- a written byte range lies inside a routine the subsystem clock checks, for a feature the clock's install test does
  not write (CLOCK_COVERED).

A routine that one entry serves for several features (the research modifier, the node rebuild, the path request, the
economic pass with the task trace, the colony flush with the task trace) is one entry with a feature tuple, as in the
code. Pairs the DLL refuses together are in REFUSED, with the line that refuses them. A manifest section that holds a
written range this table does not map fails the check, so a new feature cannot slip past it.

Usage: hook_overlaps.py MANIFEST [--all] [--features LIST] [--json]
  default: the release defaults (every offered feature but the observers and the injector-only write watch)
  --all:   every feature the build offers, observers and the write watch included (pairs the DLL refuses are reported
           as refused, not as clashes)
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

QUALIFIED = {"contract reviewed", "standalone passed", "runtime passed", "performance accepted"}
# feature_names.hpp: observer_features and injector_only_features stay off by default.
OBSERVERS = {"task_trace", "fleet_trace", "freed_block_guard", "combat_capture", "phase_clock"}
INJECTOR_ONLY = {"country_write_watch"}
# Off by default until the A3 sitting reads clean for each (feature_names.hpp, evidence_gated_features).
EVIDENCE_GATED = {"strike_angle_wrap", "fixed_sine", "piece_research", "piece_detection", "ships_monthly", "lod_cold_regions", "planet_icon_resources", "ship_step_skip", "aura_apply_skip", "offload_lean", "ai_item_order", "mega_scores", "component_weights", "tech_scan", "hangar_refill", "micro_prefetch", "combat_map_lean", "daily_ship_prefetch", "pool_wake_tree", "strike_craft_prefetch", "modifier_mark_once", "fleet_loop5_prefetch"}
# Off in a fresh install by the 1.4 release decision (feature_names.hpp, release_off_features).
RELEASE_OFF = {"piece_projects", "research_split", "piece_diplomacy"}
# What profile_only starts (feature_names.hpp, profile_features): the measurement alone. With nothing else on, the race
# guards stay out too (extension.cpp, `behaviour`).
PROFILE: set[str] = {"phase_clock"}
PROLOGUE = 16  # MinHook relocates up to the first instructions covering 5 bytes; 16 bounds any x64 prologue it copies.

# The features that listen to the game epoch (extension.cpp's epoch_listeners; src/game_epoch.hpp).
EPOCH_LISTENERS = ("modifier_coalesce", "ai_colony_ships", "ai_construction_ships", "research_cadence", "ai_threat_day_cache",
                   "research_split", "piece_research", "piece_projects", "piece_diplomacy", "piece_detection", "ships_monthly",
                   "spam_guard", "fleet_ceiling")

# (features that install it, manifest path of the routine). One entry per MH_CreateHook in extension.cpp and the
# modules it calls (fleet_trace.cpp queue_fleet_trace_hooks). `*` expands a list.
PIECES = ("piece_research", "piece_projects", "piece_diplomacy", "piece_detection")
HOOKS: list[tuple[tuple[str, ...], str]] = [
    (("byte_compare",), "routines.byte_compare"),
    (("string_equal",), "routines.string_equal"),
    (("economic_batch", "task_trace"), "routines.economic_container_pass"),
    (("task_context",), "routines.task_context_getter"),
    (("modifier_scratch",), "routines.modifier_scratch_getter"),
    (("resource_scale",), "routines.resource_scale"),
    # The trace targets. Target 0 is the economic pass above and target 6 the colony batch's flush below: one hook each
    # (SAME_HOOK).
    (("task_trace",), "trace.targets[*]"),
    (("define_tuning",), "defines.readers.int32"), (("define_tuning",), "defines.readers.fixed64"),
    (("weekly_jobs",), "weekly_jobs.daily_jobs"),
    (("weekly_ai",), "weekly_ai.planner"),
    (("tick_batch",), "tick_batch.check_tick"),
    # The spam guard: each guarded operation's entry and its per-pass routine.
    (("fleet_ceiling",), "fleet_ceiling.queue_add_routine"),
    (("script_watch",), "script_watch.event_trigger"), (("script_watch",), "script_watch.event_run"),
    (("map_end_guard",), "map_end_guard.merge_task"),
    (("asset_read_ahead",), "asset_read_ahead.texture_load"),
    (("combat_capture",), "combat_capture.step"),
    (("resource_table_memo",), "resource_table_memo.upkeep_step"), (("resource_table_memo",), "resource_table_memo.second_step"),
    (("modifier_scan",), "modifier_scan.general"),
    (("modifier_scan",), "modifier_scan.paired"),
    (("spam_guard",), "spam_guard.ethics_repair.entry"), (("spam_guard",), "spam_guard.ethics_repair.pass_routine"),
    (("mimalloc_heap",), "mimalloc_heap.malloc_base"), (("mimalloc_heap",), "mimalloc_heap.calloc_base"),
    (("mimalloc_heap",), "mimalloc_heap.realloc_base"), (("mimalloc_heap",), "mimalloc_heap.free_base"),
    (("mimalloc_heap",), "mimalloc_heap.msize_base"),
    # The engine race guards (trigger instance lock, modifier links): installed whenever the build offers them,
    # whichever heap the game uses, with any feature but the measurement (`heap_guards`).
    (("heap_guards",), "mimalloc_heap.instance_build"), (("heap_guards",), "mimalloc_heap.instance_release"),
    (("heap_guards",), "mimalloc_heap.value_release"),
    (("mega_afford_cache",), "mega_afford_cache.can_afford"), (("mega_afford_cache",), "mega_afford_cache.find_best"),
    (("combat_skip_empty",), "combat_skip_empty.insert"),
    (("research_cadence", "research_split"), "research_cadence.modifier"),
    # The research daily update: research_split's hook, which also serves piece_research when both are on (one hook);
    # piece_research alone hooks it through the piece entry. Either way one MinHook hook.
    (("research_split", "piece_research"), "research_cadence.daily_update"),
    (("render_cap",), "render_cap.render_frame"), (("render_cap",), "render_cap.micro_update"),
    (("fleet_power_cache",), "fleet_power_cache.power"),
    (("fleet_upgrade_cache",), "fleet_upgrade_cache.afford"),
    (("cursor_path_cache",), "cursor_path_cache.can_move"),
    (("ai_construction_ships",), "ai_mid_fixes.construction.build_station"),
    (("ai_war_plan_check",), "ai_mid_fixes.war_plan.score"),
    (("ai_threat_day_cache",), "ai_threat_day_cache.threat"),
    (("pulse_spread",), "pulse_spread.runner"), (("pulse_spread",), "pulse_spread.daily_callee"),
    (("ai_build_plan_keep",), "ai_build_plan.walk"),
    (("galaxy_offscreen_skip",), "galaxy_offscreen_skip.prepare"),
    (("ship_exp_idle",), "ship_daily.experience"),
    (("ai_ship_regen_weekly",), "ship_daily.regen"),
    (("fleet_hibernate",), "fleet_hibernate.update"),
    (("fleet_hibernate",), "fleet_hibernate.repair"),
    (("logistics_class_cache",), "logistics_class_cache.class_routine"),
    (("logistics_class_cache",), "logistics_class_cache.driver"),
    (("path_day_cache", "cursor_eta_throttle", "route_line_throttle"), "path_cache.request"),
    (("path_day_cache",), "path_cache.builder"), (("path_day_cache",), "path_cache.owner_changed"),
    # path_keep_days (with path_day_cache): the three rebuilders, the storm writers, the load fixup, the live routines.
    (("path_keep_days",), "path_cache.rebuild_nodes"), (("path_keep_days",), "path_cache.rebuild_systems"),
    (("path_keep_days",), "path_cache.rebuild_relations"), (("path_keep_days",), "path_cache.storm_add"),
    (("path_keep_days",), "path_cache.storm_remove"), (("path_keep_days",), "path_cache.load_fixup"),
    (("path_keep_days",), "path_cache.live[*]"),
    (("fleet_reinforce_throttle",), "fleet_reinforce_throttle.grid_update"),
    (("country_write_watch",), "country_write_watch.candidates[*]"),
    # The watch's heap fence (choice `heap`, A7) hooks the C runtime's allocation routines mimalloc_heap hooks.
    (("country_write_watch",), "mimalloc_heap.malloc_base"), (("country_write_watch",), "mimalloc_heap.calloc_base"),
    (("country_write_watch",), "mimalloc_heap.realloc_base"), (("country_write_watch",), "mimalloc_heap.free_base"),
    (("save_fast_writer",), "save_writer.write_data"), (("save_fast_writer",), "save_writer.write_token"),
    (("save_fast_writer",), "save_writer.write_indent"), (("save_fast_writer",), "save_writer.write_key"),
    (("save_fast_writer",), "save_writer.write_string"),
    (("modifier_cascade_gate",), "modifier_cascade_gate.cascade"),
    # The country AI update window serves the two caches and the scripted trigger cache.
    (("ai_weight_cache", "rule_cache", "scripted_trigger_cache", "ai_item_order", "mega_scores"), "ai_weight_cache.country_update"),
    (("ai_weight_cache",), "ai_weight_cache.weight_factor"),
    (("rule_cache",), "ai_update_caches.game_rule"),
    (("scripted_trigger_cache",), "scripted_trigger_cache.evaluate"),
    (("ai_decisions_weekly",), "ai_decisions_weekly.planner"),
    # The job system's start-up spawn routine, at its entry (engine_task_threads.hpp).
    (("engine_task_threads",), "engine_task_threads.spawn"),
    # The AI dispatcher, at its entry (ai_item_order.hpp).
    (("ai_item_order",), "ai_item_order.dispatcher"),
    # The engine's range split and its task wait, at their entries (pass_grain.hpp).
    (("pass_grain",), "pass_grain.split"),
    (("pass_grain",), "pass_grain.wait"),
    (("flag_simd",), "flag_scan.has_flag"),
    # One node rebuild hook for both batches (extension.cpp refuses them if their manifests ever name two routines).
    (("colony_monthly_batch",), "colony_monthly_batch.rebuild"),
    (("colony_monthly_batch",), "colony_monthly_batch.monthly_pass"),
    (("colony_monthly_batch",), "colony_monthly_batch.cached_values"),
    # The flush: the colony batch's hook, or with the task trace on, the trace's observer runs the batch's entry.
    (("colony_monthly_batch",), "colony_monthly_batch.flush"),
    (("save_fast_format",), "save_format.sprintf_thunk"), (("save_fast_format",), "save_format.snprintf_thunk"),
    (("fleet_trace",), "fleet_trace.targets[*]"),
    # Save sections: the gamestate writer, hooked for the save split or the watch's `save` (one hook; the
    # DLL refuses the two together).
    (("save_split", "country_write_watch"), "save_sections.writer"),
    # The game epoch: the load's key handler and galaxy generation, detoured (one hook each) whenever a
    # feature that listens to the epoch is on.
    (EPOCH_LISTENERS, "game_epoch.load_key"), (EPOCH_LISTENERS, "game_epoch.new_game"),
    # Country pieces (A7 option 1): the split enablers, hooked for any piece, and the other three pieces (the
    # write watch's candidates 1 to 3; the DLL refuses each piece beside the watch).
    *[(PIECES + ("ships_monthly",), f"split_enablers.{name}") for name in ("build", "post", "post_or_destroy", "generator",
                                                                           "batch_generator", "scoped_seed")],
    # Ships monthly (A6 target #4): the three per-fleet routines of the monthly loop.
    (("ships_monthly",), "ships_monthly.fleet_update"), (("ships_monthly",), "ships_monthly.navy"),
    (("ships_monthly",), "ships_monthly.growth"),
    (("piece_projects",), "country_write_watch.candidates[1]"),
    (("piece_diplomacy",), "country_write_watch.candidates[2]"),
    (("piece_detection",), "country_write_watch.candidates[3]"),
]
# Entries that name one routine on purpose and are one MinHook hook in the code: the economic pass with trace target 0
# (extension.cpp enables `economic` for economic_batch or task_trace), and the colony flush with trace target 6 (with
# the trace on, its observer runs the batch's entry).
SAME_HOOK = [{"routines.economic_container_pass", "trace.targets[0]"},
             {"colony_monthly_batch.flush", "trace.targets[6]"}]
# Pairs SMT_Initialize refuses together (invalid_config), so they never hook at once.
REFUSED = {frozenset({"research_split", "country_write_watch"}): "extension.cpp: if(splitting && watching) return invalid_config",
           frozenset({"save_split", "country_write_watch"}): "extension.cpp: if(save_splitting && watching) return invalid_config",
           **{frozenset({piece, "country_write_watch"}): "extension.cpp: if(pieces && watching) return invalid_config"
              for piece in PIECES},
           frozenset({"mimalloc_heap", "country_write_watch"}):
               "extension.cpp: the watch's heap fence beside mimalloc_heap returns invalid_config "
               "(without `heap` the watch hooks no allocation routine)"}

# Written ranges: (feature, manifest path of a {site, original} or {site, length} or {site} with a fixed length).
# Sections and keys that hold such ranges and are mapped here; any other {site, original} in the manifest fails.
WRITES: list[tuple[str, str, int | None]] = [
    # The exact square root's jump over each loop's first 6 bytes (isqrt_exact.hpp).
    ("isqrt_exact", "isqrt_exact.sites[*].loop", 6),
    # The modifier definitions' mark: each site's 11-byte store becomes a jump to its thunk (modifier_mark_once.hpp).
    ("modifier_mark_once", "modifier_mark_once.sites[*].site", 11),
    ("ai_colony_ships", "ai_mid_fixes.colony", None),
    ("ai_construction_ships", "ai_mid_fixes.construction.loads[*]", None),
    ("ai_boss_threat_floor", "ai_mid_fixes.boss", None),
    ("ai_opportunist_wars", "ai_mid_fixes.opportunist", None),
    ("ai_war_plan_check", "ai_mid_fixes.war_plan.refresh", None),
    ("ai_build_plan_keep", "ai_build_plan.keep", None),
    ("ai_build_plan_skip", "ai_build_plan.skip", None),
    ("galaxy_offscreen_skip", "galaxy_offscreen_skip.run", None),
    # The strike craft speed's runs in the manager and the per-craft update (strike_craft_speed.hpp).
    ("strike_craft_speed", "strike_craft_speed.prepare", None),
    ("strike_craft_speed", "strike_craft_speed.end", None),
    ("strike_craft_speed", "strike_craft_speed.serve", None),
    ("strike_craft_speed", "strike_craft_speed.check", None),
    ("strike_craft_speed", "strike_craft_speed.hit", None),
    # The strike craft skip's run at the manager's loop head (strike_craft_speed.hpp).
    ("strike_craft_skip", "strike_craft_skip.head", None),
    # The closed form over the strike craft pass's angle-wrap loops (strike_angle_wrap.hpp).
    ("strike_angle_wrap", "strike_angle_wrap", None),
    # The sine series' body with constant divisions (fixed_sine.hpp).
    ("fixed_sine", "fixed_sine", None),
    # The ship step skip's runs in the micro update's per-ship loop (ship_step_skip.hpp).
    ("ship_step_skip", "ship_step_skip.prepare", None),
    ("ship_step_skip", "ship_step_skip.serve", None),
    # The aura apply skip's runs in the aura dispatcher's serial loop (aura_apply_skip.hpp).
    ("aura_apply_skip", "aura_apply_skip.prepare", None),
    ("aura_apply_skip", "aura_apply_skip.serve", None),
    # The tech scan's runs in the research alternatives' scan (tech_scan.hpp).
    ("tech_scan", "tech_scan.fork", None),
    ("tech_scan", "tech_scan.serve", None),
    ("tech_scan", "tech_scan.check", None),
    # The planet icon resources' runs in the icons' update helper and the icon's resources routine.
    ("planet_icon_resources", "planet_icon_resources.fork", None),
    ("planet_icon_resources", "planet_icon_resources.end", None),
    ("planet_icon_resources", "planet_icon_resources.serve", None),
    ("planet_icon_resources", "planet_icon_resources.check", None),
    # The megastructure placement scores' fork run in the placement search (mega_scores.hpp).
    ("mega_scores", "mega_scores.fork", None),
    # The component weights' runs in the ship designer's best-component search (component_weights.hpp).
    ("component_weights", "component_weights.fork", None),
    ("component_weights", "component_weights.serve", None),
    ("component_weights", "component_weights.check", None),
    # The spam guard's retry loop runs (tools/spam_loops.py).
    ("spam_guard", "spam_guard.loops[*]", None),
    # The modifier links' run before the link pass's loop (the engine race guards, always on).
    ("heap_guards", "mimalloc_heap.link_pass", None),
    ("numeric_resource_amount", "numeric_fixes.resource_amount.patches[*]", None),
    # The save sections' mid-routine runs, inside the gamestate writer. The watch's `save` writes the
    # same runs; the DLL refuses it beside the split, so they are listed once.
    ("save_split", "save_sections.sections[*]", None),
    # The combat capture's int3 bytes: one per indirect call site, written only while the combat step runs.
    ("combat_capture", "combat_capture.sites[*]", 1),
    # Call redirects: `call [rax+disp32]` is six bytes.
    ("tooltip_cache", "tooltip_cache.handler_site", 6),
    ("tooltip_cache", "tooltip_cache.idler_site", 6),
    # The fleet prefetch's redirected direct calls: `call rel32` is five bytes (fleet_prefetch.hpp).
    ("fleet_prefetch", "fleet_prefetch.step_call", 5),
    ("fleet_prefetch", "fleet_prefetch.apply_call", 5),
    # The micro prefetch's redirected direct calls, likewise (micro_prefetch.hpp).
    ("micro_prefetch", "micro_prefetch.engage_call", 5),
    ("micro_prefetch", "micro_prefetch.alive_call", 5),
    # The megastructure placement scores' three redirected calls in the scoring routine (mega_scores.hpp).
    ("mega_scores", "mega_scores.possible_call", 5),
    ("mega_scores", "mega_scores.queue_call", 5),
    ("mega_scores", "mega_scores.weight_call", 5),
    # The daily ship prefetch's redirected direct call in the day's ship loop (daily_ship_prefetch.hpp).
    ("daily_ship_prefetch", "daily_ship_prefetch.ship_call", 5),
    # The strike craft prefetch's redirected direct call in the strike craft pass's per-item loop (strike_craft_prefetch.hpp).
    ("strike_craft_prefetch", "strike_craft_prefetch.item_call", 5),
    # The combat map's redirected direct calls in the micro update's fifth loop (combat_map_lean.hpp).
    ("combat_map_lean", "combat_map_lean.lookup_call", 5),
    # The fifth loop's read-ahead relay on the same call: one write with combat_map_lean (CHAINED_WRITES below).
    ("fleet_loop5_prefetch", "fleet_loop5_prefetch.lookup_call", 5),
    ("combat_map_lean", "combat_map_lean.missile_call", 5),
]


# The subsystem clock checks every phase routine with a span place (an entry no feature owns, or a direct call) and the
# caller of every site it times (a phase whose entry a feature owns), and it reads them beneath this DLL's own ranges
# (src/code_patch.hpp, reviewed_beneath_our_patches). tests/phase_clock_install_test.cpp writes every feature below with
# its real writer into those routines and asserts every phase with a span place still arms. A feature that writes into
# a routine the clock checks and is not listed here fails this check until that test covers it. Code patches are covered
# as a kind: the test writes every code patch that lies in its fixture's routines.
CLOCK_COVERED = {
    "ship_step_skip": "its two runs, inside tick/micro's routine, written through its own specs",
    "aura_apply_skip": "its two runs, inside a caller of parallel_for, written through its own specs",
    "fleet_prefetch": "its redirected micro step call, inside tick/micro's routine, written through its own preparation "
                      "and the redirect writer",
    "micro_prefetch": "its two redirected calls, inside tick/micro's routine, written through its own preparation and "
                      "the redirect writer",
    "daily_ship_prefetch": "its redirected ship update call, inside tick/day's routine, written through its own "
                           "preparation and the redirect writer",
    "combat_map_lean": "its two redirected calls, inside tick/micro's routine, written through its own preparation and "
                       "the redirect writer",
    "fleet_loop5_prefetch": "the redirected lookup call it shares with combat_map_lean, inside tick/micro's routine, "
                            "written through combat_map_lean's preparation chained through its relay",
}

# Writes that two features make as one: the same range, written once, its target chosen from both settings before the
# write (src/extension.cpp). Any other feature writing there is still an overlap.
CHAINED_WRITES = {
    frozenset(("combat_map_lean.lookup_call", "fleet_loop5_prefetch.lookup_call")):
        "combat_map_lean redirects through fleet_loop5_prefetch's relay when both are on",
}

# The routines a feature hashes again while it installs (src/extension.cpp, SMT_Initialize), after the features that
# install before it have written their code: the code patches, the call redirects, the mid-routine runs and the numeric
# fixes come first, then in this order the square roots, the angle wrap and the sine; the save sections and the clock's
# call sites come last. (feature, the routines it checks, whether the check reads beneath this DLL's own patches:
# src/code_patch.hpp, reviewed_beneath_our_patches.) A range written earlier inside a routine whose check does not read
# beneath our patches makes that check fail, and the whole extension starts with nothing on (status 4, hook error):
# strike_angle_wrap did so beside isqrt_exact until its check read beneath. A feature that adds such a check is listed
# here; tests/test_merged_build.py checks each flag against the feature's source.
RECHECKED_AT_INSTALL = [
    ("isqrt_exact", "isqrt_exact.sites[*].routine", True),
    ("strike_angle_wrap", "strike_angle_wrap.body", True),
    ("fixed_sine", "fixed_sine.series", True),
    ("modifier_mark_once", "modifier_mark_once.sites[*].routine", True),
]
# The features whose code is written after every check above.
WRITTEN_AFTER_THE_CHECKS = {"save_split", "phase_clock"}


# {site, original} objects the DLL only reads: call sites it tells apart by return address (site + 5), never written.
READ_ONLY = ["pulse_spread.monthly", "pulse_spread.yearly", "pulse_spread.daily", "ai_threat_day_cache.sites[*]"]


def number(value) -> int:
    return value if isinstance(value, int) else int(value, 16)


def resolve(manifest: dict, path: str) -> list[tuple[str, object]]:
    """The values at a dotted path; `[*]` expands a list, `[n]` indexes one."""
    found = [("", manifest)]
    for part in path.split("."):
        key, _, index = part.partition("[")
        index = index.rstrip("]")
        next_found = []
        for prefix, value in found:
            if not isinstance(value, dict) or key not in value:
                raise KeyError(f"{path}: {prefix + key} is not in the manifest")
            value = value[key]
            name = (prefix + "." if prefix else "") + key
            if index == "*":
                next_found += [(f"{name}[{i}]", item) for i, item in enumerate(value)]
            elif index:
                next_found.append((f"{name}[{index}]", value[int(index)]))
            else:
                next_found.append((name, value))
        found = next_found
    return found


def routine_rva(value) -> int:
    if isinstance(value, dict):
        if "rva" in value:
            return number(value["rva"])
        if "routine" in value:
            return routine_rva(value["routine"])
    return number(value)


def feature_set(manifest: dict, everything: bool, chosen: list[str] | None) -> set[str]:
    offered = {name for name, feature in manifest["features"].items() if feature.get("state") in QUALIFIED}
    if chosen is not None:
        unknown = set(chosen) - offered
        if unknown:
            raise SystemExit(f"not offered by {manifest['build_id']}: {', '.join(sorted(unknown))}")
        return set(chosen)
    return offered if everything else offered - OBSERVERS - INJECTOR_ONLY - EVIDENCE_GATED - RELEASE_OFF


def mapped_write_paths(manifest: dict) -> set[str]:
    paths = set()
    for _, path, _ in WRITES:
        if path.split(".")[0] not in manifest:
            continue
        for name, _ in resolve(manifest, path):
            paths.add(name)
    for i, _ in enumerate(manifest.get("code_patches", [])):
        paths.add(f"code_patches[{i}]")
    for path in READ_ONLY:
        if path.split(".")[0] in manifest:
            paths.update(name for name, _ in resolve(manifest, path))
    return paths


def unmapped_writes(manifest: dict) -> list[str]:
    """Every {site, original|length} object outside `evidence` that the table above does not map."""
    mapped = mapped_write_paths(manifest)
    found = []

    def walk(name: str, value) -> None:
        if isinstance(value, dict):
            if "site" in value and ("original" in value or "length" in value) and name not in mapped:
                found.append(name)
            for key, item in value.items():
                if key in ("evidence", "externals"):
                    continue
                walk(f"{name}.{key}" if name else key, item)
        elif isinstance(value, list):
            for i, item in enumerate(value):
                walk(f"{name}[{i}]", item)

    for key, value in manifest.items():
        if key in ("features", "schema", "build_id", "game_label", "executable"):
            continue
        walk(key, value)
    return found


def clock_checked_routines(manifest: dict) -> list[tuple[dict, str]]:
    """The routines the subsystem clock reads at its install: each phase routine with a span place, and the caller of
    each site of a phase whose entry a feature owns (src/phase_clock_install.cpp)."""
    found = []
    for phase in manifest.get("phase_map", {}).get("phases", []):
        owned = bool(phase.get("entry_owner"))
        if not owned or phase.get("sites"):
            begin = number(phase["routine"]["rva"])
            found.append(({"begin": begin, "end": begin + phase["routine"]["size"]}, f"phase {phase['name']}'s routine"))
        if owned:
            for site in phase.get("sites", []):
                begin = number(site["caller"]["rva"])
                found.append(({"begin": begin, "end": begin + site["caller"]["size"]},
                              f"the caller of phase {phase['name']}'s site {site['rva']}"))
    return found


def check(manifest: dict, active: set[str]) -> dict:
    active = set(active)
    if active - PROFILE:
        active.add("heap_guards")   # with any feature but the measurement (extension.cpp heap_guards, `behaviour`)
    problems, refused, shared, notes = [], [], [], []
    hooks: dict[int, list[tuple[tuple[str, ...], str]]] = {}
    sizes: dict[int, int] = {}
    for features, path in HOOKS:
        on = tuple(f for f in features if f in active)
        if not on or path.split(".")[0] not in manifest:
            continue
        for name, value in resolve(manifest, path):
            rva = routine_rva(value)
            hooks.setdefault(rva, []).append((on, name))
            routine = value.get("routine", value) if isinstance(value, dict) else None
            if isinstance(routine, dict) and "size" in routine:
                sizes[rva] = routine["size"]
    if "phase_clock" in active:
        # The clock (src/phase_clock_install.cpp) detours the entry of each phase no feature owns, whichever features run.
        for phase in manifest.get("phase_map", {}).get("phases", []):
            if not phase.get("entry_owner"):
                rva = routine_rva(phase["routine"])
                hooks.setdefault(rva, []).append((("phase_clock",), f"phase_map.{phase['name']}"))
                sizes[rva] = phase["routine"]["size"]
    for rva, entries in sorted(hooks.items()):
        if len(entries) < 2:
            if len(entries[0][0]) > 1:
                shared.append({"rva": hex(rva), "routine": entries[0][1], "features": list(entries[0][0])})
            continue
        paths = sorted({name for _, name in entries})
        features = sorted({f for on, _ in entries for f in on})
        if any(set(paths) <= group for group in SAME_HOOK):
            shared.append({"rva": hex(rva), "routine": " = ".join(paths), "features": features})
            continue
        pair = frozenset(f for on, _ in entries for f in on)
        refusal = next((why for refused_pair, why in REFUSED.items() if refused_pair <= pair), None)
        if refusal:
            refused.append({"rva": hex(rva), "routines": paths, "features": features, "why": refusal})
        else:
            problems.append(f"double detour at {hex(rva)}: {', '.join(paths)} ({', '.join(features)})")

    ranges = []
    for i, patch in enumerate(manifest.get("code_patches", [])):
        if patch["feature"] in active:
            ranges.append((number(patch["site"]), len(patch["original"]) // 2, patch["feature"], f"code_patches[{i}]"))
    for feature, path, fixed in WRITES:
        if feature not in active or path.split(".")[0] not in manifest:
            continue
        for name, value in resolve(manifest, path):
            if isinstance(value, dict):
                length = fixed or (len(value["original"]) // 2 if "original" in value else value["length"])
                ranges.append((number(value["site"]), length, feature, name))
            else:
                ranges.append((number(value), fixed, feature, name))
    if "phase_clock" in active:
        # ...and redirects the call rel32 at each call site of every other phase: its four displacement bytes.
        for phase in manifest.get("phase_map", {}).get("phases", []):
            if phase.get("entry_owner"):
                for k, site in enumerate(phase.get("sites", [])):
                    ranges.append((number(site["rva"]) + 1, 4, "phase_clock", f"phase_map.{phase['name']}.sites[{k}]"))
    ranges.sort()
    for (a_site, a_len, a_feature, a_name), (b_site, b_len, b_feature, b_name) in zip(ranges, ranges[1:]):
        if b_site < a_site + a_len and (a_site, a_len) == (b_site, b_len) and frozenset((a_name, b_name)) in CHAINED_WRITES:
            continue
        if b_site < a_site + a_len:
            problems.append(f"written ranges overlap: {a_name} {hex(a_site)}+{a_len} ({a_feature}) and "
                            f"{b_name} {hex(b_site)}+{b_len} ({b_feature})")
    for site, length, feature, name in ranges:
        for rva, entries in hooks.items():
            if site < rva + PROLOGUE and rva < site + length:
                problems.append(f"{name} {hex(site)}+{length} ({feature}) writes into the prologue of the detour at "
                                f"{hex(rva)} ({entries[0][1]})")
            # Inside a detoured routine, past its prologue: legal, listed so a reader sees the stacking.
            elif rva + PROLOGUE <= site < rva + sizes.get(rva, 0):
                notes.append(f"{name} ({feature}) is written inside {entries[0][1]} ({', '.join(entries[0][0])}), "
                             f"{hex(site - rva)} past its entry")
    for name in unmapped_writes(manifest):
        problems.append(f"{name} holds a written range this check does not map; add it to WRITES")
    for site, length, feature, name in ranges:
        if feature == "phase_clock" or name.startswith("code_patches") or feature in CLOCK_COVERED:
            continue
        for routine, what in clock_checked_routines(manifest):
            if site < routine["end"] and routine["begin"] < site + length:
                problems.append(f"{name} ({feature}) writes inside {what}, which the subsystem clock checks: write it in "
                                f"tests/phase_clock_install_test.cpp and add it to CLOCK_COVERED")
                break
    order = [checker for checker, _, _ in RECHECKED_AT_INSTALL]
    for checker, path, beneath in RECHECKED_AT_INSTALL:
        if checker not in active or beneath or path.split(".")[0] not in manifest:
            continue
        for routine_name, routine in resolve(manifest, path):
            begin = number(routine["rva"])
            end = begin + routine["size"]
            for site, length, feature, name in ranges:
                if feature == checker or feature in WRITTEN_AFTER_THE_CHECKS or \
                        (feature in order and order.index(feature) > order.index(checker)):
                    continue
                if site < end and begin < site + length:
                    problems.append(f"{name} {hex(site)}+{length} ({feature}) is written inside {routine_name} "
                                    f"{hex(begin)} before {checker} installs, and {checker} hashes that routine again "
                                    f"then: check it beneath this DLL's own patches (src/code_patch.hpp), or write "
                                    f"{feature} after it")
    installed = sorted({f for entries in hooks.values() for on, _ in entries for f in on} | {r[2] for r in ranges})
    return {"build_id": manifest["build_id"], "features": sorted(active), "hooks": len(hooks), "writes": len(ranges),
            "installed": installed,
            "shared_hooks": shared, "refused_pairs": refused, "stacked_writes": notes, "problems": problems}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("manifest", type=Path)
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--features")
    parser.add_argument("--json", action="store_true")
    arguments = parser.parse_args()
    manifest = json.loads(arguments.manifest.read_text(encoding="utf-8"))
    chosen = arguments.features.split(",") if arguments.features else None
    result = check(manifest, feature_set(manifest, arguments.all, chosen))
    if arguments.json:
        print(json.dumps(result, indent=2))
    else:
        print(f"{result['build_id']}: {len(result['features'])} features, {result['hooks']} detoured routines, "
              f"{result['writes']} written ranges")
        for item in result["shared_hooks"]:
            print(f"  one hook, several features: {item['rva']} {item['routine']} ({', '.join(item['features'])})")
        for item in result["refused_pairs"]:
            print(f"  refused together: {item['rva']} {', '.join(item['routines'])} - {item['why']}")
        for note in result["stacked_writes"]:
            print(f"  stacked: {note}")
        for problem in result["problems"]:
            print(f"  CLASH: {problem}")
        print("passed" if not result["problems"] else f"failed: {len(result['problems'])} clash(es)")
    return 1 if result["problems"] else 0


if __name__ == "__main__":
    sys.exit(main())
