# Stellaris Multithreading

**A native engine extension that makes late-game Stellaris run faster: from about 1.2x faster in a vanilla game to
about 3.4x faster in a heavily modded one.**

It is a DLL that loads with the game and improves the engine from the inside: more of the daily work runs on your other
CPU cores, the AI empires stop recomputing what has not changed, the interface stops redrawing what nobody sees, and a
handful of engine operations that repeat for nothing are cut short. It changes no game file, no mod file and no save.

- **Stellaris 4.6.1 (Corona Borealis, 419c) and 4.6.0 (3d1a)**, the Steam Windows 64-bit builds. The exact executable is
  checked.
- **Single player.** In a multiplayer session it switches every feature off by itself.
- **On by default, nothing to configure.** Everything 1.3 ran is still on, and 1.4's additions are on too. Three
  settings start off: `piece_projects` (a race with the engine during new games), and `research_split` and
  `piece_diplomacy` (no measurable gain, and the same kind of risk). Each can be turned on in `stellaris_mt.ini`.

**Find which mods slow your game:** [profiler/](profiler/) is a separate tool in this repository. It runs the game's own
script profiler and ranks your mods, and their scripts, by the game time they cost.

**Stellaris updated and the extension switched itself off?** [docs/UPDATING.md](docs/UPDATING.md) shows how to port
it to the new build yourself, from a fresh clone: mostly one command and a review of what it reports.

## Speed

Measured with the project's own sitting kit: the same save, the same game days, at the fastest speed, once with the
game as it ships and once with the extension. The figure is wall-clock time per game day.

| Game | Without | With | Faster |
|---|---|---|---|
| Vanilla (one small content mod), 2352 save, 10 years | 706.5 s | 580.5 s | **1.22x** |
| Vanilla, the same save, the first 3,553 days of a 50-year run | 687.7 s | 508.5 s | **1.35x** |
| 61 mods, 2260 save, 220 days, before the spam guard | 1.583 s a day | 1.403 s a day | 1.13x |
| 61 mods including Ethics and Civics Classic, 2260 save, 220 days | 1.583 s a day | 0.462 s a day | **3.43x** |

**In short: from about 1.2x to about 3.4x faster.** A vanilla game gains 1.22x to 1.35x, and more as the galaxy fills
(each game year of the 50-year run was 1.24x to 1.43x faster). A heavily modded game spends most of its day in the
mods' own scripts, which run on one thread, so the general features gain less there. The large gain on the 61-mod
game comes from the spam guard: one of those mods makes the engine's ethics repair loop 1,000 times a day for nothing,
and the guard cuts that to two passes.

## Install

Download the release, then put its three files in your Stellaris folder, next to `stellaris.exe`. On Steam that is the
folder that opens from **Manage → Browse local files**.

| File | What it is |
|---|---|
| `winmm.dll` | The loader. Windows loads it with the game, and it starts the extension. |
| `stellaris_mt.dll` | The extension itself. |
| `stellaris_mt.ini` | The settings: most features on; the ones that start off are listed under [Every feature](#every-feature). |

Start the game the way you always do. Each start writes `stellaris_mt.log` beside the game; its last line says
`status 0 (ok)` when the extension is running.

**Windows Defender** may flag a DLL that loads itself into a game. If it does, add an exclusion for `winmm.dll` and
`stellaris_mt.dll` only (Windows Security → Virus & threat protection → Manage settings → Exclusions).

**Uninstall:** close the game and delete `winmm.dll`, `stellaris_mt.dll`, `stellaris_mt.ini` and `stellaris_mt.log`.
Nothing else was installed or changed. `RELEASE_README.md` is the player's page that ships with the release.

## Safety

- **The exact game, the exact bytes.** The DLL starts only on the executable it was built for (SHA-256 checked), and
  each feature checks the bytes of every engine routine it hooks against the reviewed copy before it hooks anything.
  On any other version, or any difference, that feature stays off and the game runs unmodified.
- **What it never changes:** the game's files, your mods, your saves and your settings. Saves made with it load without
  it, and the other way round. Everything happens in memory while the game runs.
- **Exact where it counts.** The parallel work runs on a safety net: each result is checked, and anything that would
  touch shared game state is thrown away and redone the engine's way. Your own empire is computed exactly as vanilla.
- **Tested.** A full suite of standalone tests runs every feature against the engine's own machine code, plus in-game
  runs: 10 years of a vanilla late game and 15 years of a 61-mod game without a crash.
- **When something goes wrong,** the DLL writes a crash report and a minidump beside the game, so a crash can be traced.

## Limits

- **Single player only.** Multiplayer needs every player to compute exactly the same game, which the AI and caching
  features deliberately do not.
- **Stellaris 4.6.1 and 4.6.0 only.** A new game version needs its routines found and reviewed again
  (`VERSION_MAINTENANCE.md`, "When Stellaris updates"). Until then the extension stays off on it.
- **The AI is not exactly vanilla's.** AI empires plan on their own weekday and keep some answers for a day, so their
  choices can differ slightly from vanilla. They are as capable; the player's empire is untouched.
- **No country builds past 4,000 naval capacity** (`fleet_ceiling`, on by default), you included. It only binds when a
  mod inflates AI economies: in a 75-year test game with 63 mods and no AI-bonus mod, no country reached it. When it does,
  your shipyard order is simply not queued and nothing is spent; `stellaris_mt.log` says why. Set `naval_capacity = 0`
  under `[fleet_ceiling]` to turn it off.
- **The map draws at most 10 frames a second while the game runs** (`render_cap`). Paused, in menus and while loading
  it draws at full speed. Set `render_cap = off` if you prefer a smooth map to speed.
- **Three engine settings are tuned for every empire, yours included** (`define_tuning`): triggered modifiers update
  every 10 days instead of 5, automated fleets search for work every 60 days instead of 30, and pops change jobs at a
  slightly higher threshold. Set `define_tuning = off` for vanilla's values.

## If your modded game is slow

Play until it gets slow, close the game, and send `stellaris_mt.log` (it is beside `stellaris.exe`). The extension
counts the engine work that mods most often make spin, for every empire, planet and call site, every game day. When
something repeats without getting anywhere, the log says what it is, where, how many times, and whether it was cut.
Example:

```
spam_guard name_unique 2026-12-01 18:41:03 day 40: call site 0x6b2f31 tripped after 1000 tries today in calls that ran out; cut to 2 tries a call
```

In `stellaris_mt.ini`, under `[spam_guard]`, `cut = off` makes it watch and write only: the game then runs exactly as
without it. `detect = off` silences those lines. Details: `research/Spam Guard.md`, sections 7 and 8.

Send `stellaris_mt_script.log` too. Every 30 game days it lists the events that cost the game the most per day, by
time and by how often they run, each with the mod that defines it and its Workshop id. An event near the top of the
"runs" list is usually an on_action or a polled event doing the same work over and over. It only watches. To name the
mods it reads, and never writes, your playset's event files once at start-up. Under
`[script_watch]`, `top` sets how many events each list shows, `every_days` how often it writes, and `sampled = 1`
adds the sampled section (off by default). It cannot see
decisions, technologies or AI weights, nor tell whether a run changed anything. Details: `research/Script Watch.md`.

## Every feature

Each row is one setting in `stellaris_mt.ini` (`name = on` or `off`). All are on unless the row says otherwise.
`FEATURES.md` lists the same features with their bits and test groups.

### More work on more cores

| Setting | What it changes | How it helps |
|---|---|---|
| `save_split` | The parts of a save that can be written independently are written in parallel and joined in order. | Saving and autosaving pause the game for less time; the save file is the same. |
| `fleet_parallel_grain` | The ships' micro update hands one fleet per work item to the engine's thread pool. | The cores share the work evenly instead of one core getting a long run of big fleets. |
| `economic_batch` | The economy's parallel loop runs through a wrapper that can tune its chunk size. | Lets the engine's own parallel economy pass balance better. |

### The AI thinks less often, and only when it matters

| Setting | What it changes | How it helps |
|---|---|---|
| `weekly_ai` | Each AI empire plans on its own day of the week instead of every day. Empires fighting a war, and your empire, still plan daily. | Spreads the heaviest AI work across the week. |
| `war_front_cadence` | An AI empire at war plans daily only while the war reaches it: one of its fleets fights, or meets another empire at war across a border, or it joined a war, in the last 30 days. Otherwise it keeps the rhythm of an empire at peace, for planning, jobs, research and idle ships. | Long wars with no fighting stopped the weekly savings for every empire in them; late in a big game that is most of them. |
| `ai_unmet_monthly` | An AI empire that has not met any human player plans once a month. | Far-away empires stop costing a planning pass every week. |
| `weekly_jobs` | AI colonies reassign jobs on their empire's weekday. | Job shuffling, a large daily cost, runs a seventh as often for the AI. |
| `research_cadence` | Holds an AI empire's research speed between its weekdays. | Nothing on Stellaris 4.6: the game itself recomputes research speed only once a month. |
| `pulse_spread` | The monthly and yearly pulse events of AI empires fire on each empire's own day instead of all on the 1st. | No lag spike on the first of the month and year; each pulse still fires once. |
| `ai_weight_cache` | Inside one AI empire's update, a scripted weight is computed once per weight and target. | The AI stops asking the same question many times in one update. |
| `rule_cache`, `opinion_cache` | Inside one AI update, game rules and one empire's opinion of another are computed once. | Same: repeated questions answered from the first answer. |
| `scripted_trigger_cache` | Inside one AI update, a scripted trigger asked again for the same target returns its first answer. | Mods' heavy triggers run once per update instead of many times. |
| `ai_decisions_weekly` | An AI empire weighs its decisions only on the days an empire at peace plans (its weekday, or once a month if it has not met you), at war too. It still enacts at most one decision each time. | Weighing every decision on every planet, a large script cost in modded games, stops running daily for empires at war. |
| `ai_threat_day_cache` | The AI's system threat sums are kept for the day, for AI empires only. | Threat estimates stop being recomputed for every decision. |
| `ai_ship_regen_weekly` | A full-strength AI ship out of combat refreshes its repair rates weekly. | Thousands of idle ships stop recomputing a rate they cannot use. |
| `fleet_hibernate` | Idle AI fleets sleep: a full-strength ship of an AI fleet at peace (or in a war with no front), with nothing to move and out of combat, runs its daily update and repair on its empire's weekday. Any move, battle, damage or war wakes it that day; your ships never sleep. A drive cooldown or timed effect on such a ship can end up to six days late. | Big AI navies sitting in port stop costing a full update every day. |
| `mega_afford_cache` | One AI megastructure placement search asks each affordability question once. | Cuts a search that repeated the same check for every candidate system. |
| `fleet_intel_cache` | One fleet automation search answers intel lookups from tables built once. | Nothing on Stellaris 4.6: automated fleets' searches no longer ask that lookup. |
| `income_target_rounds` | The AI's income target loop counts its later rounds instead of running them; the result is the engine's own. | Same answer, a fraction of the work. |

### The engine stops doing work twice

| Setting | What it changes | How it helps |
|---|---|---|
| `spam_guard` | An engine operation that repeats far beyond its normal rate without reaching its goal is cut to the fewest passes a day that keep it working. It covers the ethics repair loop that some mods make spin, and the engine's four "try again" loops for names, species names and traits, which leave through the engine's own fallback when cut. Each one found spamming gets a line in `stellaris_mt.log`; `cut = off` only watches. | Removes the largest single cost in a heavily modded game. |
| `modifier_cascade_gate` | When a country's modifiers are rebuilt, its planets and fleets are invalidated only if the result changed. | Avoids rebuilding thousands of child modifiers for nothing. |
| `modifier_coalesce` | An AI country whose modifiers are marked dirty many times in a day is rebuilt once. | One rebuild instead of dozens. |
| `colony_monthly_batch` | During a colony's monthly update, its modifier refreshes are held and made once at the end. | The monthly colony pass stops refreshing the same colony again and again. |
| `pop_jobs_single_pass` | The second of two back-to-back pop-job passes in the colony update is skipped. | The engine ran the same assignment twice in a row. |
| `pop_jobs_node_batch` | Two forced modifier rebuilds after a pop promotion are left to the next reader. | Rebuilds happen once, when something actually needs them. |
| `flag_simd`, `flag_expiry_skip` | Flag checks scan eight ids per step, and containers with no timed flag skip the daily flag update. | Flags are everywhere in scripts; both are pure savings. |
| `modifier_scan` | Looking up a modifier's value on a ship, planet, pop or country checks four modifiers per step instead of one, with the same answer. | Heavily modded games carry long modifier lists, and fleet upkeep alone looks them up for every ship. |
| `byte_compare`, `string_equal` | The engine's byte and string comparisons use vectorised code with the same results. | Faster string work everywhere (11 to 41% on string equality). |
| `resource_scale`, `modifier_scratch`, `task_context` | Small engine helpers re-implemented with the same results and less overhead. | Hot routines called millions of times get cheaper. |
| `combat_no_copy` | The ship update passes the combat table itself instead of copying it for every ship. | Large battles stop copying arrays per ship. |
| `combat_skip_empty` | Empty combat entries are not stored. | Less bookkeeping for fleets that are not fighting. |
| `ship_exp_idle` | The daily experience routine returns at once on days no ship can gain experience. | Exact, and skips a daily pass over every ship. |
| `logistics_class_cache` | A fleet's logistics class answer is kept for one run of the economy's fleet pass. | Upkeep for large navies costs less. |
| `path_day_cache`, `path_keep_days` | AI fleet paths are kept for the day, then across days until something on the route changes (borders, hyperlanes, storms, relations). | Pathfinding for AI fleets, a big late-game cost, runs far less often. |
| `alloc_cache` | Each thread keeps its last freed large blocks and hands them out again. | Fewer trips into the memory allocator, and the memory is still warm in the cache. |
| `mimalloc_heap` | The game's memory allocator is replaced by mimalloc for new blocks. | A faster, multithread-friendly allocator for the whole engine. |
| `piece_projects` | **Off by default.** The special projects piece of each AI empire's daily update runs for every empire on the worker threads. | A race with the engine during new games: a situation ended on a worker changes modifiers in a set the engine writes from other threads, and under the Windows heap new games crashed with heap corruption. |
| `research_split` | **Off by default.** On the one day a month the game computes research, the AI empires' research speed is computed for all of them at once, on the worker threads. | No measurable gain: the game does this work only once a month. |
| `piece_diplomacy` | **Off by default.** The diplomacy piece of each AI empire's daily update runs for every empire on the worker threads. | Unproven against a race with the engine (federation law votes reach the same engine path as the projects piece), for no measurable gain. |
| `save_fast_writer`, `save_fast_format` | Save text and numbers are written by direct code instead of the generic runtime routines; the save is byte for byte the same. | Faster saves and autosaves. |
| `define_tuning` | Three engine settings get cheaper values in memory: how often triggered modifiers update, how often automated fleets search, and how readily pops change jobs. A mod that sets them keeps its values. | Less periodic work, with no file changed. |

### A lighter interface

| Setting | What it changes | How it helps |
|---|---|---|
| `tick_batch` | At the fastest speed, each frame runs the game ticks up to the next AI or day tick instead of two. | More simulation per frame. |
| `frame_day_batch` | At the fastest speed, a frame runs ticks up to the next day boundary before it draws, so each day reaches the interface once. | The interface pass, about half the main thread's day, runs once per day instead of twice. |
| `render_cap` | While the game runs, the screen redraws at most 10 times a second. Paused it draws at full speed. | More of each second goes to the simulation. |
| `galaxy_offscreen_skip` | Systems outside the visible part of the galaxy map are not prepared until you scroll to them. | Big galaxies cost less to draw. |
| `tooltip_cache` | A tooltip's text is kept while nothing it shows could have changed. | Hovering stops rebuilding tooltips every frame. |
| `cursor_path_cache`, `cursor_eta_throttle`, `route_line_throttle` | The cursor's "can move there" check, its travel-time path and your fleets' route lines are refreshed a few times a second instead of every frame. | Moving the mouse over the map stops costing pathfinding work. |
| `fleet_power_cache`, `fleet_upgrade_cache`, `fleet_reinforce_throttle` | Fleet power in the interface, and the fleet window's upgrade and reinforcement panels, refresh once a second. | The fleet manager stops recomputing every fleet every frame. |

### AI and engine fixes

| Setting | What it changes |
|---|---|
| `ai_colony_ships`, `ai_construction_ships` | Idle colony ships no longer stop the AI building more, and idle construction ships search wider for work. |
| `ai_boss_threat_floor` | The AI counts a hostile boss at least at its real fleet power. |
| `ai_opportunist_wars`, `ai_war_plan_check`, `ai_war_distance` | The AI weighs opportunist wars correctly, scores 0 for wars the rules forbid it to declare, and judges distant war targets by the jumps beyond its range. |
| `ai_build_plan_keep`, `ai_build_plan_skip` | The AI's build plan lasts the month, and it passes over items it cannot order instead of stopping. |
| `ai_survey_monthly` | AI science ships retry systems they could not survey every month instead of once a year. |
| `numeric_resource_amount` | Resource totals above 2,147,483,647 no longer wrap round to negative. |
| `asset_read_ahead` | The textures the game loaded on demand in earlier sessions (ships, planets, portraits, effects) are read again at the next start on a background thread, so loading them later comes from memory instead of the disk. At most 2 GB per start. Pictures are the game's own, unchanged. Each minute, `stellaris_mt.log` gets a line with the time spent loading textures on the main thread. |
| `resource_table_memo` | Each ship's upkeep and second resource tables remember the step that applies their economic category's modifiers, when the inputs repeat (ships of one design in one fleet). Every input is compared in full, and a ship that carries a modifier one of its category's triggered modifiers waits for always runs the engine, so the numbers are the engine's. |
| `isqrt_exact` | The engine's integer square roots (ship movement above all) use the processor's square root instead of a loop of 64-bit divisions. The result is bit for bit the same, so nothing in the game changes. Needs SSE4.1. |
| `map_end_guard` | Before an engine task walks its small id sets, a set whose end marker was overwritten gets it back, so the walk cannot run past the set (a crash in new modded games). Each repair is logged. |
| `fleet_ceiling` | No country (an AI empire, you, a Fallen Empire, a crisis, anyone) can start a new warship once it uses 4,000 naval capacity or more. Ships it already has stay; science, construction and colony ships are never stopped. Set the number, or 0 for off, under `[fleet_ceiling]` in `stellaris_mt.ini`. Mods that hand the AI huge economies (for example a mod's "hard" AI difficulty) can otherwise build fleets that cost several seconds a month. In games without such a mod no country reaches it. |

### Finding the slow mod

| Setting | What it does |
|---|---|
| `script_watch` | Counts every event's trigger checks and runs, and their time, and writes the costliest per game day to `stellaris_mt_script.log`, each with its mod and Workshop id. It only watches; 15 to 30 ns per event call. It reads, never writes, the playset's event files once at start-up to name the mods. |

## Building from source

Windows, with the project's pinned toolchain:

```powershell
powershell -ExecutionPolicy Bypass -File tools\bootstrap.ps1     # the compiler and Python environment
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -OutputDirectory build-merged
powershell -ExecutionPolicy Bypass -File tools\test.ps1 -BuildId 4_6_0_6b23d65a -BuildDirectory build-merged -FixtureDirectory research\private\4_6_0_6b23d65a
powershell -ExecutionPolicy Bypass -File tools\package_release.ps1 -BuildDirectory build-merged
```

The tests read fixtures extracted from your own copy of the game (`tools/extract_*.py`); no game file is in this
repository. `TESTING.md` explains every test, `PROFILING.md` the measuring kit, `VERSION_MAINTENANCE.md` how a new
game version is supported, and `research/` holds the evidence behind each feature.

**Maintaining it:** [docs/MAINTENANCE.md](docs/MAINTENANCE.md) is the runbook for after a release: porting to a new
Stellaris build, triaging a player's logs, cutting a patch release, and which features need an A/B test before they change.

## Credits

- **stellaris-perf** by Yidhar (MIT) and **stellaris-engine-fixes** by Anodarai (MIT): many features re-implement
  their ideas, credited one by one in `CREDITS.md`.
- **MinHook** by Tsuda Kageyu (BSD 2-Clause) for the hooks, and **mimalloc** by Microsoft and Daan Leijen (MIT) for the
  allocator, both in `third_party/` with their licences.

Stellaris is a trademark of Paradox Interactive. This project is not affiliated with or endorsed by Paradox
Interactive. The project's own code is under the MIT licence (`LICENSE`).
