# Feature value audit

Which of the 70 features that are on by default buy enough main-thread time to pay for their maintenance, written
2026-12-05 for the owner's question: every feature is surgery on the engine, re-signed at every game update, so each one
must save at least about 0.5 ms a late-game day (`docs/DIRECTION.md`), unless it is a guard.

**Status: first pass, before the bench; section 5 sorts the features that were on and idle in bench run B (the canon
save).** The work counts are measured. The savings are estimates, and most are low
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
| `flag_expiry_skip` | speed | <0.1 | medium | CUT | 1 | 0 | 131 | 18.9 daily flag updates skipped a day in run C; 1.6 a day against 36,000 updated in run B (section 5). |
| `flag_simd` | speed | 2 to 8 | low | KEEP (likely) | 1 | 0 | 131 | 83,678 has-flag answers a day at 20 to 100 ns saved each. |
| `fleet_ceiling` | guard | n/a | - | KEEP (guard) | 3 | 7 | 240 | Caps runaway modded fleets at 4,000 naval capacity. |
| `fleet_hibernate` | speed | 3 to 30 | low | MERGE (idle ships) | 2 | 3 | 240 | 1,555 ship-days asleep a day. |
| `fleet_intel_cache` | speed | 0 | high | CUT | 3 | 3 | 170 | Proven: 4.6 searches never call the lookup (research/Research Monthly and Fleet Intel.md). |
| `fleet_parallel_grain` | speed | unknown | low | ablate | 1 | 0 | 0 | Code patch on the fleet parallel-for grain. |
| `fleet_power_cache` | player | n/a | - | KEEP (player) | 1 | 39 | 110 | GUI fleet power (its AI calls are not cacheable). |
| `fleet_reinforce_throttle` | player | n/a | - | KEEP (player) | 1 | 3 | 82 | GUI reinforce panel. |
| `fleet_upgrade_cache` | player | n/a | - | KEEP (player) | 1 | 4 | 123 | GUI fleet window. |
| `frame_day_batch` | speed | 0 late | high | CUT | 1 | 4 | 236 | 0.3 frames a day batched toward the day; one in run B, where it stopped on its 100 ms budget every day (section 5). |
| `galaxy_offscreen_skip` | speed | 0 in the bench view | high | judge with the galaxy map open | 1 | 6 | 189 | The bench camera never shows the galaxy map: its routines are in no sample of runs A and B (section 5). |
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
| `path_day_cache` | speed | about 0.3 on BENCH_2368 (2 samples) | low | re-judge after the relay fix | 3 | 0 | 554 | 18.7 full paths served a day in run C. Blind behind the clock's relay in run B; there the whole request is about 0.3 ms a day (section 5). |
| `path_keep_days` | speed | 0 | high | CUT | 15 | 0 | 554 | No path served from an earlier day in a year of run C, beside 562 same-day hits a window; every key holds the path epoch, which owner changes move (section 5). 15 hooked routines to re-sign. |
| `pop_jobs_node_batch` | speed | <0.3 | medium | CUT | 1 | 2 | 193 | 2.3 rebuilds skipped a day. |
| `pop_jobs_single_pass` | speed | 0 | high | CUT | 1 | 0 | 46 | No second pass skipped in a year of run C. |
| `pulse_spread` | stutter | n/a | - | judge by the month-start spike | 2 | 13 | 166 | Spreads pulses off the first of the month; 1.2 a day. Lost the pulses it held in every clock-on run until the relay fix (section 5). |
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

## 5. Enabled but idle on the canon save (bench run B)

Bench run B: 1.4.1 with every default feature on and `phase_clock = on`, on BENCH_2368 (the 4.6.1 observer game at
2368, 400 stars), 20 activity windows of 30 days (2368.01.01 to 2369.08). 27 features wrote `NO WORK` in at least one
window. Each is sorted three ways (owner's rule: a feature that is on and does nothing is a defect):
- **Broken:** the engine reaches the work, but the feature does not do it. Fixed.
- **Expected:** the work it saves does not happen in an observer bench (a player at the mouse, a view, a load, a save,
  a guard's trigger, an AI situation).
- **Worthless:** under 0.5 ms a late-game day even when working. Proposed for cutting; each cut needs the Star's burst.

Sample counts are from run B's 120 s capture (`sample.jsonl`): the main thread gets about 31 samples a second, so one
main-thread sample is about 0.13 ms a game day (491 ms a day).

### The cause behind the broken ones: the clock's relay hid the engine caller

The clock times a phase whose entry a feature owns by redirecting each engine call site of that routine through its
relay (`research/Phase Clock.md`). The feature's detour is then called by the relay, so `__builtin_return_address(0)`
is the relay's return point and never one of the engine sites the feature acts for. Run B's samples show
`path_request_entry` and `serve` under `smt_phase_relay` at the `fleets/paths` sites. Every feature that picks its
work by its caller and hooks a routine the clock redirects went blind wherever the clock was on with it (run B):
- `pulse_spread`: in run B it held 11 monthly pulses a month off the first and fired **none** on the empire's own day
  (run C, 1.4 without the clock: 17 held, 19 fired). Those AI pulses were lost, a simulation change the bench must not
  carry. Its daily fire is behind the `day/country_pulses` site.
- `path_day_cache`: 0 served and 0 declined in all 20 windows (run C: 562 served a window). `path_keep_days`,
  `cursor_eta_throttle` and `route_line_throttle` sit behind the same sites.

The fix: the relay records the engine caller per thread, and every caller read in `src/` goes through `engine_caller`
(`src/engine_caller.hpp`, `tests/engine_caller_test.cpp`, `tests/test_engine_caller.py`). The other caller readers
(`colony_monthly_batch`, `pop_jobs_single_pass`, `spam_guard`, `resource_table_memo` and the rest) hook routines the
clock does not redirect, and did their work in run B.

### The table

| Feature | Idle windows | Verdict | Why |
|---|---:|---|---|
| `pulse_spread` | 1 of 20 | broken, fixed | Held 11 pulses a month and fired none behind the clock's relay; the idle window is the load. |
| `path_day_cache` | 20 | broken, fixed | Blind behind the relay. On this save the whole path request is in 2 of 3,772 main-thread samples (about 0.3 ms a day), so even working it is likely under the line here (2 samples: under about 1 ms a day at 95%); run C (800 stars) asked 65 paths a day. Re-judge on the next bench. |
| `cursor_eta_throttle` | 20 | expected (player) | The ETA under the mouse; also behind the relay, fixed with it. |
| `route_line_throttle` | 20 | expected (player) | A selected fleet's route line; also behind the relay, fixed with it. |
| `cursor_path_cache` | 20 | expected (player) | GUI can-move answers for the cursor; 0 GUI calls in observer play. |
| `fleet_reinforce_throttle` | 20 | expected (player) | The reinforcement panel is never open. |
| `fleet_upgrade_cache` | 20 | expected (player) | The fleet window is never open (27 calls in the year, none cacheable). |
| `galaxy_offscreen_skip` | 20 | expected (view) | The bench camera never shows the galaxy map: its prepare and update routines are in 0 of 59,847 samples of run B and 0 of 55,112 of run A (vanilla code). Judge it in a burst with the galaxy map open. |
| `ai_boss_threat_floor` | 20 | expected (AI fix) | 0 boss estimates checked: no AI weighed a boss's threat this year. |
| `ai_opportunist_wars` | 20 | expected (AI fix) | One weighing in the whole year, and no opportunist with a war to join. |
| `ai_war_plan_check` | 19 | expected (AI fix) | Acts when an AI plans a war; one plan in the year. |
| `ai_colony_ships` | 6 | expected (AI fix) | Few colony ships this late; worked in 14 windows. |
| `ai_construction_ships` | 2 | expected (AI fix) | Worked in 18 windows. |
| `spam_guard` | 19 | expected (guard) | Nothing repeated without progress (idle in 16 of 20 windows of run C too). |
| `asset_read_ahead` | 19 | expected (load) | Read 597 of 599 textures at start-up; it records paths only in the first window. |
| `save_split` | 17 | expected (save) | Works only while saving. |
| `colony_monthly_batch` | 1 | expected | The load window; 224 colony passes batched in each other window. |
| `phase_clock` | 20 | broken, fixed elsewhere | Its thunk pages were not executable when the detours were made (the clock's own fix). |
| `path_keep_days` | 20 | worthless, CUT | 0 paths from an earlier day in a full year of run C, beside 562 same-day hits a window. Every key holds the path epoch, which the owner-change handler (on run B's stacks), the table builder and storms move, so no path outlives its day. 15 hooked routines. |
| `fleet_intel_cache` | 20 | worthless, CUT | 4.6's automation searches never call the lookup: 0 lookups beside about 1,200 to 2,500 searches a window (DECISIONS.md, raised 2026-12-04). |
| `research_cadence` | 20 | worthless, CUT | 4.6 computes research once a month: 144 computed and 0 reused a window. Its hook stays for `research_split` (DECISIONS.md). |
| `frame_day_batch` | 19 | worthless late, CUT | It stopped on its 100 ms budget every day (one round added in the year): with `tick_batch`, a late day's first batch already takes about half a 491 ms day. A larger budget would slow the GUI, which `docs/DIRECTION.md` puts above speed. |
| `income_target_rounds` | 15 | worthless, CUT | One income loop a window; it shortened 4 in the year. |
| `alloc_cache` | 10 | worthless, CUT | 5.5 big blocks a window. |
| `flag_expiry_skip` | 5 | worthless, CUT | 1.6 daily flag updates skipped a day, against 36,000 updated. |
| `opinion_cache` | 2 | worthless, CUT | 8 answers a day. |
| `pop_jobs_single_pass` | 1 | worthless, CUT | About one second pass skipped a window. |

### What it says about the 40 ms a day

- **No idle feature holds it on this save.** The broken ones were worth correctness (`pulse_spread`) and honest
  measurement, not time: the path request they would cache costs about 0.3 ms a day on BENCH_2368.
- **The cut list frees upkeep, not time:** 10 features and about 30 hooked routines to re-sign at each game update. The
  Star's ablation group 2 (section 3) is the burst that confirms it; add `frame_day_batch` and `flag_expiry_skip`.
- **The time is in the busy features and in the engine work no feature touches.** The clock's subsystem split, once
  it times days in the game, is the map for the 40 ms.
