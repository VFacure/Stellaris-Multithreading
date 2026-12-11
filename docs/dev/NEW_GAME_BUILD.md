# A new game build

When Stellaris updates, the extension meets an executable it does not know. The stable start then looks for the
stable set of the newest reviewed build in it, byte for byte ([self-location](#self-location), below): when every
stable feature is found, the stable set starts as on a reviewed build, and the log says so; when any is not, it starts
nothing, the player sees one warning at launch that it is off, and the log names each feature not found, with its
routine and why. This page is the order of work from that moment to a stable release for the new build, and the proof
a maintainer gives before that release. Each step names its command. The detail of each step lives in
[`UPDATING.md`](UPDATING.md); this page links there instead of repeating it.

Nothing here starts the game, except the smoke test (step 8) and the bench (step 9).

## What a game update invalidates

Everything the extension knows about a build is keyed to its executable's SHA-256. A new executable invalidates all of
it, and each part has one tool that re-derives it:

| What | Where it lives | Re-derived by |
|---|---|---|
| The build id and the executable's hash | `research/builds/<id>/manifest.json`, `executable` | `tools/port_new_build.py` |
| Every reviewed routine: its address, size and SHA-256, its external references | the manifest's sections | the porter translates them; each feature's tool proves them (step 4) |
| Every patched window's original bytes | the manifest's sections | the porter re-reads them |
| The defines' storage addresses | the manifest's `defines` and the sections that name a define | the porter, by each define's category and name |
| Struct offsets and constants the code reads | the manifest's sections; the `*_shape` constants in `src/` | the porter flags each one the update moved; the feature's tool re-derives it |
| The build adapter the DLL is compiled with | `src/adapters/<id>/adapter.generated.hpp`, `src/adapters/feature_spans.generated.hpp` | `tools/generate_build_adapters.py` |
| The stable set (the features a stable release starts) | the manifest's `stable.features` | by hand, after the bench (step 9) |
| The test fixtures (extracted routines, private) | `research/private/<id>/` | `port_new_build.py --fixtures`, `tools/refresh_build_fixtures.py` |
| The addresses the fixture tests call | `tests/ported_addresses.json` | the porter |
| The feature table | `FEATURES.md` | `tools/features_table.py` |

A feature whose code reads a struct offset as a constant (a `*_shape` namespace in its header) has that offset pinned
by its tool's reviewed lines. When the update moves it, the tool refuses, and the fix is a change to the feature's
source as well as to the manifest.

## Self-location

A game update often leaves most of the code the stable set relies on unchanged, only moved. The extension carries,
for each reviewed build with a stable set, a plan (`research/builds/<id>/self_locate.json.gz`, written by
`tools/self_locate.py`): every routine each stable feature needs, reduced to hashes of its bytes with the fields that
only say where something is zeroed (RIP-relative displacements, call and jump targets that leave the routine,
image-relative displacements, relocated pointers), plus two fields whose change is proven harmless (a thread-local
slot offset, mapped one to one across every routine; a source line passed with its source file to the engine's
diagnostics). On an unknown executable the stable start (`SMT_InitializeStable`, `src/self_locate.cpp`) finds each
routine where its bytes hash the same and every field points, consistently, at the counterpart of what it pointed at
in the reviewed build. It never guesses: a routine with two candidates the rules cannot tell apart is not found, and a
reference that maps two ways makes every routine behind it unusable. All or nothing: one stable feature not found and
nothing starts.

The log (`stellaris_mt.log`) names each reviewed build's plan it tried and, when none found everything, each stable
feature the newest one did not find; for example:

```
self-location: the stable set of 4_6_1_9b78ebc2 on game executable 6b23d65a93d2a96b: 58 of 83 rows found (7 through a TLS offset or a source line), 701 routines located, 230 ms
self-location: the stable set of 4_6_0_6b23d65a on game executable 6b23d65a93d2a96b: 83 of 83 rows found (0 through a TLS offset or a source line), 769 routines located, 210 ms
```

Here the executable was 4.6.0 itself, treated as unknown: the 4.6.1 plan missed 25 features, the 4.6.0 plan found
everything, and the stable set started. On a build no plan fully finds, the lines that follow name each feature the
newest plan did not find, for example:

```
self-location: ai_colony_ships not found: its bytes differ from the reviewed build's (routine game_epoch.load_key at 0x2e4000 of 4_6_1_9b78ebc2)
```

Each line not found is a feature the port must review (step 4); the routine named is where to start reading. The same
report, run offline on any executable, is `tools\self_locate.py locate --build <reviewed id> --exe <stellaris.exe>`.

## The order of work

### 1. Know the size of the port

Run the triage before anything else. It writes nothing:

```powershell
.\.venv\Scripts\python.exe tools\port_triage.py --new-exe '<new stellaris.exe>' --old-exe '<previous stellaris.exe>'
```

- Without `--old-exe` it answers in seconds: which reviewed routines still hash the same at their own address. All of
  them in place means the code did not move (a repack or a data-only hotfix), and the port is the porter's translation
  with no review.
- With `--old-exe` it pairs every routine by its instruction shape, with the porter's own map, and lists each feature
  as `changed`, `review` or `unique`, the changed routines named. The `changed` features are the work.

The tool's docstring describes both passes.

### 2. Set up, and get both executables

[`UPDATING.md`, step 1](UPDATING.md#1-set-up-once) and [step 2](UPDATING.md#2-get-both-executables). The previous
executable must hash to its manifest's `executable.sha256`.

### 3. Port

[`UPDATING.md`, step 3](UPDATING.md#3-port-in-one-command): `tools/port_new_build.py ... --checks --fixtures`. It writes
the draft manifest, `port_report.md`, the routine diffs (private) and the fixtures.

With only the new executable at hand (a contributor's case), `tools/port.py <stellaris.exe>` does steps 3 and 5 in one
command: self-location ports the stable set from the newest plan, the porter adds the other features when the previous
executable is given (`--old-exe`) or archived, and `research/builds/<id>/PORT_REPORT.md` lists each feature ported or
NEEDS REVIEW with its routine and first difference. A feature it cannot port is left off with every feature that needs
it, and the manifest keeps only the sections the features it keeps read (`trim` in `tools/generate_build_adapters.py`,
the generator's own rules), so the generator accepts it; the whole draft is `research/private/<id>/draft_manifest.json`.
It applies `research/builds/<id>/review.json` and can be run again after each decision. Step 4 then starts from that
report.

### 4. Review every row that is not `unique`

[`UPDATING.md`, step 4](UPDATING.md#4-review-the-report). For each `review` or `changed` feature:

1. Read its routines in `research/private/<new id>/routine_diffs.md`.
2. Run its tool by hand, in check mode, then write mode
   ([`UPDATING.md`, each feature's tool](UPDATING.md#each-features-tool)). A tool that refuses names the reviewed line
   that no longer holds.
3. Record the decision in `research/builds/<new id>/review.json` and run step 3 again.

A feature whose contract no longer holds stays off on the new build, with the reason in `review.json`.

### 5. Regenerate what is generated

```powershell
.\.venv\Scripts\python.exe tools\generate_build_adapters.py
.\.venv\Scripts\python.exe tools\features_table.py
```

### 6. Build and run the suites on every supported build

[`UPDATING.md`, step 5](UPDATING.md#5-build-and-test). The suite must pass on the new build and on every build still
supported, each with its own fixtures and its own executable in `research\private\<id>\exe\` (the whole-start test
maps it).

### 7. Write the stable set

Add the new build's `stable.features` to its manifest: the previous build's list, less any feature that stayed off in
step 4. Then regenerate (step 5) and build again. Every build also makes the stable loader, `winmm_stable.dll`, which
reads no settings file and starts exactly that set; the suite's loader test runs it, and the stable loader refuses a
build without a `stable` list. Start the whole set together once: the whole-start test
(`tests/start_all_test.cpp`) with a settings file that turns on exactly the stable set.

### 7b. Write the self-location plan

A build with a stable set also gets a plan, so a later unknown build can be matched against it, and so the build
itself, treated as unknown, proves self-location (the suite's self-location test):

```powershell
.\.venv\Scripts\python.exe tools\self_locate.py plan --build <new id> --exe research\private\<new id>\exe\stellaris.exe
```

The plan must find every row on its own executable (the tool prints `83 of 83 rows resolve`, or the set's count).
Commit the plan; the build (`tools\build.ps1`) generates `src/adapters/self_locate.generated.hpp` from the plans, the
newest build's first, before it compiles (`tools\self_locate_header.py` by hand). It stops if a build's adapter holds a
value it cannot place (an address in no row of the plan, a value derived from two routines, a byte string it cannot
read back from the found code); the message names it.

### 8. Test in the game

[`UPDATING.md`, step 6](UPDATING.md#6-test-in-the-game), with the stable package's files.

### 9. Bench

One year of the canon save with the stable set, by the rules of
[`DIRECTION.md`, How we test](../DIRECTION.md#how-we-test). A feature stays in the stable set only while it pays for itself
by [`DIRECTION.md`'s rule](../DIRECTION.md#how-we-find-speed); one that does not leaves the set, and the bench runs again.

### 10. Publish

[`UPDATING.md`, step 7](UPDATING.md#7-publish). The stable package comes from the normal build of step 7:

```powershell
powershell -ExecutionPolicy Bypass -File tools\package_release.ps1 -BuildDirectory build-merged -Stable
```

Its `winmm.dll` is the build's stable loader, and it holds no settings file. It is for every build with a stable set
(each manifest's `stable` list, read from the adapters), so it needs the suite's passing record of this build on each
of them, and its readme names them all.

## The proof before a stable release

A port is ready for a stable release when every line below holds, and the evidence is in the release's commit message:

- **Every feature of the stable set is decided.** It is `unique` in `port_report.md`, or `review.json` records why it
  is safe. No feature is in the set because its hash was copied.
- **Every feature tool passes on the new manifest** (`--checks` in step 3, or each tool's check mode).
- **The suite passes on every supported build**: the new one and each one before it. The validation records are
  in `research/private/<id>/`.
- **The whole stable set starts together on the new executable** (the whole-start test with exactly that set).
- **Self-location holds on every supported build**: the suite's self-location test passes on each one (every plan
  matched against its executable gives the reference matcher's answer, no address differs from the reviewed manifest,
  the build's own plan finds every row in under a second, and one changed byte refuses).
- **The game runs**: the `extension:` line near the top of `stellaris_mt.log` reads `status 0 (ok)`;
  `stellaris_mt_start.txt` names the new build (`supported: build <new id>`) and reads `Start: ok`, with every stable
  feature located and injected; a save loads again; no new crash folder.
- **It is no slower**: the bench is within noise of the previous stable build or faster, and the AI's economy, fleets
  and wars are unchanged within noise.
- **Nothing private is committed**: no executable, no extracted bytes, nothing from `research/private/`.
