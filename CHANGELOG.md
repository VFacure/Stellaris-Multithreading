# Changelog

Versions start at 0.01. Each build handed to the owner for a live test bumps the version by 0.01, and 1.0 is the official
public release. See `BACKLOG.md` for the plan and who works on what.

## Unreleased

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
