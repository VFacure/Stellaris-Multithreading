# Pathfinding table lifecycle and 4.5.1 recovery

Updated 2026-09-29. Static analysis only; no game process or game callback was executed.

## Conclusions

The installed game changed from the prototype's 4.4.6 target to Cygnus v4.5.1 (358e). Its executable SHA-256 is `6fe06709f265e726722dc23f617c5fc4e5557629e2d43fe312016aba547c83e4`. Runtime support remains restricted to the original 4.4.6 executable.

The pathfinding task was located through its retained `CUpdateNonInitializedWithPathfind` type descriptor and callable table. Seven recovered routine bodies have identical instruction encodings after masking external direct-branch targets and RIP-relative address displacements. Internal branch encodings, field offsets and other constants match. This establishes structural correspondence; changed callees, virtual targets, globals and lifecycle contracts still require review.

The earlier failed-search caching hypothesis is weaker after recovering table construction. The observed builder resets the distance table, then visits strictly upper-triangular rows. Under the normal nonoverlapping range/claim contract, a pair has one scheduled visit in that build. A failure leaving the missing sentinel does not itself establish duplicate searches for that pair within the pass. Repeated builds reset the table; caching across them requires complete invalidation semantics.

No negative-result cache, new hook, feature bit or runtime allowlist entry was added.

## Recovered routine correspondence

Addresses are RVAs. Names describe observed roles, not recovered source symbols except for the RTTI type.

| Role | 4.4.6 | 4.5.1 | Bytes |
| --- | --- | --- | --- |
| Worker forwarding entry | `0xac04c0` | `0xa56cb0` | 9 |
| Worker body | `0xac04f0` | `0xa56ce0` | 355 |
| Direct range body | `0xabeb00` | `0xa552f0` | 280 |
| Search calculation | `0xabede0` | `0xa555d0` | 2,497 |
| Estimate helper, complete normal body | `0xabfa30` | `0xa56220` | 284 |
| Successful-route commit | `0xabfb50` | `0xa56340` | 1,059 |
| Queueing task launcher | `0xabff80` | `0xa56770` | 716 |
| Task construction launcher | `0xac0250` | `0xa56a40` | 600 |

The seven-body comparison excludes the forwarding entry. Its new target was independently decoded by the task mapper. The old estimate file ending at `0xabfabe` contains only the first unwind span; the saved window provides the complete 284-byte normal body. The new equivalent likewise spans three unwind entries.

New callable table: `0x23b85b8`; type descriptor: `0x28bac80`. The mapper found 184 candidate callable tables in 4.5.1, versus 185 in the historical file. These counts are static metadata inventory, not active tasks or an estimate of available parallelism.

## Table creation and separation of estimates from results

The complete observed builder is `0xa54790..0xa54b20` (912 bytes).

1. Read registry count at global `0x3114148`, field `+0x24`.
2. Clear sizes for the distance table at `0x284af98` and its row offsets at `0x284afb0`.
3. Build row offsets through `0xa55020`. Refill all distance entries through `0x2735b0` using the 64-bit constant at `0x2569528`, verified as `-100000`.
4. Prepare the second triangular table at `0x284afc8` with a `0xffff` word fill argument. The generic word-fill helper remains a dependency to inspect.
5. Resolve supplied system IDs through the registry, checking slot bounds, full identity and a virtual validity method. Build a pointer array indexed by low 24 bits of each system ID.
6. Copy the distance data and row offsets into two adjacent local array components using `0x1fbb30` and `0x152af0`. Their complete normal bodies are 323 bytes each, spanning three unwind entries. Their allocation branches copy the supplied data into separate storage.
7. For each source row except the last, skip sources with zero neighbor count at `+0x59c`, construct the callback context and dispatch through `0xa550b0`.
8. Process a further output through `0xa54b70`, then destroy the temporary arrays. The downstream helper is not yet reviewed.

The callback context contains:

| Offset | Value supplied by builder |
| --- | --- |
| `+0x00` | Global distance table |
| `+0x08` | Local copied table used for estimates |
| `+0x10` | Global word-valued hop table |
| `+0x18` | Local system-pointer array |
| `+0x20` | Source system pointer |

The range and worker paths inspect the global distance slot for `-100000` before invoking the search. They skip targets whose neighbor count is zero. Successful-route commit updates distances and word-sized hop differences for pairs along the predecessor chain, in addition to returning the endpoint result.

The estimate helper uses the separately supplied table. On a missing entry, it obtains positions through virtual calls, performs floating-point arithmetic and a helper call, converts to an integer and stores the estimate. The external helper and constants still need qualification. Do not equate these estimate writes with final shortest-path results or assume every cache has the same lifetime.

## Dispatch and rebuild gate

`0xa550b0..0xa552ee` chooses a direct range or the engine's existing parallel path. It sets/restores a context mode, constructs work, invokes task completion helpers and releases handles. It does not establish that its full elapsed time is idle waiting. Scheduler and completion dependencies still need review.

The complete normal gate `0x8fd9e0..0x8fda79` spans three unwind entries. It reads flags at `0x28069c8`:

- If bit 1 is clear, return.
- If bits 1 and 0 are both set, invoke the table builder.
- On the active path, store the value `2` after optional further work, clearing bit 0 while retaining bit 1.

Three additional decoded builder call sites are `0x24895d`, `0x8871d5` and `0x98f7e1`; each stores `2` to the same flags afterward. Their surrounding subsystem contracts remain unfinished.

A focused byte scan found 24 candidate references to these flags, including 17 `or ..., 1` instructions. The scan covers selected instruction forms and is not an exhaustive reference graph. Two complete bodies, `0x86d530..0x86d63b` and `0x86d640..0x86d6a7`, insert a neighbor record into the array at object `+0x588`, perform related calls and set bit 0. The first constructs the record from another object's ID and a position-derived distance. These support a topology-related rebuild interpretation, but the insert helper, removal paths and every invalidating event remain to be recovered.

## What this permits next

1. Recover the remaining flag writers, graph removals, the word-fill helper and `0xa54b70`, then trace consumers of the distance/hop tables.
2. Determine whether this lookup represents geometric topology only or includes movement/access rules elsewhere. No complete cache key has been established.
3. Inspect task completion, reentrancy and cross-search writes before considering scratch reuse or scheduling changes.
4. Establish call frequency and cost once game execution is permitted. Static row counts and callback mappings do not measure late-game cost.
5. Qualify 4.5.1 as a separate adapter before adding runtime support. Review all dependencies even where instruction structure matches.

The current evidence does not justify a failed-pair cache or a game-performance forecast. It does identify the reset boundary and a rebuild flag that were missing from the prior investigation.

## Evidence and validation

Public summary and routine fingerprints: `pathfinding_4_5_1.json`. Private files are under `research/private/4_5_1_6fe06709/`: installation inventory, callback map, disassembly, reference candidates and `path_comparison.json`.

The comparison reconstructs contiguous old bytes from saved disassembly and requires complete decoding of both supplied spans. It masks only RIP-relative displacement fields and immediate fields of external direct calls/jumps. It preserves internal branch displacements, field offsets, constants and instruction positions. Across the seven bodies, 63 instructions have changed raw bytes, all confined to the masked address fields. This is not a proof of semantic equivalence or complete exception coverage.

The separate Python guard check passed five cases, including rejection before output overwrite. The mapper completed against the explicitly selected new executable. Existing native validation remains historical 4.4.6 evidence; it was not rerun or relabeled as 4.5.1 qualification.
