# Modifier dependencies and scratch lifetime

Static inspection of Stellaris 4.4.6 (fdde), 2026-09-04. The executable SHA-256 is `bc451c72d9654c8901f1bb0bee1dd78d76f415465c2fbf746e9f98ade333173a`. All addresses are RVAs. Names such as “pass A” are project labels for recovered behavior, not recovered developer symbols. No game execution was used for this investigation.

## What this changes in the conception

The modifier system already collects dirty nodes, validates object identities, builds a category dependency graph, chooses between direct ranges and worker tasks, and maintains per-thread scratch lists. A replacement must preserve these mechanisms or demonstrate an equivalent contract. Adding another unrestricted worker pool or caching results solely by object address would not establish that contract.

Scratch tokens are allocated during manager construction. Their observed purpose is consistent with distinguishing owner lifetimes when registry indices are recycled. They have not been established as per-update invalidation epochs, and must not be used as modifier-value cache keys.

## Recovered routines

| RVA | Inspected behavior | Boundary / evidence |
| --- | --- | --- |
| `0x2a67d0` | Manager construction; two scratch descriptors; category vectors; graph creation. | 542 bytes through return at `0x2a69ed`; called from the larger constructor at `0x2470d0`. |
| `0x2a6680` | Manager teardown; scratch-owner destruction and index release; graph teardown. | 321 bytes through `0x2a67c0`. |
| `0x2a6460` | Flush pending modifiers, execute the graph and gather/process result lists. | 405 bytes; now observed as task ID 7. |
| `0x2a9ee0` | Create three tasks per registered category and link category dependencies. | 1,369 bytes through `0x2aa438`. |
| `0x1cca820` | Run an existing graph, assist queued work, wait for outstanding tasks and reset graph state. | 1,028 bytes, including the missing-callback error branch. |
| `0x1ccb880` | Schedule eligible tasks and compact the remaining work vector. | 385 bytes, spanning several unwind entries. |
| `0x1ccbf30` | Allocate/link a directed graph edge between two task objects. | 360 bytes through `0x1ccc097`; source/destination stored at edge `+0x30`/`+0x38`. |
| `0x2ae5e0` | Merge category dirty sets, validate identities, append dirty nodes to a category vector, and clear consumed sets. | Through `0x2ae8e9`; called by the category collection task. |
| `0x2c2bf0` | Category collection invocation stub. | Reads manager/category from its callable and forwards to `0x2ae5e0`. |
| `0x2c2b20` / `0x2c2a40` | Category pass A/B invocation. | Configure ranges and call `0x2c22e0` / `0x2c1fe0`. B clears its category-vector count after return. |
| `0x2c22e0` / `0x2c1fe0` | Direct/worker dispatch and future handling for A/B. | Calls to `0x1cbbd50` occur in the future-consumption path; exact wait behavior remains to be inspected. |
| `0x2c2c40` | Direct pass B range body with two pointer arguments. | 255 bytes, including the non-returning error branch; feature 16 now observes this entry. |
| `0x2b96e0` | Per-thread output-list scratch lookup. | 503 bytes; feature 32 shortens only existing initialized inline hits. |
| `0x2db190` | Destroy a scratch owner and its linked records/results. | 187 bytes through `0x2db24a`; spans multiple unwind entries. |
| `0x30b440` / `0x30b7c0` | Allocate/release a registry index under a spin lock. | Allocation returns a recycled index when available, otherwise increments the next-index counter. |
| `0x23e050` / `0x23f250` / `0x23f1d0` | Propagate invalidation, mark a mask-selected dependent, and enqueue an ID in a per-thread category set. | 884 / 99 / 126 bytes; dependency bookkeeping accompanies dirty flags. |
| `0x2ced10` | Dispatch the gathered result list using scheduler/TLS-dependent paths. | 424 bytes; downstream callbacks and synchronization still require recovery. |

Private disassembly files under `research/private/modifier_*.asm` retain local evidence. They are not a portable SDK. The task-wrapper identification is additionally supported by embedded `CModifierNodeBase<CModifier, EModifierNodeCategory>` target types in `parallel_tasks_4_4_6.json`.

## Category dependency graph

The builder iterates the category registry returned by `0x160920`. Each occupied registry bucket supplies a descriptor with a category ID at `+8` and a begin/end pair of dependency-ID pointers at `+16`/`+24`.

For each category C, it creates a collection task, an A task and a B task through `0x1ccb740`. The invocation tables are `0x24e5c48`, `0x24e5c78` and `0x24e5c18`, respectively. Captures contain the manager pointer and category ID. The observed edges are:

```text
Within C:          collect(C) -> A(C) -> B(C)
If C lists D:      A(C) -> A(D)
                   B(D) -> B(C)
```

The direction is inferred from the destination's incremented dependency counter at task `+0x80`, and corroborated by the graph-edge helper's source/destination links and counters. Further inspection shows that the executor schedules nodes when `+0x80` is zero and restores that counter from incoming-edge count `+0xb0` after execution. The worker completion path still needs recovery. Cross-category A and B edges run in opposite directions. Flattening both passes into one unordered batch would lose this ordering.

For each dependency ID, the builder linearly scans the collected descriptors and uses the first matching ID. Missing IDs produce no edge. Null task handles are checked before linking. A future replacement must retain these cases and the dependency iteration order until their observable effects are known.

The temporary triple array has inline capacity 34 and a growth path. Separately, the manager constructor initializes 34 category vectors of 64 bytes starting at `+0x80`. These are different observations: the temporary capacity alone does not prove a universal category limit, and a new adapter must establish the valid ID range for the fixed manager layout.

Graph construction is reached from manager construction. No per-day rebuild frequency was established. Optimizing its linear ID searches could therefore improve setup without affecting late-game ticks; it is not currently a priority performance claim.

## Dirty-node collection and dispatch

The collection routine follows `[manager+0x30]->+0x40` to the first collection record, then a chain through record `+0x558`. It merges additional category sets into the first using four-byte ID keys. A category set occupies 40 bytes; its bucket array uses eight-byte entries containing an occupancy byte and a 32-bit ID.

Before appending a node, the routine checks all of the following:

- The ID's low 20 bits index an existing manager slot.
- The full stored ID matches the requested ID.
- The slot's node pointer is non-null.
- The node's dirty byte at `+0x108` is set.

The slot stride is 24 bytes. Accepted node pointers go into `manager+0x80+category*64`; the vector count is at `+12`. The collection routine clears consumed hash occupancy. These checks establish existing dirty-work filtering and an identity check beyond raw pointer equality. The full set of dirty-marking callers and their synchronization remains unknown.

The category invocation computes a worker limit from the task manager and an initial chunk derived from node count divided by workers, then divided by 3 for A or 7 for B, with a minimum of 1. The dispatch configuration contains begin/end at `+12`/`+16`, worker limit at `+20`, chunk at `+24`, and mode at `+28`.

Empty ranges return. The inspected B dispatcher also chooses a direct call for mode 4 or a computed task count of one. Otherwise it constructs tasks/futures and dispatches through existing engine facilities. A direct call can itself occur inside a category task: “direct” does not imply the main thread or a wholly serial modifier phase.

Pass B's direct body takes `(capture, range)` where range holds two 32-bit bounds. It writes task-context indices, obtains scratch through `manager+0x48`, invokes the node's callback, clears the dirty flag after normal return, and joins the node's result list to its thread's scratch list. It then clears the node's temporary list pointers. A missing callback follows the engine's error path. Arbitrary callback reordering or skipping these writes has not been justified.

## Scratch descriptors and teardown

The manager constructs two descriptors:

| Manager offset | Owner pointer | Token | Registry index |
| --- | --- | --- | --- |
| `+0x30` | `+0x30` | `+0x38` | `+0x40` |
| `+0x48` | `+0x48` | `+0x50` | `+0x58` |

The first participates in dirty collection. The second supplies pass B output-list scratch. Each owner is a separately allocated 80-byte object containing a callback, a linked-record head at `+0x40`, and an allocator at `+0x48`.

The registry accessors are `0x2c3190` and `0x2c3110`, returning separate static registry instances. Index allocation at `0x30b440` locks registry `+0xa0`, takes a returned index if available or increments `+0xa4`, then unlocks. The constructor separately uses `lock xadd` on the registry's 64-bit counter at `+0xa8`; old value plus one becomes the descriptor token. The two registries have independent counters.

The scratch getter's 30 inline TLS entries hold `{token, result}`. On a hit the token comparison is essential even when the index and owner address appear familiar. A matching null result is still returned. Feature 32 preserves these rules, rereads the descriptor/TLS state each call, and delegates all other cases to the original code.

Manager teardown destroys the output-list scratch owner via `0x2db190`, frees the 80-byte owner through its allocator, and returns its index through `0x30b7c0`. It then handles the dirty-collection owner similarly. The release routine locks the registry and inserts the returned index into its available-index array. The observed path does not clear every thread's cached token/result pair.

Inside `0x2db190`, the owner list is traversed through scratch-record `+0x18`. Each record's result list is traversed through result `+0xc0`, invoking each result's deleting destructor before freeing the 32-byte scratch record. The owner's callable is also destroyed. Thus neither cached scratch addresses nor the result-list nodes may be retained beyond their engine ownership boundary.

The manager teardown calls graph cleanup after freeing the scratch owners. This instruction order does not prove that active workers have already quiesced. Normal graph execution/reset and in-cycle list gathering are now mapped below; the caller's shutdown contract, downstream result effects, all exceptional paths and 64-bit token wrap behavior remain unqualified.

## Flush boundary, execution and reuse

Routine `0x2a6460` is called twice from the inspected daily-update body, at `0x264a78` and `0x2650b2`. Thirteen byte-scanned direct reference candidates were found overall; this is not a measured call frequency. The routine's first argument is the modifier manager. Its entry gates are:

1. If manager byte `+0x949` is nonzero, return without changing state.
2. Exchange 1 into byte `+0x900`; return if its previous value was nonzero. This writes 1 even when the old busy byte was another nonzero value.
3. Exchange 0 into pending byte `+0x901`. If it was zero, clear `+0x900` and return.

For pending work, it saves and clears manager byte `+0x948`, saves a global mode byte, and adds bit 2 to current context `+0x38`. It calls `0x1cca820` with the graph wrapper at manager `+0x28`. Following result processing, it conditionally calls context helper `0x1cc3f50`, restores the saved context/mode bytes, and clears the busy byte. The complete effects of `0x1cc3f50` are not yet qualified.

The pending flag is consumed at entry, not repeatedly drained in a loop. A later dirty enqueue writes 1 to `+0x901`; a replacement must not erase a newly pending update merely because the current graph finished. Nor can it replace a no-dirty check with an ordinary load while discarding the original exchanges.

The graph executor sets wrapper byte `+0x14`, allocates a temporary task-pointer vector, copies graph task pointers, and calls `0x1ccb880` to schedule ready work. That helper checks dependency count `+0x80`, atomically claims byte `+0x85`, consults an optional readiness object at `+0x78`, and retains unscheduled nodes in their relative order. It can clear the claim when readiness rejects a task. No replacement for this readiness protocol is implemented.

While wrapper counter `+0x10` remains positive, the executor first tries to claim and run unstarted callable work on its own thread. It then handles remaining futures through `0x15dfb0` and `0x15e010`. The former is an attempt to execute available work, not a passive wait; the latter checks completion state, performs bounded spinning and then calls another wait/yield helper. Consequently the executor's elapsed span includes useful work and waiting. Relabeling it entirely as a barrier wait would overstate idle time.

On normal completion, the executor clears wrapper `+0x14`, resets task bytes `+0x85` and `+0x84`, and exchanges each task's incoming-edge count at `+0xb0` into dependency counter `+0x80`. It frees the temporary vector. This corroborates graph reuse across flushes. Temporary-vector allocation is a concrete optimization lead, but replacing it requires the complete executor/exception/graph-mutation contract and evidence of meaningful cost.

After the executor returns, the flush follows the output scratch owner's record chain. In that chain order it concatenates each record's result list through result-node `+0xc0`, then clears each record's head/tail while keeping the scratch records themselves. It passes the gathered list to `0x2ced10`, then invokes deleting destructors on any nodes still present in the list. The scratch registry therefore reuses records during a manager's lifetime; it does not retain these result lists indefinitely.

The result dispatcher uses TLS flags at `+0x10638` and context at `+0x10640`, then chooses scheduler-related paths through `0x2da610` or `0x2da3d0`. Their authoritative result effects, ordering, and full completion contract remain to be recovered. Gathering the list is not by itself proof that every downstream effect has been committed.

## Invalidation bookkeeping

The inspected marking front ends exchange 1 into node dirty byte `+0x108`, call propagation routine `0x23e050`, then enqueue node ID/category through `0x23f1d0`. The previous dirty-byte value is not used to skip those later operations.

Propagation returns immediately for a zero input mask. Otherwise it obtains exclusive access through the lock at node `+0x124`, walks a dependency-ID hash set at `+0x130`, and resolves each full ID through the manager's 24-byte slots. For a live dependent it calls `0x23f250` with the same mask. Stale IDs and successfully marked dependents are collected and removed from the source set, with hash entries shifted as required by the existing probe layout. Dependencies rejected by the dependent-mark routine remain in the set.

The dependent-mark routine rejects the `-1` node identity and applies the mask field at node `+0xfc`, including explicit zero and `-1` cases. Accepted nodes get their dirty flag set, recursively propagate the supplied mask, and are enqueued; the routine returns true. A new “already dirty” shortcut would skip this recursive and edge-removal behavior unless equivalence were separately established.

Enqueue obtains the thread's collection record via manager descriptor `+0x30`, hashes the four-byte ID using the existing FNV constants, inserts into the category set through `0x23e730`, then writes manager pending byte `+0x901` to 1. The native set already coalesces duplicate keys. The current evidence does not justify replacing this with a second project cache.

The byte-reference scan found 357 propagation-call candidates, 249 enqueue-call candidates, and two dependent-mark-call candidates. These counts are investigation leads, not validated hot-call counts or a complete set of invalidating operations. Dependency creation, removal outside propagation, mask meanings, recursive-cycle guarantees and concurrent mutation rules remain open. [Routine fingerprints](modifier_update_4_4_6.json) record the inspected code spans without asserting that they are safe replacement interfaces.

## Implementation and next evidence

Feature 16 includes `modifier_range_b` as task ID 6 at `0x2c2c40`. Its two-argument observer forwards both pointers once, records only elapsed time, and leaves calculation/ownership to the original trampoline. Existing IDs 1–5 are unchanged. This closes a gap in observing the direct fallback path; it does not expose complete category phases or barrier waits.

Task ID 7 now observes `modifier_flush` at `0x2a6460`, including its early returns. This provides a whole-update span that can be compared with worker/range spans. It does not label whether a call was disabled, busy, empty, or performed dirty work, and it does not isolate queue time or waits. Nested worker and whole-flush durations must not be added as separate elapsed costs.

Standalone checks cover pointer forwarding, aliased/null arguments, LastError, exception propagation and full/inactive trace buffers. Extracted native entry checks use five equal-bound ranges, including signed extremes, with a guard page after the eight-byte range and an inaccessible capture pointer. The whole-flush fixture also covers seven disabled/busy/no-dirty states with noncanonical flag bytes, comparing the entire controlled manager buffer before/after original, hooked and trampoline calls. These establish early-return hook/trampoline/restoration paths only. No dirty graph, nonempty modifier callback or live game object was executed.

The next useful investigation is dependency creation and the result-dispatch completion path. Any broader result cache needs the complete dependency/invalidating contract, while batch tuning needs measured nonempty work and worker waits. Current evidence supports keeping the existing graph, readiness checks, index recycling and owner destruction intact.
