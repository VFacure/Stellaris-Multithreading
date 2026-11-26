# Build record: Stellaris 4.6.0 (3d1a)

Offline recovery, 2026-11-25. Stellaris was not launched, injected into or benchmarked. The reviewed decisions are in
[manifest.json](manifest.json); the C++ adapter is generated from it by `tools/generate_build_adapters.py`.

| Field | Value |
| --- | --- |
| Build ID / game label / distribution | `4_6_0_6b23d65a` / Corona Borealis v4.6.0 (3d1a) / Steam, Windows x64 |
| Executable SHA-256 | `6b23d65a93d2a96b1544fed649d1f383a23e84dbe31082ee25897ab4cef0971c` |
| PE | AMD64, image size 61,132,800, timestamp 1794555372, file size 47,317,112 |
| Previous supported build | 4.4.6 (fdde), `4_4_6_bc451c72`, kept as the prototype adapter |
| Source | Working folder (no version control yet; see the project's `DECISIONS.md`) |
| Toolchain | `.tools/llvm-mingw-20260826-ucrt-x86_64`, MinHook 1.3.4, Python `.venv` with capstone 5.0.7 and pefile |
| Standalone report / tested DLL | Features 1, 2, 4, 8, 64: `research/private/4_6_0_6b23d65a/validation.json` (the `build\` DLL). All seven features: `validation_build-m51.json` in the same folder (the `build-m51\` DLL). Each report names its DLL SHA-256 |
| Runtime, RNG, save/reload, long-run evidence | None yet: execution is not permitted. See [TESTING.md](../../../TESTING.md) |
| Baseline/modified timings | None yet |
| Release decision | Not released. Testable development build only |

## How the routines were found

`tools/recover_build_routines.py` loads the reviewed 4.4.6 routine bytes from the private fixtures, checks each against
its recorded SHA-256, and scans every unwind-table function start of the 4.6.0 executable. A routine counts as found
only when exactly one start has the same instruction encodings after masking RIP displacements and the immediates of
external direct calls and jumps. Internal branches, other immediates and memory offsets must match. Results:
`research/private/4_6_0_6b23d65a/routine_recovery.json`. Ambiguous and missing routines were then traced through RTTI
(`tools/map_parallel_tasks.py`, output `parallel_tasks.json` in the same folder) and diffed instruction by instruction.

## Feature decisions

| Bit | Feature | 4.6.0 routine | State | Evidence |
| --- | --- | --- | --- | --- |
| 1 | Byte comparison | `0x21dd480`, 199 bytes | standalone passed | Byte-identical to 4.4.6 (same SHA-256) |
| 2 | String equality | `0x173d60`, 68 bytes | standalone passed | Identical after masking; its one call (+0x2d) lands on the recovered comparator |
| 4 | Economic batching | `0x1840ce0`, 201 bytes; callback `0x181d9c0` | standalone passed | See below |
| 8 | Task-context lookup | `0x1cfa690`, 182 bytes | standalone passed | See below |
| 16 | Task tracing | seven entries, two forwarded bodies (below) | standalone passed | See below |
| 32 | Modifier scratch hits | `0x34ef50`, 548 bytes | standalone passed | See below |
| 64 | Resource scaling | `0x463e20`, 297 bytes | standalone passed | Byte-identical to 4.4.6, self-contained |

**Economic batching.** Two wrappers match the 4.4.6 shape exactly (`0x1840be0` and `0x1840ce0`). RTTI separates them:
4.4.6 hooked the `SCalcUnitsParallel<1, CEconomicContainer>` instance, which is `0x1840ce0` in 4.6.0. Its only external
reference is the callback call at +0x94, to `0x181d9c0`. The callback body changed (2,663 bytes against 2,661, about 80%
shape-similar). Feature 4 replaces only the outer claim loop and calls the callback unchanged, so the callback's internals
are outside the replacement's contract. Chunk cap 0 only, as before.

**Task-context lookup.** The getter is instruction-for-instruction identical to 4.4.6 except two immediates: the TLS
flags field moved from +0x10650 to +0x10658 and the context pointer from +0x10658 to +0x10660. The replacement reads only
those two fields and delegates every other path (allocation, registration, literal at +0x54) to the original. The adapter
carries the new layout; the differential test runs the real 4.6.0 getter against it.

**Task tracing.** Feature 16 wraps seven entries and changes no calculation, so each entry needs the same identity, a
one-argument ABI (two for range B) and a hookable start; the bodies may change. Every entry was identified by behaviour
or an unambiguous anchor, not by shape distance:

| ID | Target | 4.6.0 entry | How it was identified |
| --- | --- | --- | --- |
| 1 | Economic containers | `0x1840ce0`, 201 bytes | As feature 4 |
| 2 | Modifier pass A | `0x39c760`, 489 bytes (`ClearInvalid`) | Each build has exactly two `CModifierNodeBase` parallel-for tasks. Pass A is the one that does not use the scratch getter: per node it writes the loop index into the task context and makes one virtual call on node +0x50 with node +0x150, as in 4.4.6 (the slot moved from +0x80 to +0x68) |
| 3 | Modifier pass B | `0x39c980`, 9-byte forwarder to `0x39fdd0` (920 bytes, `UpdateInvalid`) | The scratch getter has exactly two callers in each build: range B and this kernel. The kernel repeats 4.4.6 pass B step for step (node +8 into the task context, getter on capture +0x30 +0x48, node +0x160, callback on node +0x48, result-list relink) |
| 4 | Pathfinding lookup | `0xb4bb70`, 9-byte forwarder to `0xb4bba0` (360 bytes) | Same RTTI type. The body adds a null check and moves the neighbour count from +0x59c to +0x65c; the claim protocol is unchanged |
| 5 | AI update | `0xc93860`, 504 bytes | Same RTTI type (`CUpdateAIFunctor`) and claim loop; the manager getter is inlined and the virtual slot moved from +0x38 to +0x40 |
| 6 | Modifier range B | `0x3585b0`, 255 bytes | Masked-shape match, as recorded in `routine_recovery.json` |
| 7 | Modifier flush | `0x33be00`, 398 bytes | The only routine in the executable with the flush's gate sequence (disabled-byte test, busy exchange to 1, pending exchange to 0). The rest follows 4.4.6 instruction for instruction: mode +0x38 \| 2 through the manager getter, graph executor on +0x28 (now with a second, zero argument), result-list concatenation and dispatch, node destruction, restore. The manager flags moved by +0x40: disabled +0x989, busy +0x940, pending +0x941. 13 call candidates, as in 4.4.6 |

The 4.4.6 shape distances favoured the crossed A/B pairing; behaviour settles it the other way. Entries 2, 3, 4 and 5
exit after their first claim when the workset is empty, before any TLS, static initialisation or callback, exactly as
the 4.4.6 harness requires. The flush gates' offsets are in the manifest (`trace.flush_gates`) and reach the test
through the adapter.

**Modifier scratch.** The getter is `0x34ef50`, 548 bytes, identified through modifier range B's call. Its hit path is
unchanged from 4.4.6: flags at TLS +0x10404 bit 0, 30 inline 16-byte entries at +0x10410, index at descriptor +16,
token at descriptor +8, value at entry +8. Only initialization and overflow were recompiled. The initial clear is now a
0x1d0-byte memset from entry +0x10 plus the same entry loop. The overflow map's +8 field now comes from a guarded static
getter (`0x3640b0`) instead of a RIP literal. The replacement reads the layout from the adapter
(`modifier_scratch_getter.flags_offset`, `entries_offset`, `inline_count`), and every miss, initialization and overflow
still goes to the original.

## Fixtures

`tools/extract_test_kernels.py --manifest research/builds/4_6_0_6b23d65a/manifest.json` wrote six private fixtures to
`research/private/4_6_0_6b23d65a/` with hashes in `fixtures.json`. Each routine matched its reviewed hash, decoded
completely, and had exactly the external references the manifest lists and the harness replaces. The scratch getter has
its own harness variant (548 bytes), bound in the C++ test to the reviewed routine hash. The trace fixture holds each
forwarding entry with its body at the original distance (pass B: 14,264 bytes), which fits the test's 16 KiB slots.

Deliberate mutations, each seen to fail: no token check or no flag check in the replacement; a wrong scratch flags
offset; a flush busy gate left at its 4.4.6 offset; the 4.6.0 scratch fixture under the 4.4.6 build name; pass A's
address moved onto the AI update (the extractor refuses the bytes); a forwarder whose jump reaches no reviewed body,
flush gates that alias, and a getter size without a harness variant (the generator or the extractor refuses).

## Multiplayer guard (C-91)

`multiplayer_flag` is the evaluator of the script trigger `is_multiplayer`: the trigger is registered by name with id
`0x4885` at `0x1c03fe`, its factory builds a boolean trigger whose vtable `0x2743130` overrides slot 3 with `0x1b22c40`
(54 bytes). That routine loads the pointer at `0x3341140`; null or a zero byte at `+0x180` means single-player. It is
the only reference the DLL needs. `tools/extract_parallel_fixtures.py` checks the bytes and the single RIP load and
writes the fixture. `parallel_guard_test` runs it unmodified against the DLL's reader.

## Weekly AI (M-53)

`weekly_ai` gates the base AI planner `0x1cb0f70` (1,105 bytes), which only the country-AI daily update `0xc79860`
(267 bytes, slot 8 of vtable `0x25a9b78`) reaches, by tail call. The country is AI exactly when the `is_ai` evaluator
`0x1af4af0` (trigger id `0x47b6`) says so: human-player count `country+0x35dc` is zero. The day is the `CDate` at
`CGameState+0xc0` (global `0x3340908`): hours since `0x29c55c0`, advanced by 24 at sub-tick 0 (`0x2ed225`); the AI
runs at sub-tick 4 (`0x300080`). The country lookup is the registry `0x3340f38` the update inlines. Each field is
re-proven from the instructions by `tools/extract_weekly_ai_fixtures.py`; the engine's date helpers
(`0xa62080`..`0xa62253`) are the fixture. See `research/Weekly AI.md`.

## Weekly jobs, and AI at war (M-54)

**At war.** The `is_at_war` evaluator `0x1b03010` (40 bytes; trigger id `0x4817`, registered by name at `0x1bf940`,
creator vtable `0x274d478`, trigger vtable `0x27456d0`, slot 3) reads the country's war count at `+0x303c` after the
same scope-to-country call `0x425db0` as `is_ai`. The cadence predicate treats a non-zero count as "plan daily".

**Jobs.** `CGameState::DailyUpdate` calls the daily job pass `0xf66ae0` (123 bytes) once, at `0x2faa34`, with the colony
manager `state+0x398`, run flag 1 and the date. The pass reads only the manager's colony-id list (`+0x8`, count `+0x14`)
and hands it as a range to the job driver `0xc2f8a0` (883 bytes), when the flag equals the byte at `0x2a2a1be`. The
driver reassigns jobs on every colony in the range, then clears each one's jobs-dirty bit (`0x10` at `+0x1210`); about
twenty engine sites set that bit. Colonies live in the registry `0x33410f0` (id `+0x10`, the shared registry layout).
A colony's host handle is at `+0x10f8`; the host resolver `0xde29c0` (194 bytes) sends type 0 to registry `0x33410d0`
(id `+0x18`, interface `+0x20`) and every other live type to `0x3340f50` (id `+0x18`, interface `+0x40`); type -1 is
fatal (`0x60f900`). The owner is the country whose id the interface's virtual at `+0x58` returns, as the job collector
reads it at `0xc38557`. Each fact is re-proven from the instructions by `tools/extract_weekly_ai_fixtures.py`; the pass
and the resolver are the `weekly_jobs.bin` fixture. See `research/Weekly AI.md`.

**Looked at, not gated.** `SUpdateCountryDontReadOthersParallel<0>` (`0x1844810`, the country budget) runs from
`CGameState::MonthlyUpdate` (`0x2fcfc0` → `0x17cd4b0`), and `<1>` from a load-time initializer (`0x30e010`): neither is
daily. `CPlanetManager::DailyUpdate` (`0xf60f80`) runs four per-planet lambdas: `0xf23c00` / `0xf23fb0` evaluate planet
`mean_time_to_happen` events (events database `0x333e878`), and `0xf23470` / `0xf237c0` evaluate triggered planet,
deposit and colony modifiers. All four read a per-planet random value from a shared 1,000-entry table indexed by the
planet id, so skipping a planet does not shift the others' draws.

## Combat skip-empty (M-55)

The micro update `0x2ee400` (render_cap's) empties a static fleet id -> `SCombatParticipants` map every tick: the loop at
`0x2ee7bd` destroys each occupied slot and counts the entry count `0x372c990` down to zero. Its first fleet loop then
hashes each fleet id (FNV-1a) and calls the map's insert-or-find `0x362ed0` (789 bytes) once, at `0x2eea4f`, with
`rdx` = a `{entry, inserted}` result and the fleet's participants as the fifth argument. The caller reads only `inserted`
(`+8`); when it is false it assigns its value to the found entry (`0x34e050`, `0x34e260`), and it destroys its own copy
either way. The map's fields: slot array `0x372c988`, count `0x372c990`, hash mask `0x372c994`, longest probe
`0x372c998` (byte), load factor `0x372c99c`. Slots are `0xc0` bytes: hash `+0`, probe distance `+4` (0 empty, `0xff`
end), fleet id `+8`, participants `+0x10`. The insert re-enters itself once after growing the table (`0x3631db`).

`SCombatParticipants` (from the micro update's copy of a found entry): seven arrays `0x18` apart, data at `+0x8` and
count at `+0x14` for the first, through `+0x98` / `+0xa4` for the last, then a 16-bit field at `+0xa8`.

Both readers build an empty `SCombatParticipants` when a fleet has no entry: the micro update's second loop (`test rdi,
rdi ; je 0x2ef0a0` at `0x2eef2f`) and the ship range body `0x2edab0` (`cmp byte [rbx+4], 0xff ; je 0x2edd2f` at
`0x2edbe2`); the ship body then calls `CShip::MicroUpdateParallel` exactly as on a hit. Only the insert, the micro
update, `UpdateShipParallel` (which passes the map to the ship body) and the static initialiser reference the map.
Every fact is re-derived from the instructions by `tools/combat_skip_empty.py`; the insert and the micro update are the
`combat_skip_empty.bin` fixture.

## Megastructure affordability cache (M-55)

`CAIInteriorMinister::FindBestPositionForMegaStructure` `0xce6400` (1,047 bytes) is called once, at `0xce5c97`, with
seven arguments (four in registers, three stored at `[rsp+0x20]`, `[rsp+0x28]`, `[rsp+0x30]`). It seeds a CCrudeRandom
(`0x4ad685b3`, `0x5ea6ba9f`) and scores each reachable system through `0xce5f90`, which calls `CanQueue` `0xe64c90`,
which calls `CMegaStructureType::CanAfford` `0xe69400` (299 bytes) at `0xe64e09`; the only other caller is `0x116a8c4`.

`CanAfford(type, country, why)` sizes a stack cost table by the resource count (`[0x333e858]+0x64`, `__chkstk`
`0x21dafd0`), fills it with the type's cost for the country (`0x79f560(ctx, table, 100000, 0)`, or `0x836950(ctx, table,
why)` with a reason string; ctx is the country id from `+0x20`, `country+0x3630` and the type), then asks the country's
resource object at `+0x2f00`: virtual `+0x88` chooses it or the global object at `0x333fab8`, and virtual `+0xb8`(object,
table, why) is the answer. Nothing in it depends on a system, and it writes nothing outside its frame.
`tools/mega_afford_cache.py` re-derives each fact; both routines are the `mega_afford_cache.bin` fixture.

## Tick batching (M-55)

`CInGameIdler::CheckTick` `0xa3e2d0` (1,122 bytes; called once a frame from `0x9ca4fb` and `0xa326b2`) adds the frame time
to the idler's accumulator (`+0x5cc`). When that passes the current speed's turn time (`+0x590` indexes the table
`0x2588630`: 0.3, 0.15, 0.075, 0.04 and 0.0 seconds), it queues `max(min(NUM_COMMANDS_PER_TURN, 10), g_nTicksPerTurn)`
tick commands (computed at `0xa3e471`; the define `0x3341a9c`, the constant 10 at `0x2588320`, `g_nTicksPerTurn`
`0x2a1c844`): each one is `new`ed (`0x21da170`, 0x50 bytes) and posted (`0x68d690`). It returns early while the idler is
stopped (`+0x594`) or busy (`+0x5d0`). In multiplayer (`+0x180`) it also holds back for lagging players. The game state
is `[0x3340908]`; its tick of the day is at `+8`.

`CGameState::HandleTurnTick` `0x2ecf40` runs each tick command: it increments `+8` (`0x2ecffe`), runs the day when the
tick modulo 10 is 0, and the AI (`0x300080`) when it is 4 (`0x2ed38c`). The define is read only by `CheckTick` and by its
29-byte registration thunk `0x40e970`, which tail-calls the int32 define reader `0x41cb30` at load.
`tools/tick_batch.py` re-derives each fact; both routines are the `tick_batch.bin` fixture.

## Unresolved

Actual game TLS, allocator and registry behaviour; exception paths; output aliasing in the economic callback; hook
overhead; any speedup. All of it needs the runtime stages in `VERSION_MAINTENANCE.md`.
