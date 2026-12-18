# Porting to a new Stellaris build

Stellaris updates often, and the mod checks the exact `stellaris.exe` it's loaded into. On a build it doesn't know, it
starts nothing and the player sees one warning at launch saying the mod is off. The game runs normally, just without
the speed-up. The same happens if any feature it was asked to start can't start: all of it runs, or none.

Nothing ports by itself and nothing watches for updates. A maintainer decides whether to port or to tell players to
roll the game back. This page is how anyone, a fork included, does the port: mostly one command and a review of what
it reports. [`NEW_GAME_BUILD.md`](NEW_GAME_BUILD.md) has the order of work and the proof a stable release needs. This
page has the detail of each step.

A ported build's manifest also needs a `stable` list: the features a stable release starts on that build, with no
settings file (`SMT_InitializeStable`). The stable loader refuses a build without one. Add it once the build's bench
has passed, with the same features as the build before unless the bench says otherwise.

[`VERSION_MAINTENANCE.md`](VERSION_MAINTENANCE.md) has the background: why addresses are never copied, how a build's
knowledge is stored, and the supported builds.

## What never goes into the repository

The game's executable and its code belong to Paradox. The repo publishes what I learned about a build (hashes, addresses,
offsets, review decisions), never the game's bytes.

- `research/builds/<build id>/` is public: the manifest, the review, the port report and the recovery record.
- `research/private/` is git-ignored: executables, extracted routines, disassembly, routine diffs and fixtures. The
  tools below make all of it again from the executables, so a fresh clone doesn't need it.

A build id is the game version with underscores plus the first 8 hex digits of the executable's SHA-256, for example
`4_6_1_9b78ebc2`.

## 1. Set up once

You need Windows 10 or 11 (64-bit), Git, Python 3.11 or later, PowerShell 7 (`pwsh`, which the porter's `--build` and
`--suite` call) and Stellaris from Steam. Then, from the repository:

```powershell
powershell -ExecutionPolicy Bypass -File tools\bootstrap.ps1
```

It creates `.venv` with the packages in `tools/requirements.txt` (pefile, capstone, psutil, numpy) and downloads the
portable LLVM-MinGW compiler into `.tools\`. Nothing is installed system-wide.

## 2. Get both executables

The port compares the build already supported (the *previous* build) with the new one.

The new executable is the one Steam just installed: `<Steam library>\steamapps\common\Stellaris\stellaris.exe`.

For the previous executable:

1. If you installed the mod with `smt_install.exe`, it kept a copy of every supported build it saw in
   `Documents\Paradox Interactive\Stellaris\stellaris_mt_exe_archive\<build id>.exe`.
2. Otherwise download it from Steam. Each `research/builds/<build id>/manifest.json` records the build's depot
   manifests under `executable.steam_depots`, for example
   `BuildID 26639410: 281991 4115377393055625901, 281992 8098094127569220956`. Open the Steam console
   (`steam://open/console` in a browser or the Run dialog) and type this, for the depot that holds the executable:

   ```text
   download_depot 281990 281991 4115377393055625901
   ```

   Steam prints the folder it downloaded into, and `stellaris.exe` is there. Check its SHA-256 against the manifest's
   `executable.sha256` (`Get-FileHash stellaris.exe`) before you use it. One feature's test data comes from the game's
   defines, so if `common\defines` isn't in that folder, download the build's other depot the same way and copy
   `common\defines` next to that `stellaris.exe`.

Put the previous executable anywhere outside the repository, or in `research\private\<previous build id>\exe\`, which
git ignores.

Steam's `logs\content_log.txt` lists the depot manifests of every update ("finished update ... mounted depots"). Write
down the new build's line now: you'll need it next time the game updates.

## 3. Port in one command

None of this starts the game.

```powershell
.\.venv\Scripts\python.exe tools\port_new_build.py `
    --new-exe '<Steam library>\steamapps\common\Stellaris\stellaris.exe' `
    --version 4.6.2 --label 'Corona Borealis v4.6.2 (abcd)' `
    --old-build 4_6_1_9b78ebc2 --old-exe '<path to the previous stellaris.exe>' `
    --depots 'BuildID <n>: 281991 <manifest>, 281992 <manifest>' `
    --checks --fixtures
```

- `--old-build` is the newest folder in `research\builds\`.
- `--label` is the version text the launcher shows. `launcher-settings.json` next to the game has it.
- `--checks` runs every feature tool's check and discovery mode. `--fixtures` extracts each feature's test fixtures
  from the new executable.

It maps every routine of the previous build onto the new one by instruction shape, and writes:

| File | What it is |
|---|---|
| `research\builds\<new id>\manifest.json` | The draft manifest, with every address translated and measured again. |
| `research\builds\<new id>\port_report.md` | Per section and per feature: `unique`, `review` or `changed`. |
| `research\private\<new id>\routine_diffs.md` | The instruction diff of every routine that changed (private). |
| `research\private\<new id>\*_discovery.json`, fixtures | What each feature tool found and extracted (private). |
| `tests\ported_addresses.json` | Where each fixture test's addresses moved, for the suite. |

A feature that isn't `unique` is off in the draft, with the reason. Run this first pass before you write a
`review.json`, because the review can take facts from the discovery reports it leaves in `research\private\<new id>\`.

## 4. Review the report

Open `port_report.md`. Every `review` and `changed` entry needs a decision; `unique` entries don't. For each one, read
its routine in `routine_diffs.md`. A changed stretch is one of these:

- A source line number (an assertion's line moved). Harmless.
- An operand: a field or constant that moved. The porter updates it when the routine's own diff proves the move, and
  lists it otherwise.
- Real code. Read it against what the feature does. If the feature's contract no longer holds, leave the feature off
  and write down why.

Record each decision in `research\builds\<new id>\review.json` and run the step 3 command again. The porter applies
the review on top of the draft. Repeat until every feature is decided. The file's format is in
[`VERSION_MAINTENANCE.md`](VERSION_MAINTENANCE.md#the-review-file), and `research\builds\4_6_1_9b78ebc2\review.json` is a
complete example.

**Never make a build work by adding its hash to a list or copying the old addresses.** A matching routine is a lead.
The review is what makes it safe.

### Each feature's tool

Every feature has a tool in `tools\` that derives its facts again from the executable alone, and `--checks --fixtures`
runs them all. When a feature is `review` or `changed`, run its tool by hand against the new executable and the draft.
The modes:

- check (`--exe <exe> --manifest <manifest>`): compares the manifest's section with the instructions and exits 1 on a
  difference.
- write (the same plus `--write`): derives the section and writes it into the manifest. A tool listed under
  `write_tools` in `review.json` owns its section, and the porter derives it again on every run.
- discovery (`--output <report.json>`): writes what it found, for the review to take with `from_discovery`.
- fixture (`--fixture`): extracts the routines the feature's test runs into `research\private\<new id>\`.

The newer features and their tools:

| Feature | Tool | What it finds | Modes |
|---|---|---|---|
| `isqrt_exact` | `isqrt_sites.py` | Every inlined integer square root loop: its routine, registers, loop and exit addresses. | discovery (`--manifest --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `modifier_scan` | `modifier_scan.py` | The two modifier value lookups, against the reviewed instruction listing. | check, write, fixture (`--manifest --fixture <dir>`) |
| `resource_table_memo` | `resource_table_memo.py` | The two per-ship table passes and every routine their modifier steps reach. If it can't find the passes, give them with `--write --passes <upkeep pass>,<second pass>`. | check, write, fixture (`--manifest --fixture <dir>`) |
| `asset_read_ahead` | `asset_read_ahead.py` | The texture file load and its open, length, read and close calls. | discovery (`--manifest --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `script_watch` | `script_watch.py` | The event trigger and event run routines, from the engine's profiler strings. | discovery (`--expected-sha256 --output`), check, write |
| `map_end_guard` | `map_end_guard.py` | The parallel merge task's hash set walk and its insert routine. | check, write, fixture (`--fixture <manifest> --output <dir>`) |
| `fleet_hibernate` | `fleet_hibernate.py`, on top of `ship_daily.py` | The per-ship daily routines a sleeping ship skips, and fleet movement's "nothing to move" flag. | discovery (`--manifest --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `war_front_cadence` | none | Nothing new. It reads what `ship_daily.py` and `logistics_cache.py` prove, so it ports with `ship_daily`, `logistics_class_cache` and `weekly_ai`. | none |
| `fleet_ceiling` | `fleet_ceiling.py` | The add-to-construction-queue command, the military buildable types and the used naval capacity field. | check, write, fixture (`--manifest --fixture <dir>`) |
| `spam_guard` | `spam_guard.py`, `spam_loops.py` | The guarded repair loops and their caps. | check, write, fixture (`--manifest --fixture <dir>`) |
| `fleet_prefetch` | `fleet_prefetch.py` | The micro update's call of the per-fleet micro step, the movement routine and its apply loop, the movement apply and its fleet check, and the instructions the relays rely on. Checks nothing in either loop body writes the index, count or frame register. | discovery (`--expected-sha256 --output`), manifest (`--manifest <manifest> --write`), fixture (`--fixture <manifest> --output <dir>`) |
| `micro_prefetch` | `micro_prefetch.py` | The micro update's engagement loop and alive list loop, and the instructions the relays rely on. The ship loop's read-ahead rides on `ship_step_skip` and needs nothing of its own. | discovery (`--expected-sha256 --output`), manifest (`--manifest <manifest> --write`), fixture (`--fixture <manifest> --output <dir>`) |
| `combat_map_lean` | `combat_map_lean.py` | The micro update's fifth fleet loop, the map lookup (slots of 0xc0 bytes) and the missile update, and that the loop is the lookup's only caller. Needs `combat_skip_empty`. | discovery (`--expected-sha256 --output`), manifest (`--manifest <manifest> --write`), fixture (`--fixture <manifest> --output <dir>`) |
| `daily_ship_prefetch` | `daily_ship_prefetch.py` | The daily update's ship loop (the routine `fleet_hibernate.py` finds), and that nothing in the loop body writes rdi, r12 or rbp but the loop's own step. | manifest (`--manifest <manifest> --write`), discovery (`--manifest <manifest> --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `strike_craft_prefetch` | `strike_craft_prefetch.py` | The strike craft pass's per-item loop (from `strike_craft_speed`'s section), and that nothing in it writes rbx, rsi or r12 but the loop's own step. | manifest (`--manifest <manifest> --write`), discovery (`--manifest <manifest> --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `tech_scan` | `tech_scan.py` | The research alternatives' scan, its can-research check and the daily refresh that calls it, and that the loop and the check write only their own frames. | discovery (`--expected-sha256 --output`), manifest (`--manifest <manifest> --write`), fixture (`--fixture <manifest> --output <dir>`) |
| `aura_apply_skip` | `aura_apply_skip.py` | The aura dispatcher, the per-fleet apply and its hash, and the apply's no-op path for an unchanged fleet. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `hangar_refill` | `hangar_refill.py` | The micro step's hangar update and its capacity, and that out of combat they write only the hangar's stock and launch progress. | discovery (`--expected-sha256 --output`), manifest (`--manifest <manifest> --write`), fixture (`--fixture <manifest> --output <dir>`) |
| `ship_step_skip` | `ship_step_skip.py` | The micro update (from the `UpdateShipParallel` string), the per-ship step, and the step's no-op path out of combat. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `strike_craft_speed` | `strike_craft_speed.py` | The strike craft manager and the per-craft update (from the `strike_craft.cpp` path). | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `strike_craft_skip` | `strike_craft_skip.py` | The manager's loop head, the target lookup and distance, and the update's null target. Needs the `strike_craft_speed` section. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `strike_angle_wrap` | `strike_angle_wrap.py` | The per-craft body around the angle wrap loops, and that the period global has one writer storing 628400. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `fixed_sine` | `fixed_sine.py` | The engine's fixed-point sine series, by the hash of its 464 bytes, and that it's self-contained. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `planet_icon_resources` | `planet_icon_resources.py` | The planet icons' update helper (from the `planet_map_icon` string) and the icon's resources routine. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `engine_task_threads` | `engine_task_threads.py` | The job system's spawn routine (from "Spawning %d worker threads"), the group resize and pool global, and the parallel-fors that read the thread count. | check, write, fixture (`--manifest --fixture <dir>`) |
| `mega_scores` | `mega_scores.py` | The megastructure placement search and its scoring routine. | check, write, fixture (`--manifest --fixture <dir>`) |
| `component_weights` | `component_weights.py` | The component weight and the ship designer's best-component search. | check, write, fixture (`--manifest --fixture <dir>`) |
| `pass_grain` | `pass_grain.py` | The engine's range split and task wait, and which calls of the split size their tasks by the thread count. | check, write, fixture (`--manifest --fixture <dir>`) |
| `ai_decisions_weekly` | `ai_decisions_weekly.py` | The decision planner (from the scorer naming "decision." and ".ai_weight"), its call site and the minister's country getter. | check, write, fixture (`--manifest --fixture <dir>`) |

Each tool's docstring lists every fact it proves and how. For the other features, find the tool named after the
feature or its manifest section. The porter's `FIXTURE_TOOLS`, `CHECK_TOOLS` and `DISCOVERY_TOOLS` list them all.

## 5. Build and test

```powershell
.\.venv\Scripts\python.exe tools\port_new_build.py <the same arguments> --adapters --build --suite
```

Or the steps by hand:

```powershell
.\.venv\Scripts\python.exe tools\generate_build_adapters.py
pwsh -File tools\build.ps1 -OutputDirectory build-merged -ReleaseBuildId <new id>
pwsh -File tools\test.ps1 -BuildId <new id> -FixtureDirectory research\private\<new id> -BuildDirectory build-merged -ReportPath research\private\<new id>\validation_build-merged.json
pwsh -File tools\test.ps1 -BuildId <previous id> -FixtureDirectory research\private\<previous id> -BuildDirectory build-merged -ReportPath research\private\<previous id>\validation_build-merged.json
```

The suite must pass in full on the new build and on every build still supported. Keep `-ReportPath` as shown: the
packager looks for each build's record at `research\private\<id>\validation_<build folder>.json`.

A fixture test that fails only on the new build, with an access violation or an engine function it did not provide,
usually builds a stand-in object with the old layout: a moved field, virtual slot or type id. Add the build's moves to
`tests/engine_layout.hpp`, from its routine diffs (`research\private\<new id>\routine_diffs.md`), and have the test
take the value through it. Check each moved value against the routine that reads it. Never change what a test
expects just to make it pass: where the engine's behaviour changed, the test reads the new rule from the engine's own
bytes, as `tests/engine_task_threads_test.cpp` does for the worker count.

The suite reads each build's fixtures from `research\private\<build id>\`. A fresh clone has none for builds you didn't
port yourself, so make them once from that build's executable. Run it in that build's game folder, with
`common\defines` next to the executable; the tool reads only the public manifest:

```powershell
.\.venv\Scripts\python.exe tools\refresh_build_fixtures.py --build <previous id> --exe '<that build''s stellaris.exe>' --checks
```

The whole-start test (`tests/start_all_test.cpp`) also needs each build's own `stellaris.exe`. Copy it unchanged to
`research\private\<id>\exe\` (any name ending in `.exe`; the test checks its SHA-256). The test maps that executable
and starts every feature the bench runs on that build at once: the release set plus the features held back for
evidence or profiling, as `smt_settings <id> <file> --bench` writes them. A clash between features shows up there. The
test never runs the game.

## 6. Test in the game

Back up any mod files already next to `stellaris.exe`, then copy the three player files from `build-merged` there:
`winmm.dll`, `stellaris_mt.dll` and `stellaris_mt.ini`. Start the game normally.

1. Load a copy of a save (never an Ironman game you care about), unpause at the fastest speed and let a few game
   months pass. Save, and load that save again.
2. The `extension:` line of `stellaris_mt.log` next to the game must say `status 0 (ok)`. `stellaris_mt_start.txt` must
   name the new build id and show the features you expect.
3. No new folder appears under `Documents\Paradox Interactive\Stellaris\crashes`.

To undo, close the game and delete the three files, or put your backup back.

## 7. Publish

1. Write `research\builds\<new id>\RECOVERY.md`: what changed, what was reviewed, and what was left off and why. The
   4.6.1 record is a good example.
2. Add the build to the table of supported builds in
   [`VERSION_MAINTENANCE.md`](VERSION_MAINTENANCE.md#supported-builds) and in `README.md`, add a `CHANGELOG.md` entry,
   and bump `VERSION`. A new game build is a patch or minor version.
3. Check that nothing private is staged. `git status` must not list `research\private\`, any `.exe` or any extracted
   `.bin`.
4. Commit and push, then release it as a patch release
   ([`MAINTENANCE.md`, How to cut a patch release](MAINTENANCE.md#how-to-cut-a-patch-release)). Package with
   `tools\package_release.ps1 -BuildDirectory build-merged -Stable` ([`NEW_GAME_BUILD.md`, step 10](NEW_GAME_BUILD.md#10-publish)),
   which refuses a build without a passing suite record, and name the GitHub release for every game version it
   supports, for example "Stellaris Multithreading 1.0.1 for Stellaris 4.6.0, 4.6.1 and 4.6.2".

## When the port isn't routine

A hotfix usually shifts routines without changing them, and the porter carries nearly everything. A bigger update can
change a data layout or rewrite a routine, and then the report shows `changed` entries across several features. Each
feature's tool has a docstring that says what it looks for, and an earlier build's `research\builds\<id>\RECOVERY.md`
shows how a feature was first found. Leaving a feature off on a build is always safe: it drops out of that build's
stable set, and the rest runs.
