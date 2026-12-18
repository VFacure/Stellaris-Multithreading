# A new game build

What to do when Stellaris updates, from the first warning to a stable release that covers the new build. Each step
names its command. [`UPDATING.md`](UPDATING.md) has the detail behind each one.

Nothing here starts the game except the in-game test (step 8) and the bench (step 9).

The *stable set* is the fixed list of features a stable release starts on a build: the `stable.features` list in
`research/builds/<id>/manifest.json`. All of them start, or none do. A *build id* is the game version with underscores
plus the first 8 hex digits of the executable's SHA-256, like `4_6_1_9b78ebc2`.

The mod knows each supported build by its executable's hash. On any other executable it tries
[self-location](#self-location). If that finds the whole stable set, it starts as usual. If not, nothing starts, the
player gets one warning at launch, and `stellaris_mt.log` names each feature it couldn't find, with the routine and the
reason.

## What a game update invalidates

Everything the mod knows about a build is keyed to its executable's SHA-256, so a new executable invalidates all of it. Each
piece has one tool that derives it again:

| What | Where it lives | Derived again by |
|---|---|---|
| The build id and the executable's hash | `research/builds/<id>/manifest.json`, `executable` | `tools/port_new_build.py` |
| Each reviewed routine: address, size, SHA-256, external references | the manifest's sections | the porter translates them; each feature's tool proves them (step 4) |
| The original bytes of each patched window | the manifest's sections | the porter reads them again |
| Where the defines are stored | the manifest's `defines`, and sections that name a define | the porter, by each define's category and name |
| Struct offsets and constants the code reads | the manifest's sections; the `*_shape` constants in `src/` | the porter flags each one that moved; the feature's tool derives it again |
| The build adapter the DLL is compiled with | `src/adapters/<id>/adapter.generated.hpp`, `src/adapters/feature_spans.generated.hpp` | `tools/generate_build_adapters.py` |
| The stable set | the manifest's `stable.features` | by hand, after the bench (step 9) |
| The test fixtures (extracted routines, private) | `research/private/<id>/` | `port_new_build.py --fixtures`, `tools/refresh_build_fixtures.py` |
| The addresses the fixture tests call | `tests/ported_addresses.json` | the porter |
| The layouts of the fixture tests' stand-in objects (fields, virtual slots, type ids) | `tests/engine_layout.hpp` | by hand, from the routine diffs (step 5 of UPDATING.md) |
| The feature table | `FEATURES.md` | `tools/features_table.py` |

Some features read a struct offset as a constant (a `*_shape` namespace in the header), pinned by the tool's reviewed
lines. When an update moves it, the tool refuses, and the fix touches the feature's source as well as the manifest.

## Self-location

An update often leaves most of the code the stable set needs unchanged, just moved. For each reviewed build with a
stable set the release ships a plan, `research/builds/<id>/self_locate.json.gz`, written by `tools/self_locate.py`. It lists each
routine every stable feature needs, as hashes of the routine's bytes with the address fields zeroed: RIP-relative
displacements, call and jump targets outside the routine, image-relative displacements and relocated pointers. Two
other fields may differ because the change is proven harmless: a thread-local slot offset, which must map one to one
across every routine, and a source line number passed to the engine's diagnostics.

On an unknown executable the stable start (`SMT_InitializeStable`, `src/self_locate.cpp`) looks for each routine whose
bytes hash the same and whose address fields all point, consistently, at the counterparts of what they pointed at in
the reviewed build. It never guesses. A routine with two candidates it can't tell apart counts as not found, and a
reference that maps two ways makes every routine behind it unusable. One stable feature not found, and nothing starts.

The log names each plan it tried. Here the executable was 4.6.0 itself, treated as unknown: the 4.6.1 plan missed 25
features, the 4.6.0 plan found everything, and the stable set started.

```
self-location: the stable set of 4_6_1_9b78ebc2 on game executable 6b23d65a93d2a96b: 58 of 83 rows found (7 through a TLS offset or a source line), 701 routines located, 230 ms
self-location: the stable set of 4_6_0_6b23d65a on game executable 6b23d65a93d2a96b: 83 of 83 rows found (0 through a TLS offset or a source line), 769 routines located, 210 ms
```

When no plan finds everything, the next lines name each feature the newest plan missed:

```
self-location: ai_colony_ships not found: its bytes differ from the reviewed build's (routine game_epoch.load_key at 0x2e4000 of 4_6_1_9b78ebc2)
```

Each of those is a feature the port must review (step 4), and the routine named is where to start reading. To get the
same report offline for any executable, run `tools\self_locate.py locate --build <reviewed id> --exe <stellaris.exe>`.

## The order of work

### 1. Size the port

Run the triage first. It writes nothing.

```powershell
.\.venv\Scripts\python.exe tools\port_triage.py --new-exe '<new stellaris.exe>' --old-exe '<previous stellaris.exe>'
```

- Without `--old-exe` it answers in seconds: which reviewed routines still hash the same at their own address. If all
  of them do, the code didn't move (a repack or a data-only hotfix), and the port is the porter's translation with no
  review.
- With `--old-exe` it pairs every routine by its instruction shape, using the porter's own map, and lists each feature
  as `changed`, `review` or `unique`, naming the changed routines. The `changed` features are the work.

The tool's docstring describes both passes.

### 2. Set up and get both executables

Follow [`UPDATING.md`, step 1](UPDATING.md#1-set-up-once) and [step 2](UPDATING.md#2-get-both-executables). The
previous executable must hash to its manifest's `executable.sha256`.

### 3. Port

Run [`UPDATING.md`, step 3](UPDATING.md#3-port-in-one-command): `tools/port_new_build.py ... --checks --fixtures`. It
writes the draft manifest, `port_report.md`, the routine diffs (private) and the fixtures.

A contributor with only the new executable can run `tools/port.py <stellaris.exe>` instead, which does steps 3 and 5
in one go. Self-location ports the stable set from the newest plan, and the porter adds the other features if it has
the previous executable (`--old-exe`, or the archived copy). `research/builds/<id>/PORT_REPORT.md` lists each feature
as ported or NEEDS REVIEW, with its routine and first difference. A feature it can't port is left off along with every
feature that needs it, and the manifest keeps only the sections the rest read (`trim` in
`tools/generate_build_adapters.py`), so the generator accepts it. The full draft stays in
`research/private/<id>/draft_manifest.json`. It applies `review.json`, so run it again after each decision.

Use one porter per build, not both: on Windows `port_report.md` and `PORT_REPORT.md` are the same file.

### 4. Review every row that isn't `unique`

See [`UPDATING.md`, step 4](UPDATING.md#4-review-the-report). For each `review` or `changed` feature:

1. Read its routines in `research/private/<new id>/routine_diffs.md`.
2. Run its tool by hand in check mode, then in write mode
   ([`UPDATING.md`, each feature's tool](UPDATING.md#each-features-tool)). A tool that refuses names the reviewed line
   that no longer holds.
3. Record the decision in `research/builds/<new id>/review.json` and run step 3 again.

A feature whose contract no longer holds stays off on the new build, with the reason in `review.json`.

### 5. Regenerate

```powershell
.\.venv\Scripts\python.exe tools\generate_build_adapters.py
.\.venv\Scripts\python.exe tools\features_table.py
```

### 6. Build and run the suites on every supported build

See [`UPDATING.md`, step 5](UPDATING.md#5-build-and-test). The suite must pass on the new build and on every build
still supported, each with its own fixtures and its own executable in `research\private\<id>\exe\` (the whole-start
test maps it).

### 7. Write the stable set

Add `stable.features` to the new build's manifest: the previous build's list, minus any feature that stayed off in step
4. Regenerate (step 5) and build again.

Every build also makes the stable loader, `winmm_stable.dll`, which reads no settings file, starts exactly the stable
set, and refuses a build without a `stable` list. The suite's loader test runs it. Start the whole set together once
with the whole-start test (`tests/start_all_test.cpp`) and a settings file that turns on exactly that set.

### 7b. Write the self-location plan

A build with a stable set also gets a plan. A later unknown build can then be matched against it, and the build itself,
treated as unknown, proves self-location in the suite's self-location test.

```powershell
.\.venv\Scripts\python.exe tools\self_locate.py plan --build <new id> --exe research\private\<new id>\exe\stellaris.exe
```

The plan must find every row on its own executable: the tool prints `83 of 83 rows resolve`, or the count of your set.
Commit the plan. `tools\build.ps1` generates `src/adapters/self_locate.generated.hpp` from the plans, newest build
first, before it compiles (run `tools\self_locate_header.py` to do it by hand). The build stops if an adapter holds a
value it can't place (an address in no row of the plan, a value derived from two routines, or a byte string it can't
read back from the found code), and the message names it.

### 8. Test in the game

Follow [`UPDATING.md`, step 6](UPDATING.md#6-test-in-the-game) with the stable package's files.

### 9. Bench

Run one year of the canon save with the stable set, by the rules in
[`DIRECTION.md`, How to test](../DIRECTION.md#how-to-test). A feature stays in the stable set only while it pays for
itself by [the rule in `DIRECTION.md`](../DIRECTION.md#how-to-find-speed). If one doesn't, take it out of the set and
bench again.

### 10. Publish

Follow [`UPDATING.md`, step 7](UPDATING.md#7-publish). The stable package comes from the normal build of step 7:

```powershell
powershell -ExecutionPolicy Bypass -File tools\package_release.ps1 -BuildDirectory build-merged -Stable
```

Its `winmm.dll` is the stable loader, and there's no settings file. One package covers every build with a stable set,
so it needs a passing suite record on each of them, and its readme names them all.

## Before a stable release

A port is ready for a stable release when all of this holds. Put the evidence in the release's commit message.

- Every feature in the stable set is decided: `unique` in the port report, or `review.json` records why it's safe. No
  feature is in the set because its hash was copied.
- Every feature tool passes on the new manifest (`--checks` in step 3, or each tool's check mode).
- The suite passes on every supported build, old and new. The validation records are in `research/private/<id>/`.
- The whole stable set starts together on the new executable (the whole-start test with exactly that set).
- Self-location holds on every supported build: the suite's self-location test passes on each (each plan gives the
  reference matcher's answer and the reviewed addresses, the build's own plan finds every row in under a second, and
  one changed byte makes it refuse).
- The game runs. The `extension:` line near the top of `stellaris_mt.log` reads `status 0 (ok)`.
  `stellaris_mt_start.txt` names the new build (`supported: build <new id>`) and reads `Start: ok`, with every stable
  feature located and injected. A save loads again, and no new crash folder appears.
- It's no slower. The bench is within noise of the previous stable build, or faster, and the AI's economy, fleets and
  wars are unchanged within noise.
- Nothing private is committed: no executable, no extracted bytes, nothing from `research/private/`.

I can't run these checks on a build I can't get myself (another store or platform). For those I take the
contributor's proof in good faith, as [CONTRIBUTING.md](../../CONTRIBUTING.md#how-i-accept-a-port) describes, and the
build is marked *verified by contributor*.
