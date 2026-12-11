# Maintaining compatibility with new Stellaris versions

Last updated: 2026-12-01.

## When Stellaris updates

The step-by-step guide, written for anyone working from a fresh clone (setup, getting the previous executable, the
review, publishing), is [docs/dev/UPDATING.md](UPDATING.md). The order of work up to a stable release, and the proof
that release needs, is [docs/dev/NEW_GAME_BUILD.md](NEW_GAME_BUILD.md). This is the short form.

The extension switches itself off on an executable it does not know, so the game always runs; it is only slower until
the port is done. The port, in order:

1. **Keep the old executable.** The installer copies every supported build to
   `Documents\Paradox Interactive\Stellaris\stellaris_mt_exe_archive\<build id>.exe` when it installs. If it is missing,
   download the previous build with Steam's `download_depot` and the depot manifests in its `manifest.json`
   (`executable.steam_depots`). Steam's `logs\content_log.txt` lists every update's manifests ("finished update").
2. **Port, in one command** (the game is never started):

   ```powershell
   .\.venv\Scripts\python.exe tools\port_new_build.py --new-exe 'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe' `
       --version 4.6.2 --label '<launcher label>' --old-build <previous build id> --depots '<BuildID: depot manifests>'
   ```

   It maps every routine of the previous build onto the new one and writes a draft manifest:
   - every address translated;
   - every changed routine diffed into `research\private\<new id>\routine_diffs.md` (private: it is the game's code);
   - per section and per feature, `port_report.md`: `unique`, `review` or `changed`.

   A feature that is not `unique` is off in the draft. The porter also writes:
   - the build's defines map (`tools\defines_map.py`), which some feature tools read;
   - `tests\ported_addresses.json` and its header. The fixture tests name engine addresses as 4.6.0 has them, and on the
     new build each finds its place there (`P()` in `tests\ported.hpp`, and the fixture harness), keyed by the build
     id `test.ps1` sets.

   A test whose harness is bound to a routine hash, or whose model is sized to a layout, needs a variant for the new
   build. The suite names it.
3. **Review what changed.** Read the private `routine_diffs.md`. A changed stretch is one of:
   - a source line number: harmless;
   - an operand: a moved layout or constant, which the porter updates when the routine's own diff proves it and lists
     otherwise;
   - code: read it against what the feature does.

   Run every feature tool's check, discovery and fixture mode against the draft (the commands are in each tool's
   docstring; `port_new_build.py --fixtures` runs the fixture modes). Record each decision in
   `research\builds\<new id>\review.json`: values (`set`), facts a tool derived (`from_discovery`), tools that write
   their own section (`write_tools`), and each reviewed feature's state with the reason (`features`). Re-run step 2: the
   porter applies the review on top of every draft.
4. **Generate, build and test:** `tools\generate_build_adapters.py`, then `tools\build.ps1` into `build-merged`, then
   `tools\test.ps1` for the new build and for the previous one. Both must pass in full.
5. **Write the record** `research\builds\<new id>\RECOVERY.md`. Update the baseline table below, README's supported builds
   and CHANGELOG, and bump `VERSION`.
6. **Deploy** with the installer (it backs up the installed files and keeps the earlier version for rollback), commit
   and push.
7. **Smoke test in the game:** start a save, let a month pass at the fastest speed, save, and load. `stellaris_mt.log`
   must show `status 0 (ok)` and the expected features.

## Purpose and rule

Use this guide after the first validated release and whenever Stellaris updates. A native extension cannot be guaranteed to work with future engine builds. The maintainable approach is to detect an unknown executable, leave its engine untouched, and qualify a separate adapter for it.

**Never make a new version work by changing only the executable allowlist or copying old addresses.** A matching routine signature is a discovery lead; its arguments, data layout, dependencies and behavior still need verification.

This guide describes the maintenance process and the build-adapter architecture. Since 2026-11-25 the project supports several exact executables through reviewed adapters (4.4.6 prototype and 4.6.0). There is no automatic migration: every new build goes through the stages below.

## Current baseline and a real update example

| Item | Current evidence |
| --- | --- |
| Prototype target | Pegasus v4.4.6 (fdde), Windows x64 |
| Target executable SHA-256 | `bc451c72d9654c8901f1bb0bee1dd78d76f415465c2fbf746e9f98ade333173a` |
| Installation observed on 2026-09-29 | Launcher metadata reports Cygnus v4.5.1 (358e) |
| Installed executable SHA-256 | `6fe06709f265e726722dc23f617c5fc4e5557629e2d43fe312016aba547c83e4` |
| Compatibility | The installed executable is outside the prototype allowlist |
| Runtime qualification | No measured game speedup or completed in-game qualification |
| Installation observed on 2026-11-25 | Corona Borealis v4.6.0 (3d1a), SHA-256 `6b23d65a93d2a96b1544fed649d1f383a23e84dbe31082ee25897ab4cef0971c`; adapter `4_6_0_6b23d65a` recovered offline, all seven features standalone passed ([record](../../research/builds/4_6_0_6b23d65a/RECOVERY.md)) |
| Update observed on 2026-12-01 | Corona Borealis v4.6.1 (419c), Steam BuildID 26940520, SHA-256 `9b78ebc26d2a11e08a9d19bd158cae23e3b01797eb96505c775311f375948c8f`; adapter `4_6_1_9b78ebc2` ported from 4.6.0 with `tools/port_new_build.py`, all 72 features reviewed and standalone passed ([record](../../research/builds/4_6_1_9b78ebc2/RECOVERY.md)) |

The old pathfinding addresses decode to unrelated code in the current installation. This demonstrates why version strings, address proximity and previous test results cannot establish compatibility. Old private fixtures still describe 4.4.6.

The user's restriction against launching, injecting into or benchmarking Stellaris remains in effect. Offline stages below can proceed. Runtime qualification must wait until that restriction is lifted.

## 1. Prepare the project before its first release

### Separate engine versions from reusable logic

Keep arithmetic kernels, test utilities and trace analysis independent of engine addresses. Put version-dependent addresses, object offsets, TLS slots, signatures, calling conventions and dependency contracts in a build adapter.

Implemented structure (`releases/` is still to come):

```text
src/adapters/<build-id>/       Build-specific accessors and hook definitions
research/builds/<build-id>/    Public identity, contracts and qualification reports
research/private/<build-id>/  Local disassembly, fixtures and raw measurements
releases/<release-id>/        Extension binaries, manifest and instructions
```

Use a build ID that includes a hash prefix as well as the game version. Two distributions or hotfixes can have the same displayed version and different executables. Maintain separate records until equivalence is established.

The reviewed build manifest, `research/builds/<build-id>/manifest.json`, is the source for generated identity constants, hook metadata and fixture extraction settings. `tools/generate_build_adapters.py` validates its schema and regenerates `src/adapters/` deterministically. A feature is compiled in as available only when a tester set its state to `contract reviewed` or later. Discovery tools (`tools/recover_build_routines.py`, `tools/map_parallel_tasks.py`) write reports, never manifests.

### Preserve independent feature decisions

Record support per executable and per feature. Useful states are `discovered`, `contract reviewed`, `standalone passed`, `runtime passed`, `performance accepted`, and `disabled`.

Enable only features that passed all relevant gates for that exact build. A partially ported release can retain qualified features while leaving others unavailable. Keep feature bits stable; reject unknown bits and incompatible configuration versions. The current `StartConfig` is 16 bytes and defaults to zero features.

### Keep a reproducible release record

Archive the source revision or a hashed source snapshot, compiler/toolchain identity, build commands, dependency revisions and licenses, generated metadata, extension hashes, fixture hashes, tests and benchmark configuration. Use version control before release; do not assume this working directory already has Git history.

Keep old reports immutable and link each report to the binary it tested. Source hashes collected during a later test run are insufficient proof of what produced a DLL. Retain locally permitted reference inputs; keep extracted game code and saves private.

## 2. Detect and inventory each update

1. Hash the actual executable and compare it with the supported-build manifest before disassembly, fixture extraction or injection.
2. Read launcher metadata, PE architecture, timestamp, image size and sections. Treat launcher metadata as a display label, not the compatibility key.
3. Create a new build-specific evidence directory. Preserve old metadata and fixtures.
4. If the exact hash is unknown, keep the extension disabled and begin offline porting.

Existing read-only inventory command, run from the project directory:

```powershell
$gameExe = 'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe'
$newEvidence = 'research\private\4_5_1_6fe06709'
.\.venv\Scripts\python.exe tools\inspect_installation.py --exe $gameExe --output $newEvidence
if ($LASTEXITCODE -ne 0) { throw 'Installation inventory failed' }
```

Choose a fresh directory for each actual build. The inspection tool writes files into its output directory; using the old default location would mix evidence from different versions.

`tools/binary_query.py` now checks the 4.4.6 hash by default, including callers that import `Binary`. A separate investigation can supply `--expected-sha256` or `Binary(path, expected_sha256=...)` with the explicitly selected new hash. This authorizes static inspection of that input only; it does not approve any address or change runtime compatibility.

`tools/map_parallel_tasks.py` also accepts `--exe` and `--expected-sha256`, and requires an explicit `--output` path. Save each build's candidate map separately. The output remains a list of static candidates; retain its executable identity in the surrounding build manifest.

## 3. Recover and review the new build adapter

For every desired feature:

1. Locate candidate routines using callers, strings, invocation tables and control flow. Use byte signatures to narrow the search, with ambiguity treated as a failure.
2. Recover the full body, including split unwind spans, forwarding jumps, cold blocks and exceptional exits. A single `.pdata` entry may cover only part of a function.
3. Compare the old and new behavior. Check argument order, return conventions, register preservation, stack alignment, object fields, TLS layout, globals and indirect calls.
4. Revisit ownership, reentrancy, initialization, destruction, invalidation, worker coordination and exception behavior. Identical arithmetic does not prove an identical lifecycle.
5. Record exact byte ranges and hashes for hooks and necessary dependencies, plus assumptions and unresolved paths.
6. Reject or redesign a replacement when the engine contract changed. Keep the original engine implementation for unavailable features.

### Feature-specific review checklist

| Feature | What must be re-established |
| --- | --- |
| Byte comparison and string equality, bits 1/2 | String representation, bounds, return semantics, overlap behavior and hook overhead across input sizes |
| Economic batching, bit 4 | Claim protocol, batch-scoped reads, callback mutation, output aliasing and atomic accumulation; positive chunk caps already have constructed non-equivalence witnesses |
| Task context, bit 8 | TLS slot/offsets, flag semantics, initialization, pointer replacement, registry ownership and exceptions |
| Task tracing, bit 16 | Full callback ABI, forwarding bodies, one/two-argument entries, activation status and timing overhead |
| Modifier scratch, bit 32 | Token/index lifecycle, inline capacity, null hits, overflow path, teardown and actual registry behavior |
| Resource scaling, bit 64 | Signed counts, integer wrapping, division, scalar overlap order, pointer reloads and skipped accesses |
| Future pathfinding changes | Full cache key, topology/access invalidation, failed-search sentinel, tie-breaking, intermediate-pair writes and scratch lifetime |

Do not infer modifier invalidation epochs from construction-time tokens. Do not infer pathfinding cache lifetime from the fact that a result is stored. These are known unresolved areas in this project.

## 4. Update the implementation consistently

Version-specific information lives in these files:

| File or area | Maintenance responsibility |
| --- | --- |
| `research/builds/<build-id>/manifest.json` | Executable identity, routine addresses, sizes, hashes, external references, layouts, feature states |
| `src/adapters/` | Generated from the manifests; never edited by hand |
| `src/build_adapter.hpp/.cpp` | Adapter type, exact-hash and build-id lookup, feature availability |
| `src/smt_api.hpp` | Feature bits, status codes and configuration ABI |
| `src/build_guard.cpp`, `src/inject_main.cpp` | Exact host rejection, feature refusal and code validation before modification |
| `src/extension.cpp` | Hook installation from the selected adapter |
| Feature headers and sources | Replacement contracts; layouts come from the adapter (task context, modifier scratch) |
| `tools/binary_query.py` | Default executable identity for static analysis |
| `tools/recover_build_routines.py` | Masked-fingerprint discovery of the previous build's routines |
| `tools/extract_test_kernels.py` | Manifest-driven private fixtures and the harness patch points they must match |
| `research/build_4_4_6.json` and trace metadata | Historical 4.4.6 records; the 4.4.6 manifest supersedes them for the build |
| `tests/`, `tools/build.ps1`, `tools/test.ps1` | Build and validation per adapter (`test.ps1 -BuildId`) |

Extraction takes an explicit reviewed manifest and output directory. A harness that patches a routine's external references at fixed offsets is listed in the extractor's `HARNESS` table, one variant per fixture size. A new build whose references move needs a new harness variant (in the table and in the C++ test, which binds it to the reviewed routine hash), not a looser table. A trace entry that forwards to a body names it by its jump target; the fixture keeps both at their original distance.

Retain all existing guard checks. Before installing hooks, resolve and validate every requested hook and dependency. Test partial installation failures and ensure they cannot leave an undocumented active configuration. Verify the injector rejects an unsupported host before loading the DLL, and the DLL independently rejects it before patching.

## 5. Qualify correctness in stages

### A. Offline and standalone

Build against the reviewed adapter and new private fixtures. Run native differential tests, guarded memory cases, aliasing and mutation cases, hook/trampoline/restoration tests, error-state and exception tests, and concurrency tests where applicable.

Add behavior-based cases for changes found during review. Test unknown executable hashes, modified hook bytes, wrong architecture, invalid configuration, unsupported features and failed initialization. A fixture from an older build can test the project kernel but cannot qualify a new engine adapter.

Existing commands after fixtures and metadata have been correctly prepared:

```powershell
.\tools\build.ps1
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
# The selected directory must contain every fixture required by test.ps1.
.\tools\test.ps1 -BuildId '<build-id>' -FixtureDirectory 'research\private\<build-id>' -ReportPath 'research\private\<build-id>\validation.json'
```

Replace `<build-id>` with the reviewed build directory. Never overwrite a passing release report with an unrelated build's results. Interrupted or incomplete tests must remain visibly incomplete.

### B. Runtime correctness, when execution is permitted

Use an isolated profile and copies of compatible saves. Qualify no-op initialization and observation-only hooks first, then each optimization separately. Exercise real callbacks, initialization, exceptional paths, save/reload, teardown, long simulations and invalidation-heavy workloads.

Compare authoritative state and RNG progression where observable. Preserve arithmetic and update order. Document excluded metadata and unobserved state. Use shadow execution only for routines whose side effects make it safe; never run a mutating original routine twice to obtain a comparison.

Fixture equivalence, a matching game checksum and a few equal resource totals are insufficient substitutes for this stage. Multiplayer, Ironman, achievements and mod compatibility each need their own evidence before being claimed.

## 6. Re-measure performance for every supported build

Benchmark the unmodified new game against the extension on that same game build, with identical starting saves and settings. Comparing modified 4.5.1 against unmodified 4.4.6 confounds extension gains with engine changes.

Use representative early and late galaxies, peaceful economy and combat-heavy saves. Alternate baseline and modified runs, warm up consistently and begin with at least five repetitions. Increase repetitions if noise prevents a decision. Record CPU, memory, DLC/mod set, camera/UI state, game speed, autosave policy and interval.

Report wall-clock seconds per fixed simulated interval, variability, stalls, CPU time, memory growth and frame behavior. Separate rendering FPS from simulation throughput. Measure observation overhead. Overlapping task spans cannot be summed into CPU utilization or critical-path time.

The current project target is at least 10% lower median elapsed simulation time in the selected late-game suite, with no reproducible regression above 3% elsewhere. These are proposed acceptance gates, not an expected gain. Disable features that regress or fail to deliver a reproducible benefit; the engine may have made an old optimization unnecessary.

## 7. Release, rollback and ongoing support

Publish a release manifest listing exact supported executable hashes, game labels, architecture/distribution, enabled features, extension hash, configuration version, validation evidence and known limits. Distribute project code/binaries and required dependency notices; keep extracted game fixtures private.

For an unknown game build, show a clear unsupported-build result and install no hooks. Updates to the compatibility catalog must come from a reviewed release. Do not silently enable a newly discovered signature.

Keep the last qualified extension release and its matching build record. Roll back the extension by restarting the game without loading it. An older DLL must still reject a newer unsupported game executable. The current DLL stays resident; do not promise safe hot unloading. Preserve pre-test save copies because newer game saves may not be usable by older game versions.

After each game patch, repeat this process even if the patch is advertised as small. Retest combinations as well as individual features before enabling them together. Retire support explicitly when an old build can no longer be tested.

## Update record template

Copy this section into a new build-specific report for every update:

```text
Build ID / game label / distribution:
Executable SHA-256 / PE architecture / image size / timestamp:
Previous supported build:
Source revision or snapshot / toolchain / dependency versions:
Changed routine contracts and offsets:
Feature status and disabled features:
Generated metadata and fixture hashes:
Standalone report and tested DLL hash:
Runtime state, RNG, save/reload and long-run evidence:
Baseline/modified timings, spread and workload details:
Compatibility claims and unresolved limitations:
Release decision / date / release artifact hash:
Rollback instructions and retained reference inputs:
```

**A version is ready when its exact executable and enabled features pass the relevant correctness and performance gates, and another maintainer can reproduce the evidence.** Updating addresses is only one part of that work.
