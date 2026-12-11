# Stellaris Multithreading

A speed-up for **single-player Stellaris**: the late game runs about 2.3 times faster. On the project's benchmark, a
400-star late game with 52 mods, a game day took 299.2 ms instead of vanilla's 681.5.

More of the engine's daily work runs on your other CPU cores, the AI empires stop recomputing what has not changed, the
interface stops redrawing what nobody sees, and engine routines that repeat work for nothing are cut short. It changes
**no game file, no mod file and no save**: everything happens inside the running game.

- **Version 1.0, the stable release.** One fixed set of 82 features, with no settings to choose. Either all of it
  runs, or none of it does.
- **Works with Stellaris 4.6.1 and 4.6.0**, the Steam Windows 64-bit builds. On any other version it starts only if
  every piece of engine code it changes is the same code, only moved; otherwise it stays off and the game runs
  normally.
- **Single-player only.** When you open a multiplayer game it switches itself off until you restart the game.

| Game | Store and platform | `stellaris.exe` SHA-256 | Verified |
|---|---|---|---|
| Stellaris 4.6.1 (Corona Borealis, checksum 419c) | Steam, Windows | `9b78ebc26d2a11e08a9d19bd158cae23e3b01797eb96505c775311f375948c8f` | by us |
| Stellaris 4.6.0 (checksum 3d1a) | Steam, Windows | `6b23d65a93d2a96b1544fed649d1f383a23e84dbe31082ee25897ab4cef0971c` | by us |

Other stores (GOG, the Microsoft Store and Game Pass) ship their own builds of the game, and we haven't tested them.
Reports and ports for them are welcome. A build we cannot get ourselves is listed *verified by contributor*, from the
proofs its port attached.

Source, issues and the full documentation: <https://github.com/VFacure/Stellaris-Multithreading>.

## Install

1. Download the release. It holds `winmm.dll`, `stellaris_mt.dll`, this page (`RELEASE_README.md`) and
   `SHA256SUMS` (each file's SHA-256).
2. Put `winmm.dll` and `stellaris_mt.dll` in your Stellaris folder, next to `stellaris.exe`. On Steam that is the folder
   that opens from **Manage → Browse local files**.
3. Start the game the way you always do.

There is nothing to configure. To check that it runs, open `stellaris_mt.log` beside `stellaris.exe` after the game has
started: its `extension:` line says `status 0 (ok)`.

**Windows Defender** may flag a DLL that loads itself into a game. If it does, add an exclusion for `winmm.dll` and
`stellaris_mt.dll` only (Windows Security → Virus & threat protection → Manage settings → Exclusions → Add an
exclusion → File). Never exclude the whole folder, and don't turn Defender off.

## Update

- **To a newer release of this extension:** close the game and replace both DLLs with the new release's. Both must come
  from the same release. A `stellaris_mt.ini` left by an earlier version can be deleted: the stable release reads no
  settings file.
- **When Stellaris updates:** the extension does not update itself and downloads nothing. If the update only moved
  the engine code it changes, it finds that code and runs. If the update changed any of it, it stays off, the game
  runs exactly as without it, and a warning at launch says so (below). Please tell us, or port it yourself (*Your
  Stellaris version is not supported?*, below). You can keep playing in the meantime; the warning comes once per
  start.

## Uninstall

Close the game and delete `winmm.dll` and `stellaris_mt.dll` from your Stellaris folder, and every file there whose name
starts with `stellaris_mt` (its log, and any crash report or texture list it wrote). Nothing else was installed or
changed. Your saves are ordinary Stellaris saves: they load with or without the extension.

## All or nothing

When the game starts, the extension first checks whether `stellaris.exe` is one of the two builds above. On another
build it looks for every engine routine it changes, and goes on only if it finds each one byte for byte, only moved.
Then every feature checks, byte for byte, each engine routine it will change against the copy that was reviewed and
tested. If anything differs, or any one of the 82 features cannot start, none of them runs: the game runs exactly as
without the extension, and a warning tells you once at launch. You never play believing it is on when it is not, and
you never play with only part of it.

## The launch warning

If the extension does not start, a box titled **Stellaris Multithreading** appears once at launch:

> Stellaris Multithreading is off: *reason*.
>
> The game runs without it. stellaris_mt.log beside the game says more.

The console window and `stellaris_mt_start.txt` give the details: which features ran, and why one did not (The start
report, below).

Click OK and play: the game is plain Stellaris for that session. What each reason means:

| Reason | What happened | What to do |
|---|---|---|
| this version of the game is not one it was made for | Stellaris updated, or you play a beta or an older version. | See *Your Stellaris version is not supported?* below. |
| the game's code is not the code it was made for | Something changed the game's code: often another engine fix that also ships a `winmm.dll`, or a damaged game install. | Remove the other tool, or verify the game files in Steam. If it stays, report it. |
| not every part of it could start, so none of it runs | One feature could not install, so all stayed off. | Report it, with `stellaris_mt.log`. |
| it is for single-player games only | The game started in a multiplayer session. | Nothing: it is single-player only. |
| stellaris_mt.dll cannot be loaded | The file is missing, or an antivirus blocked it. | Put the file back from the release; see Windows Defender above. |
| stellaris_mt.dll and winmm.dll come from different versions | One file was updated and the other was not. | Replace both with the files of one release. |
| stellaris_mt.dll is not complete | The file is damaged. | Download the release again. |
| anything else | An error the extension could not recover from. | Report it, with `stellaris_mt.log`. |

## The start report

At every start the extension writes `stellaris_mt_start.txt` beside `stellaris.exe`, replacing the last one, even when
it stops early (a missing DLL, a DLL of another version, a game version it does not know). The file names the game's
version and its executable's SHA-256, the extension's version and `stellaris_mt.dll`'s SHA-256, one line per feature
(on or off, and how it was found or why not), the verdict, and where to send the file when something is off. It holds
no folder path and no user name.

The same text shows in a console window at launch. The window does not take the focus, and closing it, at any time or
with a key, never closes or stalls the game. To hide the window, set the environment variable `SMT_NO_CONSOLE=1`; the
file is still written.

## Reporting a problem

Open a [Bug or crash](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=bug_report.yml) issue on the project's [GitHub Issues](https://github.com/VFacure/Stellaris-Multithreading/issues) page and attach:

1. `stellaris_mt.log` from your Stellaris folder;
2. `stellaris_mt_start.txt` from the same folder (the extension writes it at every launch);
3. the warning's text, if one appeared;
4. your game version (shown on the main menu);
5. whether you play with mods, and which (or say "no mods").

If the game crashed, add `stellaris_mt_crash.log` and any `stellaris_mt_*.dmp` file from the same folder, the newest
folder in `Documents\Paradox Interactive\Stellaris\crashes\` and `Documents\Paradox Interactive\Stellaris\logs\error.log`,
and say roughly what was happening. A `.dmp` file holds part of the game's memory at that moment, so attach it only to
your issue. One test helps more than anything else: does it also crash without the extension? Move `winmm.dll` out of
the folder and try again.

## Your Stellaris version is not supported?

When a Stellaris update changes engine code the extension relies on, the warning says *this version of the game is
not one it was made for*, and the game runs without the extension until a release covers the new version.

- **Port it with your AI coding agent.** Anyone with an agent can port the extension to their own Stellaris version
  and open a pull request, and we'd rather you did: we can only build the versions we have. The project is at
  https://github.com/VFacure/Stellaris-Multithreading.
  - [CONTRIBUTING.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/CONTRIBUTING.md) shows how, and has a prompt to give your agent.
  - [docs/PORTING_FOR_AGENTS.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/PORTING_FOR_AGENTS.md) is the brief the agent reads first.
- **Can't port it? Tell us.** Open an [Unsupported Stellaris version](https://github.com/VFacure/Stellaris-Multithreading/issues/new?template=unsupported_version.yml)
  issue and attach `stellaris_mt_start.txt` from your Stellaris folder. The extension writes that file at every launch;
  it names your game version and the executable's hash.

We verify every port on that game version ourselves before it joins a stable release; the next stable release then
covers it.

## What you might notice

The stable release runs these exactly as measured. None of them can be changed in it.

- **No country starts a new warship once it uses 4,000 naval capacity or more**, you included (`fleet_ceiling`). Ships
  it already has stay, and science, construction and colony ships are never stopped. In ordinary games no country
  reaches it; it binds when a mod inflates AI economies. Your shipyard order is then not queued, nothing is spent, and
  `stellaris_mt.log` says why.
- **The map draws at most 10 frames a second while the game runs** (`render_cap`). Paused, in menus and while loading
  it draws at full speed.
- **Three engine settings are cheaper for every empire, yours included** (`define_tuning`): triggered modifiers update
  every 10 days instead of 5, automated fleets look for work every 60 days instead of 30, and pops change jobs at a
  threshold of 1.10 instead of 1.05. A mod that sets one of them keeps its own value.
- **The AI is not exactly vanilla's arithmetic.** AI empires plan on their own day of the week and keep some answers
  for a day, so their choices can differ slightly from vanilla's. They are as capable; your own empire is computed as
  in vanilla, apart from the three settings above and the fleet ceiling.
- **Your fleets' route lines and travel times on the map can lag by up to a quarter of a second**, and a tooltip can
  show what it showed a quarter of a second earlier.

## Safety

- **The exact game, the exact bytes.** The extension starts on the executables above (SHA-256 checked), or on another
  one only where it finds every routine it changes byte for byte, only moved; and every feature checks the engine code
  it changes before anything is changed (All or nothing, above).
- **What it never changes:** the game's files, your mods, your saves and your settings. Everything happens in memory
  while the game runs. Saves are written exactly as the game writes them.
- **Exact where it counts.** Work moved to other cores is checked against the engine's own result: the first passes
  and one in 64 after them let the engine compute too and compare, and the first difference sends that work back to
  the engine for the session, with a line in the log.
- **Tested.** Every feature is tested against the engine's own machine code, extracted from the game, before it ships,
  and the whole set is benchmarked in the game (Speed, below).
- **When something goes wrong,** the extension writes a crash report and a memory dump beside the game, so a crash can
  be traced.

## Limits

- **Single player only.** Multiplayer needs every player to compute exactly the same game, which the AI features
  deliberately do not.
- **Made for Stellaris 4.6.1 and 4.6.0.** A game update that changes any engine routine the extension relies on needs
  those routines found and reviewed again; until a release for it comes out, the extension stays off on it (The
  launch warning, above). An update that only moves the code is found at launch. You can help: see *Your Stellaris
  version is not supported?*, above.

## What it does

All 82 features run together. [FEATURES.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/FEATURES.md) lists each one with its test.

### More work on more cores

| Feature | What changes |
|---|---|
| `engine_task_threads` | The engine's parallel passes use every hardware thread, not only one per physical core. |
| `pass_grain` | Those passes hand out their work in finer pieces, so no core waits on one long piece. |
| `fleet_parallel_grain` | The ships' update gives each core one fleet at a time, so big fleets spread evenly. |
| `economic_batch` | The economy's parallel pass runs through a wrapper that balances its chunks. |
| `strike_craft_speed`, `strike_craft_skip` | Each strike craft's top speed, and whether its update has anything to do, are worked out on the other cores before the serial strike craft loop. |
| `ship_step_skip`, `hangar_refill` | Ships out of combat are checked on the other cores, and the serial ship loop skips the steps that would change nothing; carriers' hangars refill there too. |
| `aura_apply_skip` | Fleets whose auras did not change skip the aura update, compared on the other cores. |
| `planet_icon_resources` | The resource figures of the system view's planet icons are computed on the other cores. |
| `tech_scan` | The research options' availability checks run on the other cores. |
| `component_weights` | The ship designer's component scores are computed on the other cores. |
| `mega_scores` | The AI's megastructure placement scores its candidate systems on the other cores. |
| `offload_lean` | Work moved to other cores is handed back to the main thread with less waiting. |
| `save_split` | Parts of a save that are independent are written in parallel and joined in order; the save is the same. |

### The AI thinks less often, and only when it matters

| Feature | What changes |
|---|---|
| `weekly_ai` | Each AI empire plans on its own day of the week instead of every day. Your empire plans every day. |
| `war_front_cadence` | An AI empire at war plans daily only while the war reaches it (a battle, fleets facing an enemy across a border, or a war joined in the last 30 days). |
| `ai_unmet_monthly` | An AI empire that has not met any human player plans once a month. |
| `ai_decisions_weekly` | An AI empire weighs its decisions on its planning day, at war too; it still enacts at most one each time. |
| `weekly_jobs` | AI colonies reassign jobs on their empire's day of the week. |
| `research_cadence` | An AI empire's research speed is held between its planning days. |
| `pulse_spread` | AI empires' monthly and yearly pulse events fire on each empire's own day, not all on the 1st; each still fires once. |
| `ai_weight_cache`, `rule_cache`, `scripted_trigger_cache` | Inside one AI empire's update, a scripted weight, game rule or scripted trigger asked again for the same target gives its first answer. |
| `ai_threat_day_cache` | The AI's threat estimates are kept for the day, for AI empires only. |
| `ai_ship_regen_weekly` | A full-strength AI ship out of combat refreshes its repair rates weekly. |
| `fleet_hibernate` | Idle AI fleets sleep: a full-strength AI ship at peace with nothing to do updates on its empire's day. Any move, battle, damage or war wakes it; your ships never sleep. |
| `mega_afford_cache` | One AI megastructure placement search asks each affordability question once. |
| `path_day_cache`, `path_keep_days` | AI fleet paths are kept for the day, then until something on the route changes (borders, hyperlanes, storms, relations). |

### The engine does less work for the same result

| Feature | What changes |
|---|---|
| `modifier_scan` | Looking up a modifier's value checks four modifiers per step instead of one. |
| `flag_simd` | Flag checks scan eight flags per step. |
| `byte_compare`, `string_equal` | Byte and string comparisons use vectorised code. |
| `resource_scale`, `modifier_scratch`, `task_context` | Small engine helpers called millions of times re-implemented with less overhead. |
| `isqrt_exact` | Integer square roots (ship movement above all) use the processor's square root instead of a loop of divisions. Needs SSE4.1. |
| `fixed_sine`, `strike_angle_wrap` | The strike craft's angle maths uses multiplications in place of slow divisions and loops. |
| `resource_table_memo` | Ship upkeep tables reuse their result when every input repeats (ships of one design in one fleet). |
| `combat_no_copy`, `combat_skip_empty`, `combat_map_lean` | The ship update stops copying the combat table per ship, storing empty combat entries and looking up fleets that cannot be there. |
| `ship_exp_idle` | The daily experience routine returns at once on days no ship can gain experience. |
| `logistics_class_cache` | A fleet's logistics class is kept for one run of the economy's fleet pass. |
| `modifier_cascade_gate`, `modifier_coalesce`, `colony_monthly_batch` | Modifiers are rebuilt once instead of many times: children only when the parent changed, an AI empire once a day, a colony once per monthly update. |
| `mimalloc_heap` | New memory comes from the mimalloc allocator, faster with many threads. |
| `save_fast_writer`, `save_fast_format` | Save text and numbers are written by direct code; the save is byte for byte the same. |
| `fleet_prefetch`, `micro_prefetch`, `daily_ship_prefetch`, `strike_craft_prefetch` | The serial fleet, ship and strike craft loops ask for the memory of the next items a few items ahead, so they wait less. |
| `spam_guard` | An engine operation that repeats far beyond its normal rate without getting anywhere is cut to the fewest passes a day that keep it working: the ethics repair loop some mods make spin, and the engine's retry loops for names and traits. Each one is named in `stellaris_mt.log`. |

### A lighter interface

| Feature | What changes |
|---|---|
| `tick_batch` | At the fastest speed each frame runs more game ticks. |
| `render_cap` | While the game runs, the map redraws at most 10 times a second. |
| `galaxy_offscreen_skip` | Systems outside the visible part of the galaxy map are not prepared until you scroll to them. |
| `tooltip_cache` | A tooltip's text is kept for a quarter of a second while nothing it shows could have changed. |
| `cursor_path_cache`, `cursor_eta_throttle`, `route_line_throttle` | The cursor's "can move there" check, its travel time and your fleets' route lines refresh a few times a second instead of every frame. |
| `fleet_power_cache`, `fleet_upgrade_cache`, `fleet_reinforce_throttle` | Fleet power in the interface, and the fleet window's upgrade and reinforcement panels, refresh once a second. |
| `asset_read_ahead` | Textures the game loaded during earlier sessions are read again at the next start, on a background thread, so loading them later comes from memory. |

### AI and engine fixes

| Feature | What changes |
|---|---|
| `ai_colony_ships`, `ai_construction_ships` | Idle colony ships no longer stop the AI building more, and idle construction ships search wider for work. |
| `ai_boss_threat_floor` | The AI counts a hostile boss at least at its real fleet power. |
| `ai_opportunist_wars`, `ai_war_plan_check`, `ai_war_distance` | The AI weighs opportunist wars correctly, gives no score to wars the rules forbid it to declare, and judges distant war targets by the jumps beyond its range. |
| `ai_build_plan_keep`, `ai_build_plan_skip` | The AI's build plan lasts the month, and it passes over items it cannot order instead of stopping. |
| `ai_survey_monthly` | AI science ships retry systems they could not survey every month instead of once a year. |
| `numeric_resource_amount` | Resource totals above 2,147,483,647 no longer wrap round to negative. |
| `map_end_guard` | A crash in new modded games, where an engine task walks past the end of a damaged set, is prevented; each repair is logged. |
| `fleet_ceiling`, `define_tuning` | The fleet ceiling and the three cheaper engine settings (What you might notice, above). |

## Speed

Measured on one fixed benchmark, the same way for every version:

- the save: an observer game on Stellaris 4.6.1, 400 stars, at 2368.01.01, played with the 52 gameplay mods of a
  63-mod playset (the 11 visual-only mods off);
- one game year at the fastest speed, timed from 2368.03.01 (the first 60 days after loading are left out);
- an Intel i7-7700 (4 cores, 8 threads), low graphics, nothing else running;
- the figure is wall-clock time per game day. Vanilla is the same game with every speed-up off.

| | Time per game day | Faster than vanilla |
|---|---|---|
| Vanilla | 681.5 ms | 1.00x |
| **1.0 (this release: the features of 1.4.9)** | **299.2 ms** | **2.28x** |

With these features the game kept 455% of a CPU busy, four and a half of the machine's eight threads. In the same
year the AI empires' economies and technology matched vanilla's.

How each version moved the figure ([VERSIONING.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/VERSIONING.md) holds every row):

| Version | Time per game day | Faster than vanilla |
|---|---|---|
| 1.4.1 | 491 ms | 1.38x (vanilla 676 ms that run) |
| 1.4.2 | 443 ms | 1.54x |
| 1.4.3 | 404 ms | 1.69x |
| 1.4.4 | 348 ms | 1.96x |
| 1.4.6 | 343.2 ms | 1.99x |
| 1.4.7 | 327.2 ms | 2.08x |
| 1.4.8 | 305.8 ms | 2.23x |
| 1.4.9 | 299.2 ms | 2.28x |

**What to expect in your own game.** The gain grows with the size and age of the galaxy and with your CPU's core
count. The benchmark is an observer game, so features that hold back AI empires which have not met a human gain more
there than in a game you play. A game that spends most of its day in its mods' own scripts gains less, because those
scripts run on one thread; [profiler/](https://github.com/VFacure/Stellaris-Multithreading/tree/main/profiler) shows which mods those are.

## Credits

- **stellaris-perf** by Yidhar (MIT) and **stellaris-engine-fixes** by Anodarai (MIT): many features re-implement
  their ideas, credited one by one in [CREDITS.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/CREDITS.md).
- **MinHook** by Tsuda Kageyu (BSD 2-Clause) for the hooks, and **mimalloc** by Microsoft and Daan Leijen (MIT) for the
  allocator, with their licences in the repository.

Stellaris is a trademark of Paradox Interactive. This project is not affiliated with or endorsed by Paradox
Interactive. The project's own code is under the MIT licence.
