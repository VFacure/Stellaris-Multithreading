# Feature value audit

Which of the 70 features that are on by default buy enough main-thread time to pay for their maintenance, written
2026-12-05 for the owner's question: every feature is surgery on the engine, re-signed at every game update, so each one
must save at least about 0.5 ms a late-game day (`docs/DIRECTION.md`), unless it is a guard.

**Status: first pass, before the bench.** The work counts are measured. The savings are estimates, and most are low
confidence, because no per-feature saving has been measured in the game yet. The ablation bursts in section 3 decide.
Nothing is cut until the Star confirms a group with a burst. Each cut is then its own commit: the feature removed, its
bit kept reserved, and the suites green on both builds.

## 1. Method

- **Work per day.** Each feature's own `activity` line over the last 12 windows (one game year, 2261 to 2262) of the
  800-star, 63-mod observer run C (`research/private/big_2026-12-04/C_v14fix/at_stop/stellaris_mt.log`).
- **Saving per day** = work per day x the cost each unit saves, from the feature's research note, upstream's
  measurement, or a range from what the engine skips. A cache's unit is an answer it gave instead of the engine.
- **Scale.** A late day there is about 148 ms of main-thread CPU (`Main Thread Split 2260.md`: fleets 43 ms, scripts 34,
  the tick's own code 22, AI 15, GUI 14, countries 12). No estimate may exceed the subsystem it works in. 0.5 ms is
  0.3% of that day, below the noise of one burst.
- **Maintenance.** Per game version:
  - Hooks + patches: the routines it detours (from `tools/hook_overlaps.py`) and its code-patch entries.
  - Signed entries: the hash-checked routines and sites in its own manifest section.
  - Lines: its own source (`src/`), shared files counted in full for each feature that uses them.
- **Kinds that are not judged on observer ms/day.**
  - Player-only: GUI work that needs a player at the mouse. The bench runs in observer mode, where it is zero by design.
  - Guards: what they prevent.
  - AI fixes: the AI's quality, the first concern in `docs/DIRECTION.md`.
  - Load, save and stutter: the pause or the spike they remove.

## 2. The 70 features

Verdicts:
- **KEEP**: the lower estimate is 1 ms a day or more, or it is a guard.
- **CUT**: it did no work, or its upper estimate is under 0.5 ms a day.
- **MERGE**: it overlaps another feature.
- **ablate**: the range straddles the line; a burst decides.

| Feature | Kind | Late ms/day saved (est.) | Confidence | Verdict | Hooks + patches | Signed entries | Lines | Basis |
|---|---|---|---|---|---:|---:|---:|---|
| `ai_boss_threat_floor` | AI fix | n/a | - | judge by AI quality | 0 | 0 | 311 | Raised 0 boss estimates in 11 of 12 late windows. |
| `ai_build_plan_keep` | AI fix | n/a | - | judge by AI quality | 1 | 0 | 174 | 10.3 items kept a day. |
| `ai_build_plan_skip` | AI fix | n/a | - | judge by AI quality | 0 | 0 | 174 | 9.4 items passed over a day. |
| `ai_colony_ships` | AI fix | n/a | - | judge by AI quality | 2 | 0 | 311 | 1.6 a day. |
| `ai_construction_ships` | AI fix | n/a | - | judge by AI quality | 3 | 0 | 311 | 5.2 a day. |
| `ai_opportunist_wars` | AI fix | n/a | - | judge by AI quality | 0 | 0 | 311 | Idle in 7 of 12 late windows. |
| `ai_ship_regen_weekly` | speed | 1.5 to 14 | low | MERGE (idle ships) | 1 | 0 | 136 | 1,445 regen recomputations held a day. |
| `ai_survey_monthly` | speed | unknown | low | ablate | 1 | 0 | 0 | Code patch. |
| `ai_threat_day_cache` | speed | 0.5 to 10 | low | ablate | 3 | 20 | 111 | 19 threats reused a day; each is a large evaluation. |
| `ai_unmet_monthly` | speed | 0 (observer rule) | - | judge in a player game | 0 | 0 | 178 | Observer play counts every AI unmet; the bench counts it as zero (RUNS.md). |
| `ai_war_distance` | speed | unknown | low | ablate | 1 | 0 | 0 | Code patch (upstream measured about -2% on 4.5.4). |
| `ai_war_plan_check` | AI fix | n/a | - | judge by AI quality | 1 | 0 | 311 | Idle in 10 of 12 late windows. |
| `ai_weight_cache` | speed | 2 to 20 (main) | low | KEEP (likely) | 2 | 3 | 182 | 4,189 weights reused a day; most AI work is on the workers. |
| `alloc_cache` | speed | <0.1 | medium | CUT | 2 | 5 | 250 | 0.3 big blocks a day (upstream measured -7% only in a large battle). |
| `asset_read_ahead` | load | n/a | - | judge by load time | 1 | 4 | 269 | Works at start-up and load, not per day. |
| `byte_compare` | speed | unknown | low | ablate | 1 | 0 | 1456 | Hot-path replacement; synthetic gains only. |
| `colony_monthly_batch` | speed | 1 to 9 | low | ablate | 4 | 17 | 193 | 7.9 passes batched and 8.9 rebuilds dropped a day. |
| `combat_no_copy` | speed | war only | low | ablate | 1 | 0 | 0 | Upstream: -7 to -8% wall time in a large battle. |
| `combat_skip_empty` | speed | 4 to 12 | low | KEEP (likely) | 1 | 2 | 102 | 40,174 empty inserts skipped a day at 100 to 300 ns. |
| `cursor_eta_throttle` | player | n/a | - | KEEP (player) | 1 | 0 | 554 | Works only with a player at the mouse; judged by stutter, not by observer ms/day. |
| `cursor_path_cache` | player | n/a | - | KEEP (player) | 1 | 5 | 94 | As above. |
| `define_tuning` | speed | unknown | low | ablate | 2 | 0 | 143 | Three defines in memory; the triggered-modifier delay halves a daily re-evaluation. |
| `economic_batch` | speed | <0.1 | medium | CUT | 1 | 0 | 79 | 0.1 worksets a day. |
| `flag_expiry_skip` | speed | 0.2 to 2 | low | ablate | 1 | 0 | 131 | 18.9 daily flag updates skipped a day. |
| `flag_simd` | speed | 2 to 8 | low | KEEP (likely) | 1 | 0 | 131 | 83,678 has-flag answers a day at 20 to 100 ns saved each. |
| `fleet_ceiling` | guard | n/a | - | KEEP (guard) | 3 | 7 | 240 | Caps runaway modded fleets at 4,000 naval capacity. |
| `fleet_hibernate` | speed | 3 to 30 | low | MERGE (idle ships) | 2 | 3 | 240 | 1,555 ship-days asleep a day. |
| `fleet_intel_cache` | speed | 0 | high | CUT | 3 | 3 | 170 | Proven: 4.6 searches never call the lookup (research/Research Monthly and Fleet Intel.md). |
| `fleet_parallel_grain` | speed | unknown | low | ablate | 1 | 0 | 0 | Code patch on the fleet parallel-for grain. |
| `fleet_power_cache` | player | n/a | - | KEEP (player) | 1 | 39 | 110 | GUI fleet power (its AI calls are not cacheable). |
| `fleet_reinforce_throttle` | player | n/a | - | KEEP (player) | 1 | 3 | 82 | GUI reinforce panel. |
| `fleet_upgrade_cache` | player | n/a | - | KEEP (player) | 1 | 4 | 123 | GUI fleet window. |
| `frame_day_batch` | speed | unknown | low | MERGE (frame pacing) | 1 | 4 | 236 | 0.3 frames a day batched toward the day. |
| `galaxy_offscreen_skip` | speed | 0 in run C | low | FIX or CUT after the bench | 1 | 6 | 189 | Skipped in 1 of 749 windows; the new counters tell why (research/Phase Clock.md). |
| `income_target_rounds` | speed | <0.1 | medium | CUT | 1 | 2 | 152 | Rounds shortened: 0.0 a day late. |
| `isqrt_exact` | speed | 5 to 13 | medium | KEEP | 0 | 62 | 142 | Projection: about 47 M cycles a day on the main thread on a 61-mod save (Exact Square Root.md); exact. |
| `logistics_class_cache` | speed | 0.5 to 13 | low | ablate | 2 | 4 | 142 | 131 answers a day. |
| `map_end_guard` | guard | n/a | - | KEEP (guard) | 1 | 1 | 106 | Engine race guard; 371 merge tasks checked a day. |
| `mega_afford_cache` | speed | 1 to 20 | low | ablate | 2 | 2 | 84 | 423 affordability answers reused a day. |
| `mimalloc_heap` | speed | unknown, maybe negative | low | ablate first | 5 | 10 | 303 | One 1.4 measurement on a 2275 save: 11% slower with it (CHANGELOG 1.4). |
| `modifier_cascade_gate` | speed | 8 to 80 | low | KEEP | 1 | 9 | 186 | 778 cascades dropped a day; upstream measured the flush at 10,100 to 3,500 rebuilds. |
| `modifier_coalesce` | speed | <0.2 | medium | MERGE into modifier_cascade_gate, or CUT | 2 | 0 | 146 | 1.2 invalidations a day; the gate does the work. |
| `modifier_scan` | speed | 20 to 27 | medium | KEEP | 2 | 2 | 105 | Plan 1.4: 86 M cycles a day on the main thread in the two lookups. |
| `modifier_scratch` | speed | unknown | low | ablate | 1 | 0 | 46 | Hot-path replacement. |
| `numeric_resource_amount` | guard | n/a | - | KEEP (fix) | 0 | 0 | 48 | Exact resource amounts (a correctness fix). |
| `opinion_cache` | speed | <0.2 | medium | CUT | 2 | 0 | 174 | 11.7 answers a day, each a short opinion sum. |
| `path_day_cache` | speed | 2 to 35 | low | KEEP (likely) | 3 | 0 | 554 | 18.7 full paths served a day at 0.1 to 2 ms each. |
| `path_keep_days` | speed | 0 | high | CUT | 15 | 0 | 554 | No path served from an earlier day in a year of run C; 15 hooked routines to re-sign. |
| `pop_jobs_node_batch` | speed | <0.3 | medium | CUT | 1 | 2 | 193 | 2.3 rebuilds skipped a day. |
| `pop_jobs_single_pass` | speed | 0 | high | CUT | 1 | 0 | 46 | No second pass skipped in a year of run C. |
| `pulse_spread` | stutter | n/a | - | judge by the month-start spike | 2 | 13 | 166 | Spreads pulses off the first of the month; 1.2 a day. |
| `render_cap` | speed | large | medium | KEEP | 2 | 2 | 91 | 205,262 frames not drawn a day; the frame is 15% of the main thread with it on. |
| `research_cadence` | speed | 0 | high | CUT (its hook stays for research_split) | 3 | 3 | 119 | Proven: the engine computes research once a month. |
| `resource_scale` | speed | unknown | low | ablate | 1 | 0 | 1456 | Hot-path replacement. |
| `resource_table_memo` | speed | 5 to 50 | low | KEEP (likely) | 2 | 18 | 537 | 1,849 ship tables answered a day. |
| `route_line_throttle` | player | n/a | - | KEEP (player) | 1 | 0 | 554 | As above: selected fleets' route lines. |
| `rule_cache` | speed | 1 to 18 | low | ablate | 2 | 0 | 174 | 893 game rules reused a day. |
| `save_fast_format` | speed | 2 to 5 (in save pauses) | low | ablate | 2 | 0 | 195 | 9,945 numbers a day at 0.2 to 0.5 us. |
| `save_fast_writer` | speed | 4 to 13 (in save pauses) | low | KEEP (likely) | 5 | 0 | 197 | 129,578 appends a day, all inside saves. |
| `save_split` | stutter | n/a | - | judge by save pause | 1 | 0 | 562 | Works only while saving. |
| `script_watch` | diagnostic | costs time | low | measure its cost | 2 | 2 | 438 | Times 1,651 trigger checks a day for the player's mod report; ablation shows its own cost. |
| `scripted_trigger_cache` | speed | 5 to 30 | low | KEEP (likely) | 2 | 1 | 122 | 19,314 evaluations reused a day; capped by the scripts and AI main-thread share (49 ms a day in 2260). |
| `ship_exp_idle` | speed | 1 to 10 | low | MERGE (idle ships) | 1 | 0 | 136 | 5,040 returns a day. |
| `spam_guard` | guard | n/a | - | KEEP (guard) | 4 | 11 | 759 | Cuts operations that repeat without progress; idle when nothing spams. |
| `string_equal` | speed | unknown | low | ablate | 1 | 0 | 1456 | Hot-path replacement; 11 to 41% faster in synthetic timing. |
| `task_context` | speed | ~0 | medium | ablate | 1 | 0 | 47 | The engine's own fast path is already short. |
| `tick_batch` | speed | unknown | low | MERGE (frame pacing) | 1 | 2 | 95 | 2 frames a day queue a batch; it pairs with render_cap. |
| `tooltip_cache` | player | n/a | - | KEEP (player) | 0 | 3 | 196 | 13.7 tooltips a day in observer; a player hovers far more. |
| `weekly_ai` | speed | 2 to 20 (main) | low | KEEP | 1 | 9 | 178 | 27.3 planning days skipped a day (falls at war). |
| `weekly_jobs` | speed | 2 to 23 | low | KEEP | 1 | 3 | 107 | 114.6 colony job passes held a day. |

### What it says
- **Ten features did no work late, or almost none.** `fleet_intel_cache` and `research_cadence` are proven idle on
  4.6. `pop_jobs_single_pass` and `path_keep_days` showed zero work in the whole year; `path_keep_days` alone hooks 15
  routines. `income_target_rounds`, `economic_batch`, `opinion_cache`, `modifier_coalesce`, `pop_jobs_node_batch` and
  `alloc_cache` save under 0.5 ms a day on any reasonable unit cost.
- **Three idle-ship features work on the same per-ship daily update** (`fleet_hibernate`, `ship_exp_idle`,
  `ai_ship_regen_weekly`). One feature would sign fewer routines.
- **Frame pacing is three features** (`render_cap`, `tick_batch`, `frame_day_batch`). `render_cap` is the lever;
  the other two only reshape the frames left.
- **The likely big ones** are the modifier work (`modifier_cascade_gate`, `modifier_scan`), the script caches
  (`scripted_trigger_cache`, `flag_simd`), `resource_table_memo`, `combat_skip_empty`, `path_day_cache`, the weekly AI
  pair and `isqrt_exact`. Even these are estimates until the bursts.
- **`mimalloc_heap` may cost time.** The one 1.4 measurement on a 2275 save was 11% slower with it. It is the first
  burst.

## 3. Ablation plan (for the Star)

Each group is switched off together through `stellaris_mt.ini`. Each run is a one-year burst on `BENCH_2377`
(2377.01.22 to 2378.01.22, the 60 warm-up days dropped), compared with the 1.4 run F in ms per game day, and in the
phase clock's subsystem rows.

**Before any group:** run F twice (F and F2). Their difference is the noise floor. A group is cut when its run is no
slower than F by more than that floor. When a group is slower, it is split in halves and the halves are run.

| # | Group (off together) | Expected | Why first |
|---|---|---|---|
| 1 | `mimalloc_heap` | 0 or faster | Possibly negative today; one switch |
| 2 | `fleet_intel_cache`, `research_cadence`, `pop_jobs_single_pass`, `path_keep_days`, `income_target_rounds`, `economic_batch`, `opinion_cache`, `modifier_coalesce`, `pop_jobs_node_batch`, `alloc_cache` | no change | Zero or near-zero work; 10 features, about 30 hooked routines |
| 3 | `byte_compare`, `string_equal`, `resource_scale`, `task_context`, `modifier_scratch` | small | Hot-path replacements with synthetic gains only |
| 4 | `combat_no_copy`, `fleet_parallel_grain`, `ai_war_distance`, `ai_survey_monthly` | small | Code patches, no in-game measurement |
| 5 | `rule_cache`, `mega_afford_cache`, `logistics_class_cache`, `ai_threat_day_cache`, `flag_expiry_skip`, `colony_monthly_batch` | 1 to 10 ms a day together | Small caches; the range straddles the line |
| 6 | `tick_batch`, `frame_day_batch` (`render_cap` stays on) | small | Frame pacing beside the cap |
| 7 | `fleet_hibernate`, `ship_exp_idle`, `ai_ship_regen_weekly` | 5 to 50 ms a day slower | Measures the idle-ship trio's worth before a merge |
| 8 | `define_tuning`, `save_fast_format` | small | Unknown gains |

Not in the bursts:
- the guards, the AI fixes, and the player-only GUI features;
- the load, save and stutter features;
- `script_watch`: its own cost is better read from the phase clock's `script/events` row than by switching it off.

## 4. What it needs next

- **The bench runs.** Runs A (profile-only) and B/F (1.4) give each subsystem's late cost. Those caps replace the
  148 ms day of the 2260 capture.
- **Unit costs.** One clock run with each busy cache off would turn the ranges into numbers, one feature at a time.
  The bursts above are coarser and cheaper.
- **The cuts.** A confirmed group becomes one commit per feature: the bit kept reserved, the activity counter and
  manifest section removed, and the suites green on both builds.
