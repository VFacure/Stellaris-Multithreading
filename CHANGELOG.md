# Changelog

The commit and bench result of each release are in [docs/dev/VERSIONING.md](docs/dev/VERSIONING.md).

## 1.0 (2026-12-11)

The first release. One package for Stellaris 4.6.1 and 4.6.0 on Windows, single player only. Install both DLLs
together: the loader only starts a `stellaris_mt.dll` of its own version.

- More work on more cores. The engine's parallel passes use every hardware thread and hand out smaller pieces of work
  (`engine_task_threads`, `pass_grain`). Strike craft speeds, idle ship steps, unchanged fleet auras, hangar refills,
  research options, ship designer weights, megastructure site scores and planet icon tables are worked out on worker
  threads and checked against the engine's own results. Saves are written in parallel and come out identical.
- Less AI busywork. AI empires plan once a week on their own weekday, stay weekly at war unless the war reaches them
  (`war_front_cadence`), and plan monthly until they meet a player. They weigh decisions only on planning days
  (`ai_decisions_weekly`). Idle AI fleets sleep (`fleet_hibernate`): ships at peace, with no orders and at full
  strength, update on their empire's weekday. In observer games every AI counts as never having met a player. Your own
  empire is computed every day.
- Faster engine routines, same results. Byte and string comparison, modifier lookups four at a time
  (`modifier_scan`), integer square roots on the CPU's instruction (`isqrt_exact`), the sine series without slow
  divisions (`fixed_sine`), flag checks, resource scaling, save writing and ship upkeep steps (`resource_table_memo`).
  Memory goes through mimalloc, and the fleet and ship loops read memory ahead.
- A lighter UI. At the fastest speed a game day takes 2 frames instead of 5. The map draws at most 10 frames a second
  while the game runs, off-screen systems are skipped, and tooltips, fleet power, upgrade costs and cursor paths are
  kept for a moment instead of rebuilt every frame.
- A fleet ceiling (`fleet_ceiling`): no country starts a new warship once it uses 4,000 naval capacity. Built ships
  stay, and ships that events spawn still appear. Three engine defines are tuned unless a mod already changed them.
- AI and engine fixes, many from stellaris-engine-fixes and stellaris-perf (see [CREDITS.md](CREDITS.md)): war
  scoring, surveys, idle colony and construction ships, boss threats and build plans. The spam guard (`spam_guard`)
  cuts engine loops that spin without getting anywhere. Crash fixes for new modded games (`map_end_guard`), modded
  loads and the colony monthly update.
- All or nothing. The 82 features start together or not at all, and there's no settings file. On a `stellaris.exe` we
  don't know yet (a game patch), the mod looks for every piece of game code it changes and starts only if it finds all
  of it, exactly as we reviewed it. Otherwise it stays off and you get a warning at launch. In multiplayer it switches
  itself off.
- Every launch writes `stellaris_mt_start.txt` to the game folder and shows it in a small console window. Closing
  that window doesn't close the game, and it doesn't steal focus. The report lists the game version, the mod version,
  both files' SHA-256 hashes, every feature's state and whether the mod is on. It has no paths or user names. If your
  game version isn't supported, or the mod didn't start, it tells you how to send the report to us. A crash leaves a
  log and a memory dump.
- For contributors: `tools\port.py <stellaris.exe>` ports the mod to a new game build, and whatever it can't port goes
  into `PORT_REPORT.md` for review. [CONTRIBUTING.md](CONTRIBUTING.md) explains how to port to your own game version,
  by hand or with an AI agent ([docs/PORTING_FOR_AGENTS.md](docs/PORTING_FOR_AGENTS.md) is the agent's brief). There's
  a pull request checklist and issue forms for bugs and unsupported versions.
- The [mod profiler](profiler/) ranks your mods by how much game time their scripts cost.

[FEATURES.md](FEATURES.md) lists every feature with its test.
