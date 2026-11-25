# Engine investigation — Stellaris 4.4.6

Date: 2026-09-04. All addresses below are **RVAs for the fingerprinted executable**, not portable addresses or public APIs.

## Evidence and limits

The installed launcher identifies Pegasus v4.4.6 (fdde), Steam build 24109497. The executable is 46,418,552 bytes, x64, with 130,986 exception/unwind entries and embedded type names. Its PDB record points to a developer build path; that PDB was not available locally.

Unwind entries must not be counted as distinct full functions: some inspected loops span multiple entries. String references and recovered type tables are leads requiring disassembly, not proof of routine semantics.

A conventional complete-object-locator scan did not map the parallel wrappers. A second method succeeded: identify small functions returning the address of a `std::function` target type, locate their pointer-table entries, and inspect the corresponding invocation slots. The slot interpretation is consistent with the local stubs and the [Microsoft STL `_Func_base` implementation](https://raw.githubusercontent.com/microsoft/STL/main/stl/inc/functional). This yielded 185 candidate parallel callback mappings.

The sole game run in this work occurred before the user's pause instruction. It used a project-local profile. A 15-second diagnostic sample captured 1,941 startup thread stacks with no sampler API failures. These are **not late-game profiling results** and do not rank simulation bottlenecks. No game DLL injection was performed.

## Coverage of the conception targets

| Target | Evidence in this executable | Current implementation state | What remains |
| --- | --- | --- | --- |
| Simulation/task visibility | Daily update region starts at `0x2629e0`; native timer strings and 185 parallel callback candidates recovered. | External sampler, stack summarizer, binary-query tools; bit 16 times five worker callbacks, a modifier range and whole modifier flush, with external capture/analysis. | Actual game validation/overhead measurement, broader phase and wait telemetry, unbiased baseline timing, critical-path analysis. |
| Modifier evaluation/cache invalidation | Node wrappers, category graph, dirty propagation/collection, flush/executor/reset and scratch owner/index lifecycle. | Task-context lookup, feature 8; scratch-cache hit path, feature 32; range/flush timing, bit 16. | Dependency creation, worker completion, downstream result effects, complete invalidation rules, measured cache behavior and broader optimization. |
| Planetary economy/Workforce | Economic callbacks cover planets, Pop Groups, jobs, fleets, containers, and other units; nested record and conditional calculations are partly recovered. | Container wrapper at `0x18012d0`, feature 4; self-contained resource scaling at `0x3db080`, feature 64. | Actual state/RNG validation, dynamic weight/condition effects, output-array ownership, other kernels and empire dependencies. |
| Scheduling/work distribution | `SPdxParallelFor` uses atomic range claims; total at state `+24`, chunk at `+32` in inspected instances. Scheduler setup at `0x1cbbb10`, priority pools initialized through `0x1cbd7c0`. | One bounded-batch adapter using existing engine workers. | Recover phase barriers, measure queue delays, tune per-workload policy and verify other instances. |
| Allocations/repeated lookups | Scalar byte comparison at `0x21a9c90`; string equality at `0x160470`; task-context getter at `0x1cc3940`; modifier scratch registry at `0x2b96e0`. | Byte/string candidates, bits 1 and 2; initialized context lookup, bit 8; scratch-cache hit shortcut, bit 32. | Profile allocation/lookup costs and recover pool lifetime; the allocator and miss-path allocation policy are unchanged. |
| Demographics/Pop Groups | Callback candidates include `0x3082d0` → `0x30aa30`, `0x307390` → `0x3092d0`, and economic passes `0x18038d0`/`0x1803a90`. | Static mapping and selected disassembly. | Recover growth/migration/ethics semantics and dirty dependencies; implement justified changes. |
| AI scoring | `CUpdateAIFunctor` callback at `0xbf90c0`; economic-strategy source references also recovered. | Static mapping and disassembly. | Separate scoring from action execution; preserve budgets, ordering, and random use. |
| Pathfinding | Fleet-order pathfinding wrapper `0x3065d0`; triangular lookup update wrapper `0xac04c0` → `0xac04f0`. | Static mapping and disassembly. | Determine query/cache lifetimes, access-rule dependencies, existing sharing, and measurable redundancy. |
| Ships/fleets/combat | Existing ship/fleet parallel wrappers and ship-upkeep calculation types. | Static mapping. | Recover combat mutation/RNG boundaries and profile combat-heavy saves. |
| UI-derived preparation | Animation and particle sorting/updating have parallel wrappers; these are graphics evidence, not proof about UI snapshot ownership. | Static mapping only. | Find actual expensive UI-derived work and its simulation ownership boundary. |

No row is considered complete merely because its routines are mapped. Expected speedups cannot be derived from static call counts or SIMD width.

## Implemented byte/string candidates

The original byte comparator is a self-contained 199-byte routine that returns exactly `-1`, `0`, or `1`. It aligns one input and compares scalar words with bytewise tails. The replacement uses exact bounded loads, unrolled scalar paths through 32 bytes, ordered SSE2 blocks for 33–64 bytes and a four-block loop for larger inputs. Its overlapping final load stays within the original buffers. It preserves sign-normalized results, embedded zero bytes, aliasing, and unsigned lexicographic ordering.

The original 68-byte string-equality routine compares lengths and calls that comparator. The inspected layout is: opaque prefix 16 bytes; inline storage or heap pointer at `+16`; length at `+32`; capacity at `+40`; capacity below 16 selects inline storage. The project does not allocate, destroy, or assume ownership of these engine strings.

The differential harness extracts these routines from the fingerprinted local installation and relocates their sole inter-routine call. Its 102,944 cases include every mismatch position through length 192 with guarded placements, partial overlap in both directions, unchanged inputs, short strings, heap storage, high-bit bytes, and zero lengths. Hook and trampoline testing occurs on private fixture memory.

The latest 341-scenario matrix uses a common indirect call site and seven paired trials for native, direct replacement and installed-hook calls, with an optional previous-source reference. The revision improves several medium equal-input cases against its predecessor, but the hook still loses to native in some of those cases and in early mismatches. Long equal-input gains do not establish a representative workload benefit. The comparator remains opt-in and unqualified; feature 2 also uses it for longer strings and needs separate performance qualification. See [Comparator Evaluation.md](Comparator%20Evaluation.md) for selected wins and regressions, reproduction and evidence hashes. Private `byte_comparison_matrix_final.*` is the relevant run; earlier microbenchmarks are historical experiments.

## Implemented economic adapter

The selected wrapper's type identifies `SCalcUnitsParallel` specialized for `CEconomicContainer`. It atomically claims ranges, reads an output-table count, masks each object's identity to 24 bits, checks bounds, and calls routine `0x17de350` with the matching 48-byte output entry and scale `100000`.

The replacement preserves those per-batch and per-item operations. A zero policy cap retains the native chunk size; a positive cap can reduce it. It does not create workers or replace the underlying economic arithmetic. The production hook falls back to the original wrapper for nonpositive or extreme workset parameters. Runtime object validity remains an engine precondition.

The 96-scenario differential model now compares the original wrapper with both the loop helper and the shared production entry using controlled objects and a spy calculation callback. It covers empty worksets, invalid output indices, multiple batch sizes, 1/2/4 workers, callback coverage, and claim-counter results. Another 16 guarded cases verify the production selection boundaries, and four terminating native cases exercise fallback through the installed trampoline.

Thirty-two callback-mutation scenarios match the original with cap zero through direct entry, hook, trampoline and restoration. They distinguish invocation-scoped values, batch-scoped context/count reads and item-scoped pointer reloads. Two constructed cases demonstrate non-equivalence with positive caps: after a callback changes the output count, a smaller batch refreshes that count sooner and changes callback coverage. This does not establish that the actual engine callback makes that mutation; it establishes a contract that must be checked before chunk tuning is qualified. See [Economic Batch Contract.md](Economic%20Batch%20Contract.md).

The actual callback's complete normal body at `0x17de350` is 2,661 bytes. It traverses 24-byte container records, calls nested calculations, and performs atomic 64-bit additions into arrays referenced by output descriptors. Distinct 48-byte output entries do not prove those arrays are disjoint. Actual arithmetic, nested effects, ownership, exceptions and runtime equivalence remain unqualified.

## Implemented resource scaling

Feature 64 replaces the self-contained 297-byte routine at `0x3db080`, reached through the conditional economic pass. It captures the destination count once, reloads element pointers in scalar order, retains zero/unity skipped accesses, clamps nonpositive factors to zero and reproduces native fixed-point overflow. The larger operand in the slow multiplication path is positive, allowing unsigned quotient/remainder division while retaining wrapping intermediate products. It does not change the nested condition/weight callbacks or outer atomic accumulation.

The helper passed 122,500 scalar cases, 10,738 vector/overlap cases and 24 guarded skip cases, with native fixture hooks and restoration. Tests include signed extremes, exact-end/unaligned buffers, overlapping factors and an overwritten count field. The 36-scenario synthetic benchmark includes hook costs and shows both wins and regressions. It supplies no late-game estimate. Full contract, call-chain evidence and timings are in [Resource Scaling.md](Resource%20Scaling.md).

## Implemented task-context lookup

The 182-byte getter at `0x1cc3940` reads `GS:[0x58]`, then TLS-vector slot zero. Within that thread's engine block it checks bit 0 at `+0x10650` and returns the pointer at `+0x10658` when initialized and non-null. Otherwise the original routine initializes the flag, allocates a 56-byte context if needed, sets its fields, publishes its pointer, takes the manager's lock, registers the slot, unlocks, and reloads the pointer before returning. An unset flag clears the old pointer before allocation, even if that pointer was non-null.

Feature 8 handles only the initialized non-null case directly. All other cases tail-call the original trampoline with the manager argument intact. Every invocation reloads current thread-local state; there is no persistent pointer cache, altered initializer, or new allocator. The compiled replacement has no stack frame on its fast path. It reads the same GS offset through [`__readgsqword`](https://learn.microsoft.com/en-us/cpp/intrinsics/readgsbyte-readgsdword-readgsqword-readgsword?view=msvc-170). The slot and engine offsets come from this specific executable's instructions, not a stable Windows API contract.

The fixture executes the extracted getter's full normal control flow after redirecting its TLS-vector access, allocator, registration call and literal address. The replacement helper and original fixture produce identical pointers and complete controlled state across 204 flag/pointer/registration cases and 256 more across four worker models. Additional checks cover pointer changes between calls, flag clearing, manager-independent fast returns, guarded pointer memory when the flag is unset, initialization through a MinHook trampoline, and restoration. The fixture bridge preserves RCX, stack alignment and shadow space as required by the [Windows x64 calling convention](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170).

These tests do not access a real game TLS block or execute its allocator and registration implementation. They do not qualify cross-thread manager contention, allocation failures, exception unwinding, live loading, or speedup after hook overhead. A byte scan yielded 226 potential call sites; their count is not a workload measurement. Private analysis files are `task_context_original.asm`, `task_context_replacement.asm`, and `task_context_callers.json`.

## Implemented modifier scratch lookup

The 503-byte getter at `0x2b96e0` selects a per-thread scratch record used by modifier output lists. It is not a cache of calculated modifier values. Its original layout is:

| Location | Observed role |
| --- | --- |
| TLS block `+0x10404`, bit 0 | Cache initialization flag. |
| TLS block `+0x10410` | Thirty inline entries, 16 bytes each: an opaque 64-bit token and a result pointer. |
| TLS block `+0x105f0` | Overflow map pointer for indices 30 and above. |
| Descriptor `+0`, `+8`, `+16` | Owner pointer, requested 64-bit token, unsigned 32-bit index. |
| Scratch record `+0`, `+8`, `+16`, `+24` | List head, list tail, thread ID, and next pointer in the owner's registry. |

The initialized inline hit path compares tokens and returns the stored pointer even when it is null. Feature 32 shortens only that path. It reloads the flag, index, token and value on every call, creates no cache of its own, and writes no engine state. Uninitialized TLS, overflow indices and token mismatches tail-call the original trampoline. No destructor, allocation or invalidation policy is replaced.

On a miss, the original getter obtains 32 bytes aligned to 8 through the owner's allocator, initializes its fields, calls `GetCurrentThreadId` through thunk `0x21a3868`, invokes the owner's callback, prepends the record to the owner list with a compare/exchange loop, and publishes the pointer and a freshly reloaded descriptor token. For overflow indices it performs a four-byte hash lookup, creating its map if absent. Initialization zeroes the inline table and map pointer and registers destructor `0x22ed750`. That destructor accesses the overflow map; the shortcut never takes ownership of its contents. Subsequent inspection recovered token creation during manager construction and the normal owner teardown/index release; caller quiescence, in-cycle result consumption and exceptional paths remain unqualified. See [modifier lifetime](Modifier%20Lifecycle.md).

The isolated harness executes the original getter after redirecting TLS access, direct dependencies, literal addresses and modeled virtual callbacks. Across 444 differential cases and 192 cases on four worker models it matches complete controlled state and returned pointers. Cases cover all 30 inline slots, unsigned boundary indices, null hits, zero/high-bit tokens, flag clearing, token changes, overflow map selection, scratch allocation, owner callbacks that change the token, list publication, guarded reads and MinHook restoration. Actual engine allocation/map implementations, allocation failure, reentrant map replacement, teardown and exception paths are outside this fixture's coverage.

Two direct call sites were found and decoded: `0x30584e` in the previously mapped modifier pass and `0x2c2ca8` in range routine `0x2c2c40`. The latter takes a second range argument and now has its own correctly typed observation hook. Neither call count nor shorter compiled code establishes a late-game benefit. The shortcut remains opt-in and unqualified in the game.

## Recovered modifier graph and lifecycle

Manager construction at `0x2a67d0` assigns scratch descriptor indices and 64-bit tokens from two separate registries, initializes category vectors, and invokes graph builder `0x2a9ee0`. The builder creates collection/A/B tasks and explicit edges; cross-category A edges reverse the corresponding B dependency direction. Dirty collector `0x2ae5e0` merges sets, checks the full object identity and dirty flag, and appends accepted nodes. These existing mechanisms must be accounted for before proposing additional caches or worker pools.

Teardown at `0x2a6680` destroys scratch owners and returns their registry indices. Output-list destructor `0x2db190` destroys linked results and frees scratch records. Cached TLS pointers cannot be kept beyond this ownership boundary; token checks matter when indices are recycled. The graph builder was reached from construction, so its linear dependency searches are not established late-game work. [Detailed evidence and remaining gaps](Modifier%20Lifecycle.md)

Subsequent inspection recovered flush routine `0x2a6460` and graph executor/reset `0x1cca820`. The executor schedules ready tasks, assists callable work on its own thread, handles remaining futures and restores incoming dependency counts. The flush then concatenates and clears per-thread result lists, calls dispatcher `0x2ced10`, destroys any remaining nodes, restores context modes and exits its busy guard. Dirty enqueue `0x23f1d0` sets the pending byte; invalidation `0x23e050` also removes stale/successfully invalidated dependency entries. The complete dependency creation and result-commit contracts remain unknown. [Inspected routine fingerprints](modifier_update_4_4_6.json)

## Implemented task observation

Feature 16 observes one-argument worker invocation entries at `0x18012d0` (economic containers), `0x3056f0` and `0x3057c0` (modifier passes), `0xac04c0` (pathfinding lookup), and `0xbf90c0` (AI update). Task ID 6 observes the two-argument direct modifier B range at `0x2c2c40`; its capture/range pointers are forwarded through a separate typed adapter. The pathfinding entry forwards to `0xac04f0`; both are fingerprinted. These labels identify inspected native entries, not entire subsystems or measured bottlenecks. Full hashes, argument counts and sizes are in `trace_targets_4_4_6.json`.

Task ID 7 observes the complete modifier flush at `0x2a6460`, a 405-byte routine. Its span can be compared with nested worker/range spans but includes early returns and active execution as well as waiting. It is not an isolated queue/barrier measurement. The observer does not inspect or change manager state to classify the call.

Observation calls each original trampoline once and records its elapsed span. Economic batching and observation share one hook; with bit 4 unset, observation retains the original outer loop. With bit 16 unset, the economic replacement has no tracing branch. Timing uses [QueryPerformanceCounter](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps); its frequency is recorded once. Wrappers preserve LastError before and after the callback and introduce no project heap allocation, file I/O, or waiting loop in the event path. They do not catch or translate exceptions; a callback that does not return normally leaves an unfinished span.

The exported buffer has a 64-byte header and 16,384 64-byte records. Writers claim unique slots atomically, publish starts, then publish completion. Completed records are immutable; there is no wraparound or reset. Full buffers increment a drop counter and continue calling original work. The read-only collector resolves the data export from the matching on-disk module and uses [ReadProcessMemory](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-readprocessmemory) without target calls or thread suspension. It accepts only records complete in a first snapshot and takes their immutable fields from a second snapshot. This avoids treating a mixed-time memory copy as a coherent event.

Standalone evidence now includes 2,000 concurrent events with a concurrent reader, nested spans, capacity overflow, argument/call-count/LastError preservation, ordinary C++ exception propagation, and a 400-event read-only capture from an owned fixture process. All seven extracted native entries and the pathfinding forwarding body passed original/hook/trampoline/restoration checks for empty worksets or flush entry gates. Direct-range cases cover five equal bounds, signed extremes, an inaccessible capture and a guard page after the range. Flush cases cover seven disabled/busy/no-dirty states and compare full controlled manager buffers, including noncanonical flag bytes. Two-argument spies cover pointer aliasing/nulls and inactive/full buffers. The analyzer verifies overlap between whole-flush and nested range spans. No dirty graph or game calculation callback executes in these tests; nonempty behavior, exception interoperability and overhead remain unqualified.

The analyzer reports per-task duration distributions, per-thread interval unions and overlap across distinct threads. Nested spans on one thread are counted once in the combined thread total. Elapsed spans include waiting and preemption; their overlap is not CPU utilization. The trace does not reveal scheduler queue time, unobserved barriers or the full critical path. Dropped/incomplete records and the finite capture window can bias a profile; current `task_trace_fixture*.json` files contain test data only.

Further static findings: modifier pass B's null callback branch calls the out-of-line error routine at `0x21a3484`; it is not a silent skip. The pathfinding body already skips its calculation for targets failing the `+0x59c` check or entries different from the `-100000` sentinel. Any new cache must account for that existing gate. The AI wrapper invokes object virtual slot `+0x38` inside its current parallel range loop; pure candidate scoring has not yet been separated from that work.

## Native integration and test boundaries

The DLL does no work in `DllMain`. Explicit initialization validates configuration, the host's file hash and PE identity, and candidate routine hashes before hook activation. MinHook supplies trampolines and grouped hook activation. The extension is pinned once hook initialization begins; partial activation errors require restarting an eventual game test, not unloading live code.

The injector resolves the containing system module for `LoadLibraryW` and relocates its offset against the target's module base. It enumerates the loaded DLL rather than treating a 32-bit thread exit code as a 64-bit module handle. A timed-out remote call retains its argument allocation and reports the live/uncertain thread ID; it is not automatically retried.

The cross-process test uses only project-owned fixture programs. It proves DLL loading, argument transfer, export invocation, and duplicate-load rejection in that fixture. Actual Stellaris loading, hook compatibility, module interactions, and long-running behavior remain pending.

The validation report records `running`, `passed`, or `failed`, with test executable and input hashes. Failed native tests were observed to replace prior passing results; the current suite passed all nine validation groups. Test-time source hashes identify current source contents without asserting that they produced those binaries.

## Decisions still open

- Whether any candidate yields a net late-game gain, including hook overhead.
- Whether to retain, narrow, or replace the global byte-comparison candidate.
- Whether economic batch sizes should vary by workset; the current cap is an experimental control, not an automatic performance policy.
- Whether the shorter task-context lookup produces a measurable net benefit and preserves all exceptional/lifetime behavior in the actual engine.
- Which broader kernels justify reimplementation once game profiling is permitted.
