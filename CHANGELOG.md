# Changelog

Versions start at 0.01. Each build handed to the owner for a live test bumps the version by 0.01, and 1.0 is the official
public release. See `BACKLOG.md` for the plan and who works on what.

## Unreleased

- **Multiplayer refused:** the DLL reads the engine's own multiplayer check and hooks nothing in multiplayer (status 8).
  The injector refuses with exit 9 (A1, Caspar).
- 256 `research_cadence`: an AI empire held by the weekly cadence keeps its last research-speed value; everyone else
  asks the engine (C-94, Caspar).
- 2048 `fleet_trace`: times 14 fleet and ship kernels in the feature-16 buffer; observe only (B-23, Balthazar).
- 32768 `define_tuning`: `TRIGGERED_MODIFIER_UPDATE_DELAY` 5→10, `AUTOMATE_FLEET_SEARCH_COOLDOWN_DAYS` 30→60 and
  `DEFAULT_CHANGE_JOB_THRESHOLD` 1.05→1.10, set in memory and only over the vanilla value, so a mod's define wins
  (C2, Melchior).
- 65536 `weekly_ai`: an AI empire's planner runs on its own weekday, which spreads the AI across the week. Your empire,
  and an AI at war, plan daily (C3/C5, Melchior).
- 131072 `weekly_jobs`: an AI empire's colonies reshuffle jobs on its weekday only (C3, Melchior).
- **Tools:** an end-of-project profiling kit (`PROFILING.md`, `tools/profile_report.py`) and a map of the serial
  stretches of the engine tick (`research/Serial Targets.md`).

- 4096 `fleet_parallel_grain`: the ship micro update's parallel-for takes one fleet per claim, so a few huge fleets no
  longer leave threads idle. From stellaris-perf by Yidhar (MIT).
- 8192 `combat_no_copy`: ships in combat get their fleet's combat participants by reference instead of a deep copy per
  ship. From stellaris-perf by Yidhar (MIT).
- 16384 `render_cap`: at most 10 frames a second while the simulation runs; paused, every frame. From stellaris-perf
  by Yidhar (MIT).

## 0.01 (2026-11-25)

The starting point, imported into git.

- **Supported builds:** Stellaris 4.6.0 (`6b23d65a…`) and the 4.4.6 prototype, selected by exact executable hash.
  An unknown executable or a feature a build does not offer is refused.
- **Engine features:**
  - 1: byte comparison
  - 2: string equality
  - 4: economic batching
  - 8: task-context lookup
  - 16: task tracing and profiling
  - 32: modifier scratch cache
  - 64: resource scaling
- **Qualification:** 16 and 32 were qualified offline on 4.6.0 (M-51) and live in `build-m51\`. The owner is
  live-testing 1, 2, 4, 8 and 64 from `build\`.
- **Not yet tested in game:** nothing has run inside Stellaris yet.
- **Direction set by the owner:** single-player only, engine-only changes, and delivery through one installer. The
  optimization plan is in `BACKLOG.md`.
