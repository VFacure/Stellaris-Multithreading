# Lifecycle robustness of every hook (I8)

B-34 (Balthazar), 2026-11-27. Build `4_6_0_6b23d65a`. Static analysis and standalone tests only: Stellaris was not launched or
injected into. The cache-invalidation half of I8 (state keyed by pointers or ids across a load or a new game) is M-66's
(Melchior); this note covers the lifecycle itself.

## Result

- **No crash path found in the process-level lifecycle.** The DLL never unloads, starts two kinds of thread, and undoes
  every kind of change it makes when the multiplayer latch trips. `tools/lifecycle_audit.py` checks these facts on the
  sources, and `tests/test_lifecycle_audit.py` shows it catches 18 of 18 mutations. It runs with the recorded suite.
- **One hardening fix, in my own feature:** `path_keep_days` remembered a country's table hash by country id and table
  sequence. It now also requires the same country object and the same country registry, so a load or a new game that
  reuses an id or an address cannot serve a stale hash. Defensive: the engine moves the table sequence on every load and
  country creation, so no path to a wrong answer was shown.
- **A lifecycle test for the path features** (`tests/path_cache_test.cpp`, 200 cases): no game state (the main menu),
  no country registry, no storm table, a new game that repeats an old game's day count, and every hook switched off.
  Each request equals the engine's.
- **One known one-time effect, not a crash:** `pulse_spread` (below).

**Recorded full run (owed from B-33):** `research/private/4_6_0_6b23d65a/validation_build-balthazar.json` reads `passed`, 75 of 75 groups with the owned-process injection test, DLL `8a9f6796…c74fb8` from the unmodified `tools\build.ps1` into `build-balthazar\`, with Caspar's and Melchior's work of that moment in it. It covers B-32's `path_keep_days`, B-33's `route_line_throttle` and B-34's lifecycle audit. The groups ran from a scratch copy of `tools/test.ps1` that records a failed group and goes on (the project's own script stops at the first failure); every group passed, so the two scripts give the same verdict. Earlier in the session the build was blocked by other workers' in-flight sources, and the I3 audit failed once on Melchior's save-split file name before he fixed it.

## The five stages

**1. Injection mid-game.** All detours are created, queued and applied by one `MH_ApplyQueued`, which suspends the other
threads and fixes their instruction pointers. Code patches, call redirects, mid-routine hooks and live patches retry when
a thread is inside the range they write. Every cache starts cold. Allocator hooks meet blocks that already exist: the
mimalloc heap hands any block it does not own back to the engine's own routine for free, size and reallocation, and
`alloc_cache` keeps only blocks that the engine's size routine confirms, so neither frees a block into the wrong heap.

**2. Loading another save, and returning to the main menu.** Every hook that reads a game-state global tests it for null
or reads the engine's own null object, as the engine's inlined code does. The audit found ten global reads without a
null test beside them, and each one reproduces an inlined engine lookup that falls back to the engine's null object (the
ship, logistics and build-plan lookups) or reads a scalar byte (the intel debug byte, the rule global, the experience
rate); none can fault at the menu. `render_cap` reads no game state at all. At the menu the game state is absent, so
`engine_day` answers -1 and every day-keyed feature passes the call to the engine.

**3. A new game.** The galaxy builder, the three country table rebuilders and country creation run, which move the path
epoch and table sequence. The relation hash also tracks the registry's address and count, and the per-country memo its
object, so a new world cannot be mistaken for the old one (new in B-34).

**4. The multiplayer latch.** The watcher thread (`multiplayer_latch.cpp`, the only `CreateThread`) calls
`latch_shut_down`, which in one queued step disables every detour except the heap hooks, restores the tuned defines, then
undoes the five other kinds of change: code patches, call redirects, mid-routine hooks, live patches and save-section
hooks. Steps that meet a thread inside a patched range are retried at the next poll. A latch that cannot start retries the
shutdown up to 50 times before `SMT_Initialize` fails. Parallel features also re-check the multiplayer flag before every
split. The audit fails if a change kind stops being undone.

**5. Exit with hooks installed.** `DllMain` does nothing. The DLL pins itself in `SMT_Initialize`; `MH_Uninitialize`,
`FreeLibrary` and any free inside an apply or hook-entry function are absent (the audit checks all three). `VirtualFree`
appears only to discard a stub page that failed to prepare (before any code points at it) and to grow data buffers. The
only threads are the latch's watcher and the pool's workers, which are detached and never joined: `ExitProcess` ends them,
and nothing waits on a thread at exit. Whether the C++ static destructors run at exit, and in what order, was not tested; none of the DLL's detached workers is ever joined, so none can block on them.

## Verdict per feature

Verdict key: **safe** = reasons below hold for it; the audit and tests are the evidence named in the last column.

| Group | Features | Menu and load | Latch off and exit | Notes |
| --- | --- | --- | --- | --- |
| Pure leaf routines (no game state) | `byte_compare`, `string_equal`, `resource_scale`, `numeric_resource_amount` | safe: no state | safe | Kernels with the engine's results |
| Thread-local lookups | `task_context`, `modifier_scratch` | safe: their own thread-local slots | safe | Misses go to the engine |
| Define tuning | `define_tuning` | safe: reads the engine's defines as they load | safe: `restore_tuned_defines` runs in the shutdown | Audit checks the call |
| Date-keyed AI cadence | `weekly_ai`, `weekly_jobs`, `research_cadence`, `ai_unmet_monthly`, `ai_survey_monthly`, `ai_war_distance`, `income_target_rounds` | safe: no game state means `engine_day` -1 and the engine's own cadence | safe: stateless, so shutdown resumes the engine's daily run | Not measured across a mid-week switch-off |
| Pulses | `pulse_spread` | safe | safe | Stateless by design. **Injecting mid-month** repeats that month's pulse once for a country whose day comes later; **a latch trip mid-month** skips it once for a country whose day has not come |
| Per-country caches | `ai_weight_cache`, `rule_cache`, `opinion_cache`, `scripted_trigger_cache`, `ai_threat_day_cache`, `fleet_intel_cache`, `logistics_class_cache`, `ship_exp_idle`, `ai_ship_regen_weekly`, `fleet_power_cache`, `fleet_upgrade_cache`, `mega_afford_cache`, `modifier_coalesce`, `modifier_cascade_gate` | safe: held inside one update, one day or one run, and registry reads fall back to the engine's null object | safe: nothing outlives a hook | Pointer-and-id invalidation across a load is M-66's |
| Fleet and path | `path_day_cache`, `path_keep_days`, `cursor_eta_throttle`, `route_line_throttle`, `cursor_path_cache`, `fleet_parallel_grain`, `combat_no_copy`, `combat_skip_empty`, `fleet_reinforce_throttle` | safe: tested (200 lifecycle cases) | safe | `path_keep_days` memos now bound to the object and registry |
| GUI | `render_cap`, `tooltip_cache`, `galaxy_offscreen_skip` | safe: a null idler, view or renderer counts as on screen or as no cursor; `render_cap` reads nothing | safe: in-place patch and hook both undone | |
| Allocator | `mimalloc_heap`, `alloc_cache` | safe: foreign blocks go to the engine's routines | **stays on by design:** turning `mimalloc_heap` off would hand its blocks to the Win32 heap | Audit keeps the heap hooks out of the latch's disable |
| Save | `save_fast_writer`, `save_fast_format`, `save_split` | safe: not called at the menu | safe: the save-section hooks are undone | |
| Parallel splits | `economic_batch`, `colony_monthly_batch`, `pop_jobs_single_pass`, `pop_jobs_node_batch`, `flag_simd`, `flag_expiry_skip`, `research_split`, `piece_research`, `piece_projects`, `piece_diplomacy`, `piece_detection`, `ships_monthly`, `tick_batch` | safe: they run inside the daily or monthly tick, which does not run at the menu | safe: every split re-checks the multiplayer flag; a pass in flight finishes on the engine's routines | Caspar's in-flight pieces and Melchior's save split follow the same rule |
| AI fixes | `ai_colony_ships`, `ai_construction_ships`, `ai_boss_threat_floor`, `ai_opportunist_wars`, `ai_war_plan_check`, `ai_build_plan_keep`, `ai_build_plan_skip` | safe: registry reads test null | safe: mid-routine hooks undone, retried while a thread is inside | |
| Diagnostics | `task_trace`, `fleet_trace`, `country_write_watch` | observers only; the write watch is injector-only | safe | Not in the release defaults |

## What was not shown

- **No real game, no real exit.** Everything above is the source and standalone harnesses. The audit proves the
  structure, not that the game does not crash; the sitting's load, menu and exit sequence is the live test.
- **Thread-local destructors at thread exit** (the AI caches' `unique_ptr`s) run in the DLL's TLS callback; they free with
  the DLL's own allocator, which the heap swap does not touch. Not exercised.
- **The rebuild-while-hashing guard** of `path_keep_days` has no test (no request runs beside the rebuild pass).
- **Per-feature menu behaviour of the features outside the path group** is by reading, backed by the audit's null-read
  list, not by a harness run per feature.
