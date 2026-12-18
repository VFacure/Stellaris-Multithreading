# Changelog

The commit and bench result of each release are in [docs/dev/VERSIONING.md](docs/dev/VERSIONING.md).

## 1.0.1 (2026-12-18)

Adds Stellaris 4.6.2 (checksum 9281). The same two files work on 4.6.2, 4.6.1 and 4.6.0. Replace both with this
release's.

## 1.0 (2026-12-11)

The first release, for Stellaris 4.6.1 and 4.6.0 on Windows. Single player only. Install both DLLs from the same
release, because the loader won't start a mismatched pair.

- Parallel passes use every hardware thread and hand out smaller pieces of work.
- Strike craft speeds, carrier hangar refills, research options, ship designer weights, megastructure site scores and
  planet icon tables are worked out on worker threads, and checked against the engine's own results.
- Saves are written on several threads.
- AI empires plan once a week on their own weekday, daily while a war reaches them, and monthly until they meet a
  player. They weigh decisions only on planning days. Your own empire is computed every day.
- Idle AI fleets (at peace, no orders, full strength) update once a week.
- Faster byte and string comparison, modifier lookups, flag checks, square roots, sines, resource scaling, ship upkeep
  and save writing. Memory goes through mimalloc, and the fleet and ship loops read memory ahead.
- At the fastest speed a game day takes 2 frames instead of 5. The map draws at most 10 frames a second while the game
  runs, and off-screen systems are skipped.
- Tooltips, fleet power, upgrade costs and cursor paths are kept for a moment instead of rebuilt every frame.
- No country starts a new warship once it uses 4,000 naval capacity. Built ships stay, and ships that events spawn
  still appear.
- Three engine defines are raised unless a mod already changed them.
- AI fixes, many from stellaris-engine-fixes and stellaris-perf ([CREDITS.md](CREDITS.md)): war scoring, surveys, idle
  colony and construction ships, boss threats and build plans.
- Engine loops that spin without getting anywhere are capped. Crash fixes for new modded games, modded loads and the
  colony monthly update.
- All 82 features start together or not at all, and there's no settings file. On a game build it doesn't know, the mod
  starts only if it finds every piece of game code it changes, unchanged. Otherwise it stays off and warns you at
  launch.
- Switches itself off in multiplayer.
- `stellaris_mt_start.txt` is written at every launch, with the game and mod versions, both files' hashes and each
  feature's state, and shown in a console window that doesn't steal focus. It has no paths or user names.
- A crash leaves a log and a memory dump.
- `tools\port.py <stellaris.exe>` ports the mod to a new game build and lists what it couldn't port in
  `PORT_REPORT.md`. [CONTRIBUTING.md](CONTRIBUTING.md) and [docs/PORTING_FOR_AGENTS.md](docs/PORTING_FOR_AGENTS.md)
  cover porting with an AI agent, and there are issue forms and a pull request checklist.
- The [mod profiler](profiler/) ranks your mods by how much game time their scripts cost.

[FEATURES.md](FEATURES.md) lists every feature with its test.
