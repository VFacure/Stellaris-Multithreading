# Changelog

Commits and bench results for every build are in [docs/dev/VERSIONING.md](docs/dev/VERSIONING.md).

## 1.0 (2026-12-11)

The stable release. It runs the same 82 features as 1.4.9, from one package for Stellaris 4.6.1 and 4.6.0, with no
settings file. When you update, replace both DLLs: the loader only starts a `stellaris_mt.dll` of its own version.

- Every launch writes `stellaris_mt_start.txt` to the game folder and shows it in a small console
  window. Closing that window doesn't close the game, and it doesn't steal focus. The report lists the game version,
  the mod version, both files' SHA-256 hashes, every feature's state and whether the mod is on. It has no paths or
  user names. If your game version isn't supported, or the mod didn't start, it tells you how to send the report to us.
- On a `stellaris.exe` we don't know yet (a game patch), the mod looks for every piece of game code its features
  need. It starts only if it finds all of it, exactly as we reviewed it. If anything is missing, it stays off and you
  get the usual warning. This takes under a second, downloads nothing and writes nothing to the game folder.
- `tools\port.py <stellaris.exe>` ports the mod to a new game build. Whatever it can't port goes into
  `PORT_REPORT.md` for review, and it leaves those features off, along with anything that depends on them. Run it
  again after each review decision.
- [CONTRIBUTING.md](CONTRIBUTING.md) explains how to port the mod to your own game version, by hand
  or with an AI agent ([docs/PORTING_FOR_AGENTS.md](docs/PORTING_FOR_AGENTS.md) is the agent's brief). There's a pull
  request checklist and issue forms for bugs and unsupported versions.
- A shorter README. The player's guide is now [docs/RELEASE_README.md](docs/RELEASE_README.md), the
  developer guides are in `docs/dev/` ([index](docs/README.md)), and [AI_DISCLOSURE.md](AI_DISCLOSURE.md) says how we
  use AI.
- `tools\package_release.ps1 -Stable` builds one package for every supported game build, and
  only from a DLL that passed the test suite on each. The suite's whole-start test no longer needs private files.
- Removed the features that were never on in a release: `ai_item_order` and `pool_wake_tree` (no gain),
  `combat_capture` (a logging tool, and the hardest thing to port), `lod_cold_regions` (never benched), and the country
  split (`research_split`, `piece_research`, `piece_projects`, `piece_diplomacy`, `piece_detection`, `ships_monthly`)
  with the code under it. A settings file that names one still loads; the name is ignored.

## Earlier versions

Test builds and pre-releases. Any GitHub releases they had are gone; their git tags remain (`v0.01`, `v1.1` to
`v1.3`, `v1.4.0` to `v1.4.9`).

### 1.4.9 (2026-12-06)

The build 1.0 ships.

- One fixed set of 82 features for 4.6.1 and 4.6.0, all on or all off, with no settings file. The fleet ceiling
  (4,000 naval capacity), the 10 fps cap while the game runs and the three tuned defines are built in.
- New: the engine's sine math without slow divisions (`fixed_sine`), the AI's megastructure site search on worker
  threads (`mega_scores`), memory read-ahead in the strike craft and daily ship loops, and leaner combat map lookups
  (`combat_map_lean`).
- A failed start names the feature that failed. Tried and dropped: waking worker threads as a tree, which gained
  nothing.

### 1.4.0 to 1.4.8 (2026-12-04 to 2026-12-06)

- Exact speed-ups: modifier lookups check four modifiers at a time (`modifier_scan`), integer square roots use the
  CPU's instruction (`isqrt_exact`), and ship upkeep steps reuse repeated results (`resource_table_memo`).
- More work on other cores. The engine's parallel passes use every hardware thread instead of only physical cores
  (`engine_task_threads`) and hand out smaller pieces of work (`pass_grain`). Strike craft speeds, idle ship steps,
  unchanged fleet auras, hangar refills, research options, ship designer weights and planet icon tables are worked out
  on worker threads and checked against the engine's own results. Several fleet and ship loops read memory ahead.
- AI empires at war plan weekly unless the war actually reaches them (`war_front_cadence`), and weigh decisions only
  on planning days (`ai_decisions_weekly`). In observer games every AI now counts as never having met a player.
- All or nothing: on an unknown game build, or if any feature can't start, nothing stays on and a warning shows at
  launch. The log says what failed, and every feature writes an activity line every 30 game days.
- Fixes: the engine race guards no longer depend on the `mimalloc_heap` setting, the script watch no longer crashes
  reading a freed name, and the log keeps the mod's start-up lines.
- Cut for buying nothing: `fleet_intel_cache`, `income_target_rounds`, `pop_jobs_single_pass`, `alloc_cache`,
  `pop_jobs_node_batch`, `flag_expiry_skip`, `opinion_cache` and `frame_day_batch`. `piece_projects` went off by
  default after it corrupted the heap in new games.

### 1.3 (2026-12-02)

- The fleet ceiling counts warships already queued and covers fleet template reinforcements, so AI empires no longer
  slip past 4,000 naval capacity.
- Idle AI fleets sleep (`fleet_hibernate`): ships at peace, with no orders and at full strength, update on their
  empire's weekday instead of every day.
- Crash fix for new modded games: the engine's id sets get their end marker back before they're walked
  (`map_end_guard`).

### 1.2 (2026-12-01)

- Fleet ceiling (`fleet_ceiling`): no country can start a new warship once it uses 4,000 naval capacity. Built ships
  stay, and ships that events spawn still appear.
- The spam guard also covers the engine's retry loops for names, species names and traits, and logs anything it sees
  spinning.
- The script watch (`script_watch`) logs the costliest events and the mods that add them.
- The [mod profiler](profiler/) is now part of this repository.

### 1.1 (2026-12-01)

- Stellaris 4.6.1 support, beside 4.6.0.
- `tools/port_new_build.py` ports the mod to a new game update.
- The installer keeps a copy of each supported `stellaris.exe` to port from later.

### 1.0 pre-release (2026-12-01)

The first public build, for Stellaris 4.6.0. It was published as 1.0; that release and its tag are gone, and the `v1.0`
tag now marks the stable release.

- Most of today's features, many of them re-implemented from stellaris-perf and stellaris-engine-fixes (see
  [CREDITS.md](CREDITS.md)).
- The spam guard (`spam_guard`) cuts engine work that loops without getting anywhere, starting with a spinning ethics
  repair.
- Fixes for modded load crashes, a crash at start-up with the loader, and a late-game crash in the colony monthly
  update. Crashes now leave a log and a dump.
- Multiplayer is refused: the mod switches itself off.

### 0.01 (2026-11-25)

The starting point: seven engine kernels for Stellaris 4.6.0 and a 4.4.6 prototype, picked by the exact executable
hash. Nothing had run in the game yet.
