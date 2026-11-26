# Stellaris Multithreading

Experimental native engine extension for **Stellaris on Windows x64**. It supports exact executables only, each through a reviewed build adapter:

| Build | Executable SHA-256 | Features offered |
| --- | --- | --- |
| Corona Borealis v4.6.0 (3d1a), the installed version | `6b23d65a93d2a96b1544fed649d1f383a23e84dbe31082ee25897ab4cef0971c` | all (which binaries carry `16` and `32`: [TESTING.md](TESTING.md#features-16-and-32)) |
| Pegasus v4.4.6 (fdde), the original prototype | `bc451c72d9654c8901f1bb0bee1dd78d76f415465c2fbf746e9f98ade333173a` | all |

Each build's decisions and evidence are in `research/builds/<build-id>/` ([4.6.0 record](research/builds/4_6_0_6b23d65a/RECOVERY.md)). To try the 4.6.0 build in the game, follow [TESTING.md](TESTING.md).

The project currently builds a DLL, an injector for an already-running supported process, an external diagnostic sampler, and standalone differential tests. No gameplay script, defines file, population rule or balance data is shipped or modified on disk; feature `32768` changes three define values in memory only.

**This is a development prototype, not a validated performance mod.** The DLL has not been injected into Stellaris. Late-game speed, authoritative simulation equivalence, save compatibility, and multiplayer remain unverified. Game execution is currently paused at the user's request; see [SESSION_STATE.md](SESSION_STATE.md).

## Implemented candidates

| Feature bit | Native change | Validation so far |
| --- | --- | --- |
| `1` | Replace the engine's scalar byte comparator with bounded scalar/SSE2 paths. | 102,944 differential cases shared with the string tests, including guarded and overlapping buffers. A 341-scenario synthetic matrix including the installed hook shows both gains and regressions. |
| `2` | Replace engine string equality with a length-first check and specialized short-string comparisons. | Compared with the original machine-code routine across small/heap storage combinations and mismatches. |
| `4` | Replace one economic-container parallel wrapper, optionally capping work-batch size while retaining the engine's workers and arithmetic callback. | 96 worker scenarios, 16 guarded selection cases and 32 callback-mutation scenarios through the production entry and fixture hooks. Positive caps have constructed non-equivalence cases; actual arithmetic remains unqualified. |
| `8` | Shorten initialized task-context lookup; delegate allocation and registration to the original getter. | 204 differential scenarios and 256 across four worker models, plus pointer/flag transitions, guarded reads, and fixture hook/trampoline restoration. Actual game TLS and initializer dependencies remain untested. |
| `16` | Observe economic, modifier, pathfinding and AI worker/range spans, plus complete modifier flush calls. This bit alone retains original calculations. | Concurrent publication, one/two-argument forwarding, error-state preservation, finite-buffer behavior, owned-process capture, and seven extracted entry hooks with empty worksets/flush gates. Game timing overhead is unqualified. |
| `32` | Shorten hits in the existing per-thread modifier scratch cache, retaining its token check and null-valued results. | 444 differential scenarios plus 192 across four worker models, with original initialization/miss instructions and controlled dependencies. Overflow lookup, owner-list publication, guarded reads and fixture hooks are covered; real game dependencies remain unqualified. |
| `64` | Replace one fixed-point resource-array scaling helper while retaining native overflow, update order and zero/unity shortcuts. | 122,500 scalar cases, 10,738 vector/overlap cases, 24 guarded skip cases and fixture hooks. Synthetic timing shows gains and regressions; game performance is unverified. |
| `256` | Research cadence: an AI empire's research speed modifier is recomputed on its own weekday and reused on the days between; empires a human controls, AI empires at war and every tooltip compute it each time. Income, reserves and progress still move daily. Refused in multiplayer. See [Country Daily Split](research/Country%20Daily%20Split.md). | The engine routine shown to be a getter from its 4.6.0 instructions (`tools/verify_research_cadence.py`, 8 wrong manifest values refused); ten weeks of a model galaxy with the reviewed layout, every refusal path and several threads; 11 mutations caught. The saving in the game is not measured. |
| `524288` | Fast save writer: save text (tokens, indentation, keys, strings and raw data) is appended straight into the memory file's blob when every write the engine would make is an in-capacity append to a plain memory file by a text writer; anything else runs the engine's routine (hooks the memory file's data write and four writer entries; from stellaris-perf). See [Save Writer](research/Save%20Writer.md). | The engine's own writer routines, relocated, run plain and behind the production hooks through MinHook over the same random save text on seven kinds of file: identical bytes, sizes, positions, overflow flags and virtual calls. Fast paths shown to reach no engine routine; every engine-only case shown to reach it; `tools/save_writer.py` proves each field from the 4.6.0 instructions and refuses wrong manifest values; source mutations caught. The saving in the game is not measured. |
| `1048576` | Single pop-job pass: the monthly colony update, and its daily variant, assign pop jobs for every colony twice in a row; the second pass of each pair is skipped, so the month's assignment is the first pass's and the next recompute picks up the rest (hooks the job routine and tells the two second calls by their return address; from stellaris-perf). | The engine's own daily caller, relocated, around a stand-in job routine: two passes over the same colonies plain, one behind the production hook through MinHook; other callers reach the engine with every argument. `tools/pop_jobs_single_pass.py` proves both pairs from the 4.6.0 instructions and refuses wrong manifest values; source mutations caught. The monthly caller is proven from its instructions, not run. The saving in the game is not measured. |
| `2097152` | Fast save formats: the number formats a save uses (`%d`, `%u`, `%lld`, `%llu`, the fixed-point `%s%lld.%0.5d`, `%0*lld` and `-%lld`) are written by plain integer code instead of the C runtime's printf; every other format goes to the runtime as before (hooks the engine's sprintf and snprintf thunks; from stellaris-perf). At start-up each fast format is compared with the engine's own runtime over a battery of values, and one that differs anywhere stays the runtime's. See [Save Writer](research/Save%20Writer.md). | The engine's own thunks, relocated, run plain and behind the production hooks through MinHook against this process's C runtime: identical buffers and return values over a grid of values, counts and widths, for fast and other formats; the fast formats shown to reach no runtime; a runtime that formats one of them differently shown to keep it. `tools/save_format.py` proves the thunks from the 4.6.0 instructions and refuses wrong manifest values; source mutations caught. The saving in the game is not measured. |
| `2048` | Time the worker spans of 14 fleet and ship kernels (task ids 101-114) in the feature-16 buffer; observes only. See [Fleet Performance](research/Fleet%20Performance.md). | The 14 extracted kernels on guarded empty worksets: unhooked, observed, trampolines, restored; 16 deliberate mutations caught. Game overhead unqualified. |
| `4096` | Ship micro update: one fleet per parallel-for claim instead of `fleets / tasks / 3` (a 5-byte code patch; from stellaris-perf). | The engine's own chunk computation run before and after on 160 item and thread counts; write, restore and thread-safety checks; mutations caught. |
| `8192` | Ships in combat get their fleet's combat participants by reference instead of a deep copy per ship (an 11-byte code patch; from stellaris-perf). | The engine's whole ship range body run on 12 fake ships: every ship sees the same participants with and without the patch, and nothing is copied when patched; a wrong-pointer mutation caught. |
| `16384` | At most 10 frames a second while the simulation runs; paused, every frame (hooks `RenderFrame` and the micro update; from stellaris-perf). | The engine's own `RenderFrame` run behind the production detour on a fake clock: paused 50 of 50 drawn, running 20 of 400, all again after the ticks stop; 5 mutations caught. |
| `32768` | Tune three engine defines in memory (triggered-modifier delay, automated-fleet search cooldown, job-change threshold), only where the global still holds the vanilla value, so mod defines win. | Reviewed thunk and reader hashes, thunk decoding against the game's own defines file, vanilla-only writes and reader hooks over the real 4.6.0 bytes; seven caught mutations. See [Defines Quick Wins](research/Defines%20Quick%20Wins.md). |
| `65536` | Weekly AI: each AI empire's planner (its ministers: economy, jobs, construction, fleets, diplomacy) runs on one day a week, on its own weekday, so the AI work is spread over the week; empires a human controls, and AI empires at war, run every day. Refused in multiplayer. | Planner, country update, date helpers, `is_at_war` and every field proven from the 4.6.0 instructions; 578,743 dates against the engine's own date helpers; the engine's `is_at_war` evaluator run unmodified; ten-week behaviour, concurrency and nine refusal paths; caught mutations. See [Weekly AI](research/Weekly%20AI.md). |
| `131072` | Weekly jobs: an AI empire's colonies reassign their jobs on the owner's weekday; colonies of human empires and of AI empires at war, every day. A held colony keeps its jobs until its day. Refused in multiplayer. | The engine's daily job pass and host resolver run unmodified in a fake image; 231 host handles against the engine's resolver; three weeks of 38 colonies; refusal and pass-through paths; 14 caught source mutations and 17 refused manifest values. See [Weekly AI](research/Weekly%20AI.md). |
| `262144` | Combat skip-empty: the per-tick fleet combat map no longer stores an entry for a fleet that is not in combat; both readers already treat a missing entry as empty (hooks the map's insert; from stellaris-engine-fixes). | The engine's own insert, relocated, run plain and behind the production hook through MinHook over 300 random ticks: identical reader results for 12,251 fleet-ticks, entries 12,251 → 2,812; 12 caught source mutations and 12 refused manifest values. See [Prior Art - stellaris-engine-fixes](research/Prior%20Art%20-%20stellaris-engine-fixes.md). |
| `8388608` | Fleet power cache: the GUI's calls of `CalcMilitaryPower` (fleet window, fleet manager, outliner rows, military power widget, fleet tooltips) are answered per fleet for up to 1 s on one game day, keyed also by the ship array and count; only the 19 reviewed GUI call sites, on the GUI thread, are ever answered from the cache (from stellaris-perf). | The engine's own `CalcMilitaryPower` run behind the production detour: other callers always computed; 40,000 differential GUI calls equal to the engine, about three in four kept; 8 fingerprint and layout mutations and 14 source mutations caught. |
| `16777216` | Fleet upgrade cache: the upgrade button's `CanAffordUpgrade` answer and reason text kept for up to 1 s on one game day while no key or mouse button changes; the reason is written back with the engine's own CString append (from stellaris-perf). | The engine's CString append run for real behind the production detour on a stand-in check; differential run of button calls, results and reason texts all equal; fingerprint mutations caught. |
| `33554432` | Fleet reinforce throttle: with the fleet manager window open, its expensive pass (ships to reinforce, their cost, navy usage) runs at most once a second; the view's own flag is cleared from the reviewed grid update call (from stellaris-perf). | Fingerprints of the grid update and the view update; a stand-in grid update behind the production detour, driven the way the view update runs: 10 of 76 expensive frames over 10 s ran their pass, never two within a second; 8 source mutations caught. |
| `134217728` | Megastructure affordability cache: within one AI megastructure placement search, each (type, country) affordability answer is computed once instead of once per scored system; a call asking for the reason text, and every call outside a search, asks the engine (hooks `CanAfford` and `FindBestPositionForMegaStructure`; from stellaris-engine-fixes). | The engine's own `CanAfford`, relocated, behind the production hooks against an unhooked copy: identical answers, 6 engine computations instead of 240 in a 40-system search, reasons and outside calls reach the engine, a changed stockpile is seen by the next search, two threads keep their own answers. See [Prior Art - stellaris-engine-fixes](research/Prior%20Art%20-%20stellaris-engine-fixes.md). |
| `268435456` | Tick batching: at the fastest speed, a frame queues the ticks up to the next AI tick (4) or day tick (10) instead of 2, so a day takes 2 frames instead of 5; a batch never runs past either tick. Other speeds and multiplayer are unchanged (hooks `CheckTick`; from stellaris-engine-fixes). | The engine's own `CheckTick`, relocated, plain and behind the production hook: 30 days in 150 engine frames and 60 hooked frames, batches of 4 and 6, the define restored after every call; slower speeds, multiplayer and a stopped queue queue exactly what the engine queues. See [Prior Art - stellaris-engine-fixes](research/Prior%20Art%20-%20stellaris-engine-fixes.md). |

**Single-player only.** The DLL and the injector read the engine's own `is_multiplayer` answer and refuse a multiplayer session (DLL status 8, injector exit 9). Parallel features (bit 128 and up) re-check it before every split. See `DECISIONS.md`. The serial stretches of the tick are ranked in [Serial Targets](research/Serial%20Targets.md).

Every feature is opt-in. The feature mask is 64 bits wide; `smt_inject.exe` takes it in decimal or as `0x` hexadecimal. A zero feature mask validates the host without installing hooks. The injector and the DLL each select the build adapter by exact executable hash and refuse an unknown executable or a feature that build does not offer. The DLL also checks the PE build identity and the complete bytes of every routine it will hook before enabling anything. It stays resident after hook initialization; disable by restarting the game without injection, not by hot unloading.

Economic chunk tuning changes when batch-scoped inputs are refreshed. The [economic batch contract](research/Economic%20Batch%20Contract.md) records a controlled example where that changes callback coverage. The real calculation callback must be qualified before using a positive cap.

These candidates do not complete the wider project. Modifier caching, broader economic scheduling, allocation reuse, demographic updates, AI, pathfinding, fleet/combat work, and UI preparation still need investigation and implementation. See [the investigation report](research/Engine%20Investigation.md) and [Project Conception.md](Project%20Conception.md).

## Build and standalone tests

The current build uses a local LLVM-MinGW toolchain and vendored MinHook. From PowerShell in this folder:

```powershell
# Installs only project-local dependencies; does not start Stellaris.
.\tools\bootstrap.ps1

$gameExe = 'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe'
$build = '4_6_0_6b23d65a'
.\.venv\Scripts\python.exe tools\inspect_installation.py --exe $gameExe --output research\private\$build
# Fixtures for the qualified features of this build, checked against its reviewed manifest.
.\.venv\Scripts\python.exe tools\extract_test_kernels.py --manifest research\builds\$build\manifest.json --exe $gameExe --output research\private\$build
# C++ adapters from every reviewed manifest in research\builds.
.\.venv\Scripts\python.exe tools\generate_build_adapters.py
.\tools\build.ps1
.\tools\test.ps1 -BuildId $build -FixtureDirectory research\private\$build -ReportPath research\private\$build\validation.json
```

`test.ps1` without arguments runs the 4.4.6 prototype fixtures in `research\private` and writes `research\validation.json`. `build.ps1 -OutputDirectory <folder>` builds into another folder, and `test.ps1 -BuildDirectory <folder>` tests that folder, so a build under live test in `build\` is never overwritten.

Generated fixtures contain small portions of the locally installed binary, are ignored by version control, and must not be redistributed. The tests execute only isolated routines with controlled inputs; they do not launch the game. The injection test uses a separate tiny fixture executable created by this project.

For the separate synthetic byte-comparison benchmark, run `.\tools\benchmark_kernels.ps1`. It compares native, direct replacement and hooked replacement calls, rotates their trial order, and writes private CSV/JSON evidence. See [the comparator evaluation](research/Comparator%20Evaluation.md) for results and limitations. It does not measure game performance.

A validation run writes its report (by default [research/validation.json](research/validation.json)) with the build ID, DLL, test executable and input hashes. Each fixture test is told which build it is testing and refuses a fixture that does not match that build's reviewed routine. A feature that the build's manifest does not qualify is recorded as `not applicable`, never as passed. The report is marked `running` before testing and `passed` only after every applicable test succeeds; caught failures are recorded as `failed`. Source hashes describe the files present during testing and do not prove build provenance.

The [resource-scaling report](research/Resource%20Scaling.md) documents feature `64`, its exact fixed-point behavior, synthetic timing and optional standalone benchmark command.

Build outputs:

- `build/stellaris_mt.dll`: native extension with explicit initialization.
- `build/smt_inject.exe`: verifies the target executable, loads the DLL, then invokes its initialization export. It never launches Stellaris.
- `build/smt_sample.exe`: external thread/stack diagnostic sampler; sampling perturbs timing.
- Standalone test executables and fixture payloads.

Runtime use is intentionally deferred while the user's no-game-execution restriction remains in force. When runtime work resumes, begin with a copied save and isolated profile, qualify one feature at a time, and use the existing validation gates. Do not infer safe use from the executable checksum alone.

To profile a late-game save and rank the backlog by measured time, follow [PROFILING.md](PROFILING.md).

## Task timing

Feature `16` adds observation to five existing worker callbacks and the two-argument modifier B range body (task ID 6). The latter covers the direct fallback path, which can itself run inside a category task. It can be combined with the optimization bits; the economic callback uses one shared hook. With tracing disabled, the economic optimization enters its original replacement directly without a timing branch. Byte comparisons and the inner task-context getter are not individually traced.

Task ID 7 observes the complete modifier flush, including early returns for disabled, busy and no-dirty states. It supplies an outer update span; worker spans nested within it are not additional elapsed time. The flush both runs work and waits, so its duration is not a measurement of idle barrier time.

The fixed buffer holds the first 16,384 attempted spans after initialization (about 1 MiB of record storage). Completed records never change. Overflow drops telemetry while original callbacks keep running; counters expose lost records. There is no buffer reset or reuse within the process. A started record without a normal return is reported as incomplete, whether it is still executing or exited abnormally.

After game testing is permitted and initialization with bit `16` has succeeded, `tools/capture_task_trace.py` can read the exported buffer from an already-running process. It uses read-only process access, performs no remote calls, and does not suspend threads. Supply the actual process ID in `$targetPid`:

```powershell
.\.venv\Scripts\python.exe tools\capture_task_trace.py $targetPid --module build\stellaris_mt.dll --output research\private\tasks.json
.\.venv\Scripts\python.exe tools\analyze_task_trace.py research\private\tasks.json --output research\private\task_summary.json
```

The analyzer reports duration distributions and unions of observed intervals, removing nested double counting on each thread. Span overlap includes waits and preemption; it is not CPU utilization, scheduler queue delay, or the simulation critical path. Instrumentation overhead and missing records must be assessed before using the results to choose an optimization. Current sample artifacts named `task_trace_fixture*.json` come exclusively from the test executable.

## Maintenance

Follow [VERSION_MAINTENANCE.md](VERSION_MAINTENANCE.md) when preparing a release or porting to a new game build. Version-specific addresses, fingerprints and layouts live only in the reviewed manifests under `research/builds/`. `tools/generate_build_adapters.py` turns them into `src/adapters/`, and `tools/recover_build_routines.py` locates the previous build's routines in a new executable as a discovery report, never as an approval. 4.5.1 was never qualified; 4.6.0 was recovered on 2026-11-25.

[Pathfinding Lifecycle.md](research/Pathfinding%20Lifecycle.md) records the first 4.5.1 recovery pass: seven structurally corresponding routines, table reset, separate estimate storage and a rebuild flag. This is static evidence only and adds no runtime support.

Supported executables are fixed by their manifests. Game updates require new analysis and tests; there is no automatic signature fallback. The original 4.4.6 metadata is also kept in [research/build_4_4_6.json](research/build_4_4_6.json). [research/parallel_tasks_4_4_6.json](research/parallel_tasks_4_4_6.json) contains 185 static candidate callback mappings, not 185 implemented patches. [Modifier dependencies and scratch lifetime](research/Modifier%20Lifecycle.md) documents the existing category graph, dirty filtering and owner/index recycling recovered offline.

MinHook's license is retained in `third_party/minhook-1.3.4/LICENSE.txt`. No redistribution of game files is part of the project.
