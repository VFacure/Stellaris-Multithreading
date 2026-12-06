# Updating Stellaris Multithreading to a new Stellaris build

Stellaris updates often. The extension checks the exact `stellaris.exe` it is loaded into. On a build it does not know
it starts nothing, and the player sees one warning at launch saying the extension is off: the game runs normally, only
without the speedup. The same happens when any feature it was asked to start cannot start: all of it runs, or none.
Nothing ports on its own and nothing watches for updates; the owner decides whether to revert the game or port the
extension. This guide is how anyone, for example someone who forked this repository, ports the extension to the new
build. Most of the work is one command and a review of what it reports.

**The stable set.** A ported build's manifest also names its `stable` list: the features a stable release starts on
that build (`SMT_InitializeStable`, with no settings file). A build without the list is refused by the stable loader
(`tools/build.ps1 -Stable`), so a port adds it once the build's bench has passed, with the same features as the build
before unless the bench says otherwise.

[`VERSION_MAINTENANCE.md`](../VERSION_MAINTENANCE.md) holds the background: why addresses are never copied blindly, the
build-adapter design, and the record of every build ported so far.

## What never goes into the repository

The game's executable and its code belong to Paradox. The repository publishes what was learned about a build
(hashes, addresses, offsets, review decisions), never the game's bytes:

- `research/builds/<build id>/` is public: the manifest, the review, the port report and the recovery record.
- `research/private/` is git-ignored: executables, extracted routines, disassembly, routine diffs and fixtures. Every
  file in it is regenerated from the executables by the tools below, so a fresh clone does not need it.

A build id is the game version with underscores and the first 8 hex digits of the executable's SHA-256, for example
`4_6_1_9b78ebc2`.

## 1. Set up once

You need Windows 10 or 11 (64-bit), Git, Python 3.11 or later, PowerShell 7 (`pwsh`, which the porter's `--build` and
`--suite` call), and Stellaris from Steam. Then, from the repository:

```powershell
powershell -ExecutionPolicy Bypass -File tools\bootstrap.ps1
```

It creates `.venv` with the Python packages in `requirements.txt` (pefile, capstone, psutil, numpy) and downloads the
portable LLVM-MinGW compiler into `.tools\`. Nothing is installed system-wide.

## 2. Get both executables

The port compares the build the extension already supports (the *previous* build) with the new one.

- **The new executable** is the one Steam just installed: `<Steam library>\steamapps\common\Stellaris\stellaris.exe`.
- **The previous executable**, in this order:
  1. The extension's installer keeps a copy of every supported build it saw, in
     `Documents\Paradox Interactive\Stellaris\stellaris_mt_exe_archive\<build id>.exe`.
  2. Otherwise download it from Steam. Each `research/builds/<build id>/manifest.json` records the build's depot
     manifests under `executable.steam_depots`, for example
     `BuildID 26639410: 281991 4115377393055625901, 281992 8098094127569220956`. Open the Steam console
     (`steam://open/console` in a browser or the Run dialog) and type, for the depot that holds the executable:

     ```text
     download_depot 281990 281991 4115377393055625901
     ```

     Steam prints the folder it downloaded into; `stellaris.exe` is there. Check its SHA-256 against the manifest's
     `executable.sha256` before you use it (`Get-FileHash stellaris.exe`). Download the build's other depot the same
     way if `common\defines` is not already in that folder, and copy `common\defines` beside that `stellaris.exe`: one feature's test data is read from the
     game's defines file.

Put the previous executable anywhere outside the repository, or in `research\private\<previous build id>\exe\`, which
git ignores. Steam's `logs\content_log.txt` lists the depot manifests of every update ("finished update ... mounted
depots"): record the new build's line, because you will need it the next time the game updates.

## 3. Port in one command

The game is never started by any of this.

```powershell
.\.venv\Scripts\python.exe tools\port_new_build.py `
    --new-exe '<Steam library>\steamapps\common\Stellaris\stellaris.exe' `
    --version 4.6.2 --label 'Corona Borealis v4.6.2 (abcd)' `
    --old-build 4_6_1_9b78ebc2 --old-exe '<path to the previous stellaris.exe>' `
    --depots 'BuildID <n>: 281991 <manifest>, 281992 <manifest>' `
    --checks --fixtures
```

- `--old-build` is the newest folder in `research\builds\`.
- `--label` is the version text the launcher shows (`launcher-settings.json` beside the game has it).
- `--checks` runs every feature tool's check and discovery mode; `--fixtures` extracts each feature's test fixtures
  from the new executable.

It maps every routine of the previous build onto the new one by its instruction shapes and writes:

| File | What it is |
|---|---|
| `research\builds\<new id>\manifest.json` | The draft manifest: every address translated and re-measured. |
| `research\builds\<new id>\port_report.md` | Per section and per feature: `unique`, `review` or `changed`. |
| `research\private\<new id>\routine_diffs.md` | The instruction diff of every routine that changed (private). |
| `research\private\<new id>\*_discovery.json`, fixtures | What each feature tool found and extracted (private). |
| `tests\ported_addresses.json` | Where each fixture test's addresses moved, for the suite. |

A feature that is not `unique` is off in the draft, with the reason. Run this first pass before you write a
`review.json`: the review can take facts from the discovery reports it leaves in `research\private\<new id>\`.

## 4. Review the report

Open `port_report.md`. Every `review` and `changed` entry needs a decision; `unique` entries need none. For each, read
its routine in `routine_diffs.md`. A changed stretch is one of:

- **a source line number** (an assertion's line moved): harmless;
- **an operand**: a moved field or constant. The porter updates it when the routine's own diff proves the move, and
  lists it otherwise;
- **real code**: read it against what the feature does. If the feature's contract no longer holds, leave the feature
  off and write down why.

Record each decision in `research\builds\<new id>\review.json` (the format is in `VERSION_MAINTENANCE.md`, step 3, and
`research\builds\4_6_1_9b78ebc2\review.json` is a complete example), then run the step 3 command again. The porter
applies the review on top of the draft. Repeat until every feature is decided.

**Never make a build work by adding its hash to a list or copying the old addresses.** A matching routine is a lead;
the review is what makes it safe.

### Each feature's tool

Every feature has a tool in `tools\` that re-derives its facts from the executable alone; `--checks --fixtures` runs
them all. When a feature is `review` or `changed`, run its tool by hand, against the new executable and the draft:

- **check** (`--exe <exe> --manifest <manifest>`): compares the manifest's section with the instructions and exits 1
  on a difference;
- **write** (the same, plus `--write`): derives the section and puts it into the manifest. A tool named under
  `write_tools` in `review.json` owns its section, and the porter re-derives it on every run;
- **discovery** (`--output <report.json>`): writes what it found, for the review to take with `from_discovery`;
- **fixture** (`--fixture`): extracts the routines the feature's test runs into `research\private\<new id>\`.

The newest features and their tools:

| Feature | Tool | What it re-derives | Modes |
|---|---|---|---|
| `isqrt_exact` | `isqrt_sites.py` | Every inlined integer square root loop: its routine, its registers, its loop and exit addresses. | discovery (`--manifest --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `modifier_scan` | `modifier_scan.py` | The two modifier value lookups, checked against the reviewed instruction listing. | check, write, fixture (`--manifest --fixture <dir>`) |
| `resource_table_memo` | `resource_table_memo.py` | The two per-ship table passes and every routine their modifier steps reach. If the passes cannot be found from the manifest, give them with `--write --passes <upkeep pass>,<second pass>`. | check, write, fixture (`--manifest --fixture <dir>`) |
| `asset_read_ahead` | `asset_read_ahead.py` | The texture file load, and its open, length, read and close calls. | discovery (`--manifest --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `script_watch` | `script_watch.py` | The event trigger and event run routines, found from the engine's profiler strings. | discovery (`--expected-sha256 --output`), check, write |
| `combat_capture` | `combat_capture.py` | The combat step and every indirect call it reaches (`--roots` adds routines an earlier capture saw). | check, write |
| `map_end_guard` | `map_end_guard.py` | The parallel merge task's hash set walk and its insert routine. | check, write, fixture (`--fixture <manifest> --output <dir>`) |
| `fleet_hibernate`, `lod_cold_regions` | `fleet_hibernate.py`, on top of `ship_daily.py` and `logistics_cache.py` (cold regions read the logistics layout's fleet, system and owner chain) | The per-ship daily routines a sleeping ship skips, and fleet movement's "nothing to move" flag. | discovery (`--manifest --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `war_front_cadence` | none of its own | Nothing new: it reads the fleet registry, owner and combat record that `ship_daily.py` proves and the system chain that `logistics_cache.py` proves, so it ports with `ship_daily`, `logistics_class_cache` and `weekly_ai`. | none |
| `fleet_ceiling` | `fleet_ceiling.py` | The add-to-construction-queue command, the military buildable types, the used naval capacity field. | check, write, fixture (`--manifest --fixture <dir>`) |
| `spam_guard` | `spam_guard.py`, `spam_loops.py` | The guarded repair loops and their caps. | check, write, fixture (`--manifest --fixture <dir>`) |
| `fleet_prefetch` | `fleet_prefetch.py` | The micro update (found as `ship_step_skip.py` finds it), its third loop's call of the per-fleet micro step, its callee the movement routine and that routine's apply loop call, the movement apply and its fleet check (each of a reviewed shape), the instructions the relays rely on, the fleet id list and fleet table globals, and that nothing in either loop body writes the index, count or frame register. | discovery (`--expected-sha256 --output`), manifest (`--manifest <manifest> --write`), fixture (`--fixture <manifest> --output <dir>`) |
| `strike_target_lists` | `strike_target_lists.py` | The manager (strike_craft_speed's) and its one call of the pass, which reads no stack argument and writes at most six arguments' room above its home area; the two builders by the fleets' array counts they load; the search as the one routine calling both first, its frame, its vectors' every use (data and size read, capacity never), its C++ unwind map (the vector destructor alone) and its three frees; the target check by its lookup of its owner's fleet (in the builders' fleet table) and its search call; the pass's two loops passing the craft's owner; operator new behind the append's grow; every routine by its normalized shape. | discovery (`--expected-sha256 --output`), manifest (`--manifest <manifest> --write`), fixture (`--fixture <manifest> --output <dir>`) |
| `micro_prefetch` | `micro_prefetch.py` | The micro update (found as `ship_step_skip.py` finds it, of its reviewed shape), its engagement loop's call of the engagement update and its alive list loop's call of the push, the instructions the relays rely on (the loops' index and count, cursor and end, the fleet id list, the fleet and ship tables and their lookups), and that nothing in either loop body writes the registers the relays read. The ship loop's read-ahead rides on `ship_step_skip`'s serve run and needs nothing of its own. | discovery (`--expected-sha256 --output`), manifest (`--manifest <manifest> --write`), fixture (`--fixture <manifest> --output <dir>`) |
| `combat_map_lean` | `combat_map_lean.py` | The micro update (found as `micro_prefetch.py` finds it), its fifth fleet loop's call of the map's lookup and of the missile update and the lines between them, the lookup routine of its reviewed shape (the map's slots, mask and longest probe; slots of 0xc0 bytes), that the loop is the lookup's only caller and nothing takes its address, that the insert is called only from the third loop and its own rehash, and that every instruction naming the map lies in the micro update, the per-ship pass, the insert or a static initializer. Needs `combat_skip_empty`. | discovery (`--expected-sha256 --output`), manifest (`--manifest <manifest> --write`), fixture (`--fixture <manifest> --output <dir>`) |
| `daily_ship_prefetch` | `daily_ship_prefetch.py` | The daily update (the routine holding the one call of the serial ship update, which `fleet_hibernate.py` finds), its ship loop of the reviewed shape (the place in rdi, the count in r12, the list at [rbp + 0x4c0], the ship table lookup, the call of the ship update), and that nothing in the loop body writes rdi, r12 or rbp but the loop's own step. The fleet table and the fields come from the ship daily, weekly AI and fleet hibernate layouts. | manifest (`--manifest <manifest> --write`), discovery (`--manifest <manifest> --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `strike_craft_prefetch` | `strike_craft_prefetch.py` | The strike craft pass's per-item loop: the one routine chunk that loads the null craft (from `strike_craft_speed`'s section) with the reviewed loop, its root the task body a task thunk reaches, the body through the static's initialisation hashed whole, the lookups' reviewed lines and globals, and that nothing in the loop body or the initialisation it may branch to writes rbx, rsi or r12 but the loop's own step. | manifest (`--manifest <manifest> --write`), discovery (`--manifest <manifest> --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `tech_scan` | `tech_scan.py` | The research alternatives' scan (the one routine naming `technology_status.cpp` of the reviewed shape), its can-research check (the callee at its call), the daily refresh that calls it (one direct caller, itself called once, nothing pointing at either; with `--write` the clock's `day/countries` under `tick/day`), the three runs, that every path into the scan's loop passes the fork run, that the loop writes only its frame and stack arrays and calls only the check and the weight, and that the check writes only its stack with no tooltip and the profiler's flag clear. | discovery (`--expected-sha256 --output`), manifest (`--manifest <manifest> --write`), fixture (`--fixture <manifest> --output <dir>`) |
| `aura_apply_skip` | `aura_apply_skip.py` | The aura dispatcher (the micro update's callee, found from the micro update as `ship_step_skip.py` finds it), the per-fleet apply, its hash and the hash's inner routine (from their instruction shape), the two runs of the mid-routine hooks, the loop's globals, and the apply's no-op path for an unchanged fleet, proven on the instructions with the hash's purity. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `hangar_refill` | `hangar_refill.py` | On `ship_step_skip.py`'s micro update and step: the step's call of the hangar update and its context (ship, fleet, combat byte), the update and its capacity (each of a reviewed shape), that with the combat byte clear the update writes only its stack and the hangar's stock and launch progress, reads the hangar only below 0x30 and the context only at its combat byte, and calls only the modifier getter and the capacity, and that the capacity writes only its stack and calls nothing. | discovery (`--expected-sha256 --output`), manifest (`--manifest <manifest> --write`), fixture (`--fixture <manifest> --output <dir>`) |
| `ship_step_skip` | `ship_step_skip.py` | The micro update (the one caller of the per-ship pass, which loads the `UpdateShipParallel` string) and the per-ship step its loop calls (from their instruction shape), the two runs of the mid-routine hooks, the loop's globals, and the step's no-op path out of combat, proven on its instructions. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `strike_craft_speed` | `strike_craft_speed.py` | The strike craft manager and the per-craft update (from the `strike_craft.cpp` path and their instruction shape), the five runs of the mid-routine hooks, and the globals the two routines read. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `strike_craft_skip` | `strike_craft_skip.py` | The manager's loop head run and where it resumes (the head's next instruction and the loop's step), the target lookup and the distance the update calls (each of a reviewed shape that writes no memory but its result), and the update's null target. Needs the `strike_craft_speed` section. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `strike_angle_wrap` | `strike_angle_wrap.py` | The strike craft pass's per-craft body (around the wrap loops' exact bytes) and the loops' site, after proving that no branch lands inside them, that the period global has one writer storing 628400 (2B), and that the next instructions write rdx and the flags before reading them. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `fixed_sine` | `fixed_sine.py` | The engine's fixed-point sine series, by the hash of its 464 bytes, with its unwind data, the pair of products the rewrite copies, and proof that it is self-contained and that no branch or data names an address past its entry. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `inline_id_scan` | `inline_id_scan.py` | Every inlined id search loop by its exact shape (five distinct registers, `[A + D*4]` with no displacement, the jl closing the loop), each routine by its hash, no branch into the bytes the jump covers; any other shape is listed as refused. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `planet_icon_resources` | `planet_icon_resources.py` | The planet icons' update helper (from the `planet_map_icon` string through the icon's constructor and its maker's tail jump) and the icon's resources routine (the update's callee of the reviewed shape), the four runs of the mid-routine hooks, and the globals the two routines read. | discovery (`--expected-sha256 --output`), fixture (`--fixture <manifest> --output <dir>`) |
| `engine_task_threads` | `engine_task_threads.py` | The job system's start-up spawn routine (from the one routine naming "Spawning %d worker threads"), the routine it hands its pool to (the one callee that stores the pool global), the group resize and the pool global (from the engine's own `Threading.TaskThreadCount` console command), the normal group's count offset (from the resize's group switch) and its slots (from the routine that creates a worker), and the templated parallel-fors that read that count. | check, write, fixture (`--manifest --fixture <dir>`) |
| `ai_item_order` | `ai_item_order.py` | The AI dispatcher (the tick/ai phase's one call with its list, of the reviewed instructions), the frame-smoothing runner and its task body (through the job vtable's run thunk), every instruction that touches the list, the three switches, and every user of the index record (only the log-line builder reads it); `--write` writes the section, `--fixture` the dispatcher |
| `mega_scores` | `mega_scores.py` | The placement search (the mega_afford_cache section's find_best, of the reviewed shape), its scoring routine (its one call in the loop), the three asks at the reviewed calls (the two naming `megastructure.` with `.possible` and `.ai_weight`, and CanQueue of the cache's reviewed chain), every line the layout was read from, the fork run, the loop entered only through it, and the profiler flag and weight block shared with the component weights and the AI weight cache; `--write` writes the section, `--fixture` the two routines |
| `component_weights` | `component_weights.py` | The component weight (the one routine naming both `component_template.` and `.ai_weight`, of the reviewed shape) and the ship designer's best-component search (its one caller of the reviewed shape), every line the layout was read from, the three runs, the script profiler's flag, the weight block being the AI weight cache's, and the clock's parallel-for; `--write` writes the section, `--fixture` the two routines with their unwind data |
| `pass_grain` | `pass_grain.py` | The engine's range split (the one routine holding both magic divisor loads and a read of the job pool global, with the reviewed instructions) and its task wait (the one routine of the reviewed instructions calling the SwitchToThread import thunk), every call of the split with its mode, and which calls hand their descriptor only to code that sizes its tasks by the thread count (a runner's `idiv`/`cmovl` cap or a frame-smoothing loop's, after the call or in a callee there). | check, write, fixture (`--manifest --fixture <dir>`) |
| `ai_decisions_weekly` | `ai_decisions_weekly.py` | The decision planner (from the scorer naming "decision." and ".ai_weight"), its one call site, the minister's country getter against the weekly AI registry, and the country virtual that returns itself. | check, write, fixture (`--manifest --fixture <dir>`) |

Each tool's docstring states every fact it proves and how. For the other features, find the tool whose name matches the
feature or its manifest section; the porter's `FIXTURE_TOOLS`, `CHECK_TOOLS` and `DISCOVERY_TOOLS` list them all.

## 5. Build and test

```powershell
.\.venv\Scripts\python.exe tools\port_new_build.py <the same arguments> --adapters --build --suite
```

or the steps by hand:

```powershell
.\.venv\Scripts\python.exe tools\generate_build_adapters.py
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -OutputDirectory build-merged -ReleaseBuildId <new id>
powershell -ExecutionPolicy Bypass -File tools\test.ps1 -BuildId <new id> -FixtureDirectory research\private\<new id> -BuildDirectory build-merged
powershell -ExecutionPolicy Bypass -File tools\test.ps1 -BuildId <previous id> -FixtureDirectory research\private\<previous id> -BuildDirectory build-merged
```

The suite must pass in full on the new build **and** on every build still supported. A suite reads each build's
fixtures from `research\private\<build id>\`. A fresh clone has none for the builds you did not port yourself, so
regenerate them once from that build's executable, in its game folder with `common\defines` beside it (the tool only
reads the public manifest):

```powershell
.\.venv\Scripts\python.exe tools\refresh_build_fixtures.py --build <previous id> --exe '<that build''s stellaris.exe>' --checks
```

Then point the suite at them: `tools\test.ps1 -BuildId <id> -FixtureDirectory research\private\<id> -BuildDirectory build-merged`.
The suite's whole-start test (`tests/start_all_test.cpp`) also needs the build's own `stellaris.exe`: copy it, unchanged,
to `research\private\<id>\exe\` (any name ending in `.exe`; the test checks its SHA-256). It maps that
executable into the test and starts every feature of the newest settings file in `research\private\bench\ini\`
at once, so a clash between features shows in the suite. The test never runs the game.

## 6. Test in the game

Copy the three player files from `build-merged` (`winmm.dll`, `stellaris_mt.dll`, `stellaris_mt.ini`) next to
`stellaris.exe`, after backing up any you already have there. Then start the game normally:

1. Load a save (a copy, not an Ironman game you care about), unpause at the fastest speed, and let a few game months
   pass. Save, and load that save again.
2. `stellaris_mt.log` beside the game must end with `status 0 (ok)`, name the new build id, and list the features
   you expect on.
3. No new folder appears under `Documents\Paradox Interactive\Stellaris\crashes`.

To undo, close the game and delete the three files (or restore your backup).

## 7. Publish

1. Write `research\builds\<new id>\RECOVERY.md`: what changed, what was reviewed, and what was left off and why. The
   4.6.1 record is an example.
2. Add the build to the baseline table in `VERSION_MAINTENANCE.md` and to the supported builds in `README.md`, add a
   `CHANGELOG.md` entry, and bump `VERSION` (a new game build is a patch or minor version).
3. Check that nothing private is staged: `git status` must not list `research\private\`, any `.exe`, or any extracted
   `.bin`.
4. Commit and push. Make the release folder with
   `tools\package_release.ps1 -BuildDirectory build-merged -BuildId <new id>` (it refuses a build without a passing
   suite record) and attach its files to a GitHub release named for every game version it supports, for example
   "Stellaris Multithreading 1.2 for Stellaris 4.6.0, 4.6.1 and 4.6.2".

## When the port is not routine

A hotfix usually shifts routines without changing them, and the porter carries nearly everything. A larger update can
change a data layout or rewrite a routine. Then the report shows `changed` entries across several features. Each
feature's tool in `tools\` has a docstring explaining what it looks for, and `research\builds\<id>\RECOVERY.md` of an
earlier build shows how a feature was first found. Leaving a feature off for a build is always safe: the extension
runs the rest.
