# A new game build

When Stellaris updates, the extension meets an executable it does not know. It starts nothing, and the player sees one
warning at launch that it is off. This page is the order of work from that moment to a stable release for the new
build, and the proof a maintainer gives before that release. Each step names its command. The detail of each step lives
in [`UPDATING.md`](UPDATING.md); this page links there instead of repeating it.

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

### 8. Test in the game

[`UPDATING.md`, step 6](UPDATING.md#6-test-in-the-game), with the stable package's files.

### 9. Bench

One year of the canon save with the stable set, by the rules of
[`DIRECTION.md`, How we test](DIRECTION.md#how-we-test). A feature stays in the stable set only while it pays for itself
by [`DIRECTION.md`'s rule](DIRECTION.md#how-we-find-speed); one that does not leaves the set, and the bench runs again.

### 10. Publish

[`UPDATING.md`, step 7](UPDATING.md#7-publish). The stable package comes from the normal build of step 7:

```powershell
powershell -ExecutionPolicy Bypass -File tools\package_release.ps1 -BuildDirectory build-merged -BuildId <new id> -Stable
```

Its `winmm.dll` is the build's stable loader, and it holds no settings file.

## The proof before a stable release

A port is ready for a stable release when every line below holds, and the evidence is in the release's commit message:

- **Every feature of the stable set is decided.** It is `unique` in `port_report.md`, or `review.json` records why it
  is safe. No feature is in the set because its hash was copied.
- **Every feature tool passes on the new manifest** (`--checks` in step 3, or each tool's check mode).
- **The suite passes on every supported build**: the new one and each one before it. The validation records are
  in `research/private/<id>/`.
- **The whole stable set starts together on the new executable** (the whole-start test with exactly that set).
- **The game runs**: `stellaris_mt.log` ends with `status 0 (ok)` and names the new build; a save loads again; no new
  crash folder.
- **It is no slower**: the bench is within noise of the previous stable build or faster, and the AI's economy, fleets
  and wars are unchanged within noise.
- **Nothing private is committed**: no executable, no extracted bytes, nothing from `research/private/`.
