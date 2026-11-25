# Stellaris Multithreading — Project Conception

Research date: 2026-09-04. This conception records the initial design. Local investigation has since identified Stellaris 4.4.6 (fdde), mapped native routines, and produced six experimental engine candidates with standalone tests: byte comparison, string equality, economic batching, task-context lookup, modifier scratch-cache hits, and resource-array scaling. Optional task timing covers seven native entries, including the direct modifier range and complete modifier flush, with a read-only collector and overlap analysis. No DLL injection into Stellaris or late-game performance qualification has occurred. See [the engine investigation](research/Engine%20Investigation.md) and [current session state](SESSION_STATE.md) for implementation status and the user's pause on game execution.

## 1. Objective and feasibility

Improve late-game simulation throughput and reduce day/month transition stalls through measured, behavior-preserving changes to expensive engine routines. The product is a version-specific native extension. The user's implementation scope is engine changes only: gameplay scripts, defines, rules, and balance data are excluded.

The premise needs refinement: Stellaris already uses multithreading. The useful question is which work remains serial, unnecessarily repeated, poorly distributed, or blocked by dependencies in the particular executable we support. More threads alone cannot resolve those problems.

Paradox's 4.3 development work already addressed economic task dependencies, batch sizes, modifier memory reuse, and trigger evaluation scheduling. These are evidence that the relevant systems exist, not proof that they remain good patch targets today. [Developer Diary #410, official developer post](https://www.reddit.com/r/Stellaris/comments/1qwjfh7/stellaris_dev_diary_410_43_performance_comparisons/)

**Feasibility conclusion:** a small native optimization may be achievable if profiling reveals a substantial hotspot with a recoverable interface and manageable dependencies. A general external rewrite of Clausewitz threading is a much larger and presently unproven undertaking. No speedup or working injection path is established by this document.

Initial scope: Windows x64, the fingerprinted local 4.4.6 build, single-player, unchanged gameplay rules. Identifying the build does not qualify its runtime interfaces. Multiplayer and other operating systems require separate qualification.

## 2. What the research establishes

| Finding | Consequence for this project |
| --- | --- |
| The 4.0 redesign replaced individual-pop economic accounting with Pop Groups and Workforce, with production accounted for at planet level. | Do not design around old individual-pop job assignment assumptions. [Diary #370](https://admin-forum.paradoxplaza.com/forum/developer-diary/stellaris-dev-diary-370-4-0-changes-part-4.1728047/) |
| The 4.3 beta changed both economic and modifier threading, including dependency handling and workload distribution. | Profile the target build before considering a replacement scheduler. [Diary #410](https://www.reddit.com/r/Stellaris/comments/1qwjfh7/stellaris_dev_diary_410_43_performance_comparisons/) |
| A subsequent 4.3 experiment allowed multiple ethics and factions within a Pop Group and required a save-breaking change. | Even the 4.0 group identity model is not a safe universal assumption. Recover the actual target-build data model. [Diary #411, official Steam announcement feed](https://store.steampowered.com/news/posts/?appids=281990&enddate=1772635225&feed=steam_community_announcements) |
| February 2026 patch notes describe fewer allocations, reduced localization lookups, and moving modifier-name work to tooltip generation. | Non-threading optimizations may remove simulation work more cheaply than parallelization. [Official 2026-02-26 patch notes](https://store.steampowered.com/news/posts/?appids=281990&enddate=1772635225&feed=steam_community_announcements) |

These are dated architectural findings, not a statement that 4.3 is the latest release as of this research date. Subsequent local work selected the installed 4.4.6 executable. Public notes do not expose function addresses, class layouts, scheduler interfaces, or all synchronization rules.

The Stellaris modding wiki could not be retrieved during this research. No supported native plugin SDK or script facility for creating engine worker tasks was established. Treat native hooking as an experimental integration requiring independent verification, not a normal Workshop capability.

## 3. Implementation routes

| Route | What it can contribute | Principal limitation |
| --- | --- | --- |
| Ordinary game scripts and data | Historical alternative considered during conception. | Excluded by the user's engine-only implementation scope. |
| External profiling | Measure CPU stacks, thread activity, waits, and wall-clock simulation time. | Private symbols may be unavailable; sampled addresses require investigation. |
| Native DLL instrumentation and targeted hooks | Observe a verified routine, replace a small kernel, or intercept a verified simulation boundary. | Build-specific ABI, object lifetime, threading, and compatibility risks. |
| Full subsystem replacement | Reimplement an expensive subsystem using an explicit task graph and controlled data ownership. | Requires far more recovered behavior and integration knowledge; defer until smaller experiments prove viable. |

For Windows instrumentation, evaluate Microsoft Detours or MinHook after identifying suitable routines. Detours provides runtime interception infrastructure; MinHook supports x86/x64 hooks. Neither discovers Stellaris functions or makes their implementations thread-safe. Use one hook library, pin its revision, and retain its license. [Microsoft Detours](https://github.com/microsoft/Detours), [MinHook](https://github.com/TsudaKageyu/minhook)

The DLL loading mechanism remains an investigation item. Keep loading, hook installation, and simulation replacement as separate concerns. Build a reversible local prototype without altering the executable on disk; unsupported builds must remain unpatched. Distribution requirements for a native extension must be checked before packaging it as a public mod.

## 4. Key functionalities to investigate and modify

The following priorities are engineering hypotheses. They are not measured bottleneck rankings, recovered function names, or claims that vanilla lacks these optimizations.

| Priority | Functionality | Proposed change if profiling justifies it | Dependency or correctness constraint |
| --- | --- | --- | --- |
| P0 | Simulation timing and task visibility | Record phase duration, hook overhead, task count, worker occupancy, queue delay, and barrier waits. | Avoid allocation and blocking logging inside hot paths. |
| P1 | Modifier evaluation and cache invalidation | Cache stable results, deduplicate equivalent evaluations, and rebuild only affected dependencies. | Invalidate on every relevant change, including script effects, ownership, policies, traits, and temporary modifiers. |
| P1 | Planetary economy and Workforce calculations | Extract independent planet-local arithmetic into batches; aggregate results in vanilla order. | Cross-planet or empire dependencies must be identified; taking a monthly snapshot is valid only if it preserves original semantics. |
| P1 | Work scheduling at economic boundaries | Address expensive barriers or uneven batches; use the existing scheduler only if its contract is recovered. | Avoid nesting a second unrestricted pool inside existing engine parallelism. |
| P1 | Temporary allocations and repeated lookups | Use reusable scratch storage and local precomputed numeric inputs; shorten verified task-context and scratch-registry cache hits. | Preserve ownership, initialization, token checks and pointer refresh; do not replace the game's global allocator as a first experiment. |
| P2 | Pop Group growth and demographic calculations | Batch pure group-local calculations and cache shared inputs where equivalence is proven. | Migration, group merging, ethics, caps, and random draws may couple objects and evaluation order. |
| P2 | AI candidate scoring | Compute independent candidate scores from immutable inputs, then select and execute actions serially. | Shared budgets, reservations, tie-breaking, and random decisions retain their original ordering. |
| P2 | Path queries and reachability | Cache identical queries or batch queries against an immutable navigation snapshot. | Borders, wars, access rights, gateways, and movement rules require complete cache keys and invalidation. Current pathfinding parallelism is unknown. |
| P3 | Fleet/ship updates and combat calculations | Consider isolated read-only calculations after measuring combat-heavy saves. | Damage, targeting, destruction, and RNG make concurrent mutation especially difficult. |
| P3 | UI-derived calculations | Prepare expensive display data outside the simulation critical path if ownership permits. | Publish immutable display snapshots; no UI reads from mutating worker-owned data. |

Start with one P1 candidate, selected by measured cost and interface simplicity. AI, pathfinding, and combat are plausible investigation areas without direct evidence here that they are the dominant remaining bottlenecks.

Current P0 implementation is partial: feature 16 timestamps economic-container, modifier, pathfinding-lookup and AI worker invocations, plus the modifier B direct range, into a bounded buffer. External capture and interval-union analysis have passed owned-process tests. Task spans include waiting and preemption, so they do not establish CPU occupancy, queue delays, barrier time or critical-path cost. Those measurements and actual game overhead remain required before ranking candidates.

It now also measures whole modifier-flush calls. Static analysis shows that this routine executes and resets the existing graph, gathers per-thread output lists, dispatches result processing and restores update modes. Its executor assists queued work before waiting, so the entire span cannot be treated as idle time. Invalidation also changes dependency-set membership, making an “already dirty” shortcut insufficient without preserving that bookkeeping. These findings narrow the remaining contract to dependency creation, worker completion and downstream result effects; they do not establish a new speedup.

The economic adapter now has tests for its actual production entry, native fallback and callback-driven pointer changes. A constructed example proves that positive chunk caps can change callback coverage by refreshing batch-scoped inputs sooner. This is a requirement to verify against the real calculation callback, not evidence that the game performs the constructed mutation. Static inspection also found atomic additions through output descriptors, so distinct output entries alone do not prove independent storage. See [Economic Batch Contract.md](research/Economic%20Batch%20Contract.md).

Following those nested calculations led to a self-contained resource-scaling helper, now implemented as opt-in feature `64`. It retains the native integer-overflow behavior, scalar update order, and zero/unity shortcuts. Isolated arithmetic and memory-boundary tests pass; synthetic results favor some zero/unity-heavy arrays but show regressions elsewhere. The conditional evaluations, dynamic weights and shared atomic updates remain in the original engine. See [Resource Scaling.md](research/Resource%20Scaling.md).

Local P1 evidence also establishes an existing per-thread modifier scratch registry with 30 inline token-checked entries and an overflow map. Feature 32 shortens existing inline hits while delegating misses and initialization to the engine. This concerns scratch output lists; modifier-value memoization, its invalidation graph and broader allocator/pool changes remain separate unfinished work. The shortcut's game performance has not been measured.

Further local inspection recovered an existing modifier category graph, dirty-node collection, identity validation, direct/worker dispatch, and scratch-owner destruction/index recycling. The graph orders category passes in opposite directions across a dependency: A(C) precedes A(D), while B(D) precedes B(C), when C lists D. Scratch tokens are assigned during manager construction; they are not established as per-update epochs. Preserve these contracts when considering caching or scheduling changes. [Recovered modifier architecture](research/Modifier%20Lifecycle.md)

## 5. Proposed native architecture

All component names below are proposed project abstractions, not existing Stellaris symbols.

1. **Build identification:** record executable SHA-256, architecture, distribution/build identity, game version/checksum, and module boundaries. Maintain an allowlist of tested builds.
2. **Integration adapter:** contain recovered calling conventions, object accessors, function signatures, and hook-site checks for that exact build. An ambiguous byte-pattern match is a failure, not permission to patch.
3. **Instrumentation:** observe candidate routines before changing them. Resolve reentrancy, calling threads, argument validity, and side effects.
4. **Snapshot builder:** copy only required inputs at a verified safe boundary. Record stable object IDs and validity generations if available or implement an equivalent validated lifetime scheme.
5. **Compute kernel:** run project-owned calculations over immutable input buffers and private output buffers. Workers do not call arbitrary game functions, the script interpreter, UI, or a shared random generator.
6. **Scheduler:** use a bounded worker count, measured batch sizes, reusable scratch buffers, and a serial path for small workloads. Coordinate with existing engine threads to avoid oversubscription.
7. **Commit adapter:** join all workers and apply outputs on the appropriate engine thread in the same semantic order as the original routine.
8. **Validation and controls:** provide observation, serial replacement, shadow comparison, and parallel replacement modes, with independent feature switches.

Conceptual flow:

```text
Verified engine boundary
    -> capture immutable inputs
    -> compute independent output batches
    -> wait for completion
    -> validate outputs and object lifetimes
    -> commit in original semantic order
    -> resume the engine
```

This flow is valid only after proving the original calculation can be separated this way. If later objects intentionally read earlier objects' mutations, a whole-phase snapshot would change behavior. Retain the dependency chain or reject that candidate.

Compare hook cost, snapshot copying, scheduling, synchronization, and commit cost against time saved. Parallel execution must win end to end, not just inside the compute kernel.

## 6. Determinism, safety, and compatibility requirements

**Single-player only (owner's decision, 2026-11-25).** The mod refuses multiplayer, so cross-machine determinism and
desynchronization are not constraints. Determinism *within* one game still matters wherever a different order would give
a wrong result, a race, corrupted state or a crash: every rule below that protects correctness stays. The DLL reads the
engine's own `is_multiplayer` answer: it installs no hook in a multiplayer session, every parallel feature re-checks it
before splitting work, and the injector refuses a multiplayer game (`research/builds/<id>/manifest.json`,
`multiplayer_flag`; `src/parallel_guard.hpp`). The multiplayer bullets further down are superseded by this paragraph.

- Preserve arithmetic representation, rounding, iteration order, and reduction order. Sorting by object ID is useful only if it reproduces the required original order.
- Initially exclude kernels that consume randomness. A later parallel RNG design must preserve the original draw sequence and association; per-thread seeds would generally change results.
- Identify lazy caches and hidden writes before classifying any engine getter as read-only.
- Preserve lifetime across snapshots, pending events, ownership changes, and object destruction. Stop and join workers at load, save, session teardown, and other relevant boundaries.
- Keep authoritative game state free of project-only serialized structures in the first prototype. Rebuild transient caches after loading.
- Fall back before mutation when a supported calculation cannot be handled. Do not replay the original routine after partial commits or assume a caught access violation leaves the process safe.
- Disable hooks only at a verified quiescent boundary; prefer restarting with the extension disabled over attempting unsafe hot unloading.
- Treat game checksums as insufficient to identify native modifications. (Superseded for multiplayer: the mod is single-player only and refuses multiplayer sessions.)
- Make no initial claims of multiplayer, achievement, Ironman, cross-platform, or arbitrary-mod compatibility.

## 7. Measurement and validation plan

First record the selected executable, OS, CPU topology, RAM, DLC, mod load order, galaxy settings, game speed, camera/UI state, save provenance, and benchmark interval.

Use developer-documented `-gamestatetimer` logs for simulation timing where supported; `one_year` is also described in the developer's benchmark explanation. Verify both on the selected build. Do not sum overlapping Micro/Day/Year categories as independent elapsed time. [Diary #410](https://www.reddit.com/r/Stellaris/comments/1qwjfh7/stellaris_dev_diary_410_43_performance_comparisons/)

Use Windows Performance Recorder/Analyzer for sampled CPU activity and scheduling/wait analysis. Without private symbols, retain module-relative stack addresses and label uncertain function identifications. [Microsoft CPU analysis documentation](https://learn.microsoft.com/en-us/windows-hardware/test/wpt/cpu-analysis)

Benchmark a fixed early-game save, developed peaceful economy, late-game mixed empire galaxy, and combat-heavy save. Include varied species/group counts and a representative script-heavy mod configuration only after vanilla validation.

For each case, reload the same starting save, preserve the random state where supported, warm up consistently, and alternate baseline and modified runs. Perform at least five repetitions initially; extend sampling when noise makes the result inconclusive. Disable autosaves for isolated compute measurements, then separately verify normal autosave behavior. Measure logging overhead separately.

Report median wall-clock seconds per fixed simulated interval, spread between runs, day/month stall percentiles, CPU time, memory growth, and frame-time behavior. CPU utilization is diagnostic, not the success metric.

Validate in this order:

1. No-op instrumentation versus unmodified game: check overhead and unchanged behavior.
2. Serial replacement versus original calculation: compare results before introducing concurrency.
3. Shadow execution from captured inputs: run project code without committing and compare outputs. Do not execute side-effecting vanilla code twice.
4. Parallel replacement at multiple worker counts: compare authoritative state and RNG progression where observable.
5. Long simulations, save/reload cycles, invalidation-heavy scenarios, and session teardown.

Use exact output comparisons for semantics-preserving kernels. Compare canonical authoritative save data while explicitly excluding nondeterministic metadata, and document coverage gaps. Matching a few resource totals does not prove equivalent simulation behavior.

Proposed release gate: no detected divergence in the defined validation suite, no unsupported build patching, and a reproducible improvement beyond measured noise. A useful initial performance target is at least 10% lower median elapsed simulation time in the selected late-game suite without a reproducible regression over 3% elsewhere. These are acceptance targets, not predictions; inconclusive results require more measurement.

## 8. Development sequence and deliverables

| Stage | Deliverable | Decision gate |
| --- | --- | --- |
| 0 — Baseline | Exact build manifest, benchmark saves, timing report, CPU/wait traces. | Identify a remaining hotspot worth investigating. |
| 1 — Interface recovery | Documented routine boundary, ABI, dependencies, lifetime rules, and observation-only hook. | Reject candidates whose state contract cannot be established. |
| 2 — Equivalent kernel | Serial project implementation and shadow comparison report. | Demonstrate equivalence before threading. |
| 3 — Parallel prototype | One enabled optimization, bounded workers, feature switches, end-to-end benchmark. | Demonstrate net benefit across worker counts. |
| 4 — Robustness | Save/load, invalidation, long-run, unsupported-build, and compatibility results. | Meet correctness and performance gates. |
| 5 — Distribution | Versioned extension package, installation/removal instructions, supported-build list, reproducible results. | Resolve native-extension distribution requirements and release scope. |

Suggested implementation stack: C++ with CMake for a native Windows prototype, one pinned hook library, a debugger/disassembler for interface recovery, WPR/WPA for traces, and a small benchmark parser. Specific compiler and dependency versions should be chosen when implementation starts.

Do not begin with a new global scheduler, a full AI rewrite, GPU offload, or engine-wide data-layout replacement. Each expands the unknown interface and correctness surface before the project has demonstrated a useful optimization.

## 9. Open questions and immediate next step

The installed build has been fingerprinted. Representative compatible saves and a simulation baseline remain pending while game execution is paused. They are required to answer the most important unknowns:

- How much elapsed time is CPU work, thread waiting, rendering, or I/O?
- Which current routines dominate economic and monthly stalls?
- Is the existing worker system already saturating the available CPU or memory bandwidth?
- Can a costly routine be intercepted and reimplemented without hidden shared-state effects?
- Does copying and committing data leave enough time for parallel computation to help?
- Is the measured benefit large enough to justify maintaining adapters after game updates?

If no safe, expensive, separable kernel exists, document that finding and investigate equivalent engine-side cache or lookup improvements within the same scope. Native multithreading should proceed only where the recovered behavior and measurements support it.

## 10. Late-game performance expectations

There is no measured late-game speedup yet. The current six optimization candidates do not support a reliable combined forecast, and the existing engine already performs parallel work, caches lookups and filters dirty nodes. Implementing every proposed area does not make their individual speedups additive. Some changes may need to remain disabled if their overhead exceeds their savings.

The byte-comparison candidate demonstrates this constraint in standalone measurements: its revised direct function improves several cases, while the installed hook still regresses on some medium inputs and early mismatches. The 341-scenario synthetic matrix and 102,944 correctness cases are documented in [Comparator Evaluation.md](research/Comparator%20Evaluation.md). Neither measures the game's call distribution or overall simulation speed.

For planning, let `f` be the fraction of baseline elapsed simulation time affected by a change, `r` its effective speedup, and `h` its extra overhead as a fraction of baseline elapsed time. The resulting throughput multiplier is approximately `1 / ((1-f) + f/r + h)`. In a parallel engine, estimating `f` requires critical-path evidence; summed overlapping task durations are insufficient.

Illustrative cases with the affected work made twice as fast and zero extra overhead:

| Affected share of elapsed time | Simulation throughput | Reduction in time per simulated year |
| --- | --- | --- |
| 25% | 1.14×, about 14% faster | 12.5% |
| 50% | 1.33×, about 33% faster | 25% |
| 75% | 1.60×, about 60% faster | 37.5% |

These are arithmetic scenarios, not predictions for Stellaris or this hardware. The initial acceptance target remains at least 10% less elapsed simulation time in a representative late-game suite. A claim such as 2× overall performance requires evidence that enough of the remaining critical path can be accelerated, with synchronization, cache invalidation and instrumentation costs included. Simulation speed and rendering FPS must be reported separately.
