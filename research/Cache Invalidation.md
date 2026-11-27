# Cache invalidation on load and new game (I8, second half)

M-66 (Melchior), 2026-11-27. Build `4_6_0_6b23d65a`. Static analysis and standalone tests only: Stellaris was not
launched or injected into. B-34 (`research/Lifecycle Robustness.md`) covers the lifecycle itself. This note covers the
state the DLL keeps across calls, which a load or a new game in the same process could turn stale.

## Result

- **Seven features could serve an old game's answer after a load at the same day count.** In the same process, a new
  game can reuse the old game's addresses and ids. Each of the seven is fixed, and a test that simulates such a load
  shows it now asks the engine:
  - the threat day cache;
  - the modifier coalescer;
  - the idle-fleet spans (`ai_colony_ships`, `ai_construction_ships`);
  - research cadence;
  - research split;
  - the four country pieces;
  - ships monthly.
- **One signal for "game state replaced": the game epoch** (`src/game_epoch.hpp`). Every listening feature stamps or
  empties its state by it.
- **Every other feature is safe by construction,** with the reason below: its state lives inside one call, update,
  search, run or pass, or for under a second, or it keeps no state of its own.

## The game epoch

One counter, starting at 1. It moves:

| Event | How it is seen | Proof |
| --- | --- | --- |
| A save loads | The load's key handler `0x2e3850`, the game state's virtual two slots after the gamestate writer. A save's reader calls it once per top-level key. It names "Invalid open player event!" and compares 37 of the writer's 124 section key tokens | `tools/game_epoch.py` |
| A new game | Galaxy generation `0xa99530`, the one routine that names "Generating World! Specified Seed: ". It calls `0xa9a970`, which holds the direct pathfinding table build at `0xa9abc0` | `tools/game_epoch.py` |
| A date going backwards | Every listening read of the day goes through `game_day_key` | `tests/game_epoch_test.cpp` |
| Another game state object | `game_day_key` compares the game state global with the object it saw last | `tests/game_epoch_test.cpp` |

Both routines are detoured by naked entries: one locked increment, then the engine's routine, with every argument
register, the stack arguments and the return value untouched. The detours go in whenever one listening feature is on
and the build offers them (`extension.cpp`, `epoch_listeners`). A build without them still has the last two rules. The
two are the only detours on those routines (`tools/hook_overlaps.py`), and Balthazar's load fixup hook (`0x2e7910`, the
path epoch) is a different routine.

A cache keeps an answer under `game_day_key` = (epoch << 32) | (day + 1), or empties itself when `game_epoch()`
differs from the epoch its contents belong to. Moving the epoch too often is always safe: a cache only loses answers.

## Verdict per feature

**fixed** = the feature now listens to the game epoch, with a simulated-load test. **safe** = the reason in the last
column holds.

| Feature | State kept across calls, and its key | Verdict | Why, and the evidence |
| --- | --- | --- | --- |
| `ai_threat_day_cache` | Per-thread table, by (system id, country id, mode), stamped with the day | **fixed** | Stamped with the day key. `threat_cache_test` case 3b: same day, objects and ids, another world; the engine answers |
| `modifier_coalesce` | Settlements by node address and day | **fixed** | The map is emptied when the epoch moves. `modifier_coalesce_test`: same node and day after a load is rebuilt, not deferred |
| `ai_colony_ships`, `ai_construction_ships` | Idle spans by fleet id; they restarted only on a date going backwards | **fixed** | The spans are emptied when the epoch moves. `ai_mid_fixes_test`: a load at day 300, later in time, with reused ids: every fleet starts again |
| `research_cadence` | Kept values by status address, country id and day; emptied on a date going backwards | **fixed** | Also emptied when the epoch moves. `research_cadence_test` case 6b: a held empire computes after a load on the same day |
| `research_split` | The values computed ahead and the pass, by day | **fixed** | Both by day key. `research_split_test`: after a load the old game's values are not served |
| `piece_research`, `piece_projects`, `piece_diplomacy`, `piece_detection` | The pass by day; the countries already run ahead, by address | **fixed** | The pass by day key, so a new game on the same day runs its own pass. `country_pieces_test`: a load mid-day; every piece runs once in the new game |
| `ships_monthly` | The pass by day; the fleets already updated, by address | **fixed** | As the pieces. `ships_monthly_test`: a load mid-day; every fleet is updated once in the new game |
| `path_day_cache`, `path_keep_days`, `cursor_eta_throttle`, `route_line_throttle` | Paths by fleet, owner tables and day | safe | Balthazar's path epoch moves on the load fixup, the table builder and every rebuilder; memos are bound to the object and registry (B-34). `path_cache_test` lifecycle cases |
| `fleet_power_cache`, `fleet_upgrade_cache` | GUI answers by fleet, ships and day, for at most 1000 ms | safe | A load takes longer than the age limit, and no GUI frame asks during one; the day is in the key too |
| `tooltip_cache` | The tooltip text, for at most 250 ms | safe | As above |
| `cursor_path_cache` | The cursor's answer, for at most 500 ms | safe | As above |
| `galaxy_offscreen_skip` | A set of map entry addresses skipped off screen | safe | It is only looked up for the entry the engine hands it now, and it writes only to that live entry. A reused address costs one extra refresh, never a write to a remembered pointer |
| `ai_weight_cache`, `rule_cache`, `opinion_cache`, `scripted_trigger_cache` | Answers inside one country's AI update, on one thread | safe | Emptied at the end of each update |
| `mega_afford_cache` | Answers inside one placement search | safe | The cache lives on the search's own frame of hooks |
| `fleet_intel_cache` | Answers inside one search, by depth | safe | Thread-local, emptied when the outermost search returns |
| `logistics_class_cache` | Answers inside one pass, by generation | safe | A new generation each run; older answers are never used |
| `colony_monthly_batch`, `pop_jobs_node_batch`, `pop_jobs_single_pass`, `economic_batch`, `flag_simd`, `flag_expiry_skip`, `modifier_cascade_gate`, `income_target_rounds` | State inside one call or pass (thread-local) | safe | Nothing outlives the call |
| `weekly_ai`, `weekly_jobs`, `ai_unmet_monthly`, `ai_survey_monthly`, `ai_war_distance`, `pulse_spread`, `ship_exp_idle`, `ai_ship_regen_weekly`, `ai_boss_threat_floor`, `ai_opportunist_wars`, `ai_war_plan_check`, `ai_build_plan_keep`, `ai_build_plan_skip` | None of their own | safe | Each decides from the date and the engine's own objects, which a load replaces with the save's |
| `tick_batch`, `render_cap`, `fleet_reinforce_throttle`, `combat_skip_empty`, `combat_no_copy`, `fleet_parallel_grain` | Frame or call state, or an in-place patch | safe | No game data is kept |
| `define_tuning` | The vanilla values of the tuned defines | safe | Defines belong to the process, not the game state; a load does not reload them |
| `alloc_cache`, `mimalloc_heap` | Memory blocks | safe | Blocks have no game meaning; foreign blocks go to the engine's own routines |
| `save_fast_writer`, `save_fast_format`, `save_split` | Per save; `save_split`'s verified state | safe | The verified state is about the writer's behaviour, not the game's data |
| `byte_compare`, `string_equal`, `resource_scale`, `numeric_resource_amount`, `task_context`, `modifier_scratch` | None, or thread-local slots inside one call | safe | Pure, or the engine's own thread-local data |
| `task_trace`, `fleet_trace`, `country_write_watch` | Logs | safe | Observers and the injector-only diagnostic |
| The per-country random streams (`country_rng`, used by the splits) | Stream state by country id | safe | A stream continues across a load, which changes random draws, never an answer; cross-load determinism is not a goal |

## What was not shown

- **No real load.** The two routines are proven from the instructions, and the epoch from model loads. That the load's
  key handler runs on every load path (the menu's load, an autosave reload, Ironman) is a reading of the code. The
  sitting's three loads are the live check: session C, B and A each load `smt_sitting` in a new process. A load inside
  one process is the case this note fixes, and the sitting does not make one.
- **Hot-join and multiplayer loads** are outside the product (single-player only; the multiplayer latch turns
  everything off).
