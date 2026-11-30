# Colony monthly batch

Feature `colony_monthly_batch` (bit 2^33). Adopted from stellaris-perf by Yidhar (MIT), their `colony_monthly_batch`
in its default mode, and re-implemented for Stellaris 4.6.0 (`6b23d65a…`). Static work only: no game was launched.
Backlog tasks P2 and C4.

## What the engine does

At the start of a month the engine runs one pass per colony, on the main thread. The pass applies growth, migration,
assembly and decline, one pop group at a time. The amounts were computed before the pass, in parallel.

Every change invalidates the colony's modifier node. The node is then rebuilt by whoever reads it next:

- the triggers of the events the change fires;
- the refresh the engine forces after each change. `OnAddPops` and `OnRemovePops` rebuild the colony's node,
  recompute the colony's cached values (amenities, crime, stability) from it, and invalidate the colony again when a
  cached value changed;
- the refresh of a pop group the change had to create.

The modifier manager's flush also runs a few times inside the passes, and each time it rebuilds every dirty node of
the game.

stellaris-perf measured about 1,300 rebuilds of colony nodes per month start on a late save, and about 14 flushes
inside the passes.

## What the batch does

While a colony's pass runs on a thread:

1. **The colony's node is frozen.** It is rebuilt once, when the pass begins. Every later rebuild request for it on
   that thread is dropped. Each reader inside the pass sees the node as it was when the pass began.
2. **The cached values are left alone.** The recomputation at the two forced-refresh sites is skipped for the colony
   whose pass runs.
3. **The flush is held.** The manager's pending mark stays set, so the next flush after the pass does the work.

When the pass ends:

1. If anything of the colony's was dropped, its node is rebuilt (or cleared, when the colony's clear-node flag is
   set), its cached values are recomputed, and the colony is invalidated. The invalidation makes the engine rebuild
   what was built from the frozen node inside the pass.

Every other rebuild inside the pass, a pop group's included, runs where the engine asks for it. A pop group's rebuild
asks for the frozen colony node first, which is dropped and so owes the colony its refresh at the end. (Until an earlier change the
rebuilds at the three pop group sites were put off to the end of the pass and named by address then. That was the
cause of the I11 crash: `research/I11 Crash.md`.)

A pass that starts while another runs on the same thread runs as the engine's. Other threads are never affected: the
state of a pass belongs to its thread. Another colony touched from inside the pass keeps the engine's forced refresh.

## What differs from the engine

- A reader inside the pass sees the colony's modifier and cached values from the start of the pass. In the engine it
  sees them from after the pass's latest change. An event fired by pop growth that reads the colony's stability gets
  the value from before the month's changes.
- A colony whose amenities or housing move during its own pass gets its cached values once, from the pass's final
  state.
- Dirty nodes wait for the first flush after the pass instead of the flushes inside it. A reader still rebuilds a
  dirty node on demand.

One step is added to their design. They freeze the node as it stands when the pass begins, dirty or not. Here the node
is rebuilt first, so the frozen content is the engine's content for the pass's first reader.

## Where things are on 4.6.0

| What | Address | How it was found |
| --- | --- | --- |
| The colony's monthly pass (`CColony::MonthlyUpdateSerial`) | `0xee2a50`, 592 bytes | Names `colony.cpp`; three arguments; one caller, the serial colony loop of the monthly colony update |
| Its one call | `0xf678e5`, in `0xf67855` | Skipped when bit 2 of the colony's flag word is set |
| Node rebuild (`CModifierNodeBase::Update`) | `0x2d1270`, 137 bytes | The cascade gate's rebuild routine; returns at once for a clean node |
| Cached values (`CColony::MicroUpdateCachedValues`) | `0xef5d90`, 57 bytes | The call that follows the node refresh at both forced-refresh sites |
| Modifier flush (`CModifierNodeManager::Update`) | `0x33be00`, 398 bytes | The task trace's `modifier_flush` target |
| Node clear | `0x3aeae0`, 81 bytes | Called in place of the rebuild when the clear-node flag is set |
| Colony invalidation (`CColony::InvalidateModifier`) | `0xeca8f0`, 107 bytes | Called when the cached values changed |

The colony keeps its node at `+0x120`, the node's modifier at `+0x170` and its flag word at `+0x1210`. A pop group
keeps its node at `+0x18`. A node's dirty byte is at `+0x108`.

| Site | Routine | What it is |
| --- | --- | --- |
| `0xecd632` | the tail of `OnAddPops`, `0xecd608` | the cached values after the forced refresh |
| `0xecd6b4` | `OnRemovePops`, `0xecd660` | the same, after pops leave |
| `0xeceae4` | add-size to a pop group, `0xecea60` | the rebuild of a pop group it had to create |
| `0xecebc6` | move-size to a pop group, `0xeceb10` | the rebuild of the source group's node |
| `0xecebcf` | the same routine | the rebuild of the new group's node |

Their 4.5 sites sit at the same distances from each other: the two forced refreshes are `0x82` bytes apart in both
builds.

`tools/colony_monthly_batch.py` checks each of these from the instructions and refuses a manifest that disagrees.

## How it stacks

- **The task trace** (feature 16) observes the flush too, and one routine takes one hook. With the trace on, the
  trace's observer runs the batch's flush entry, which runs the engine's flush. This chain is in `extension.cpp` and no
  standalone test runs it.
- **The modifier cascade gate** calls the rebuild routine by its address, so its rebuilds pass through the batch's
  hook. A country node is never a frozen colony node, so they reach the engine.
- **The single pop-job pass** and **weekly jobs** hook other routines and are not affected.

## Open risks

Only a live game can measure these. The DLL counts what it did (`smt::colony_batch_counts`).

1. **A reader that needs the node from after a change inside the pass.** The engine's own pass applies amounts
   computed beforehand. A mod's event that reads the colony's modifiers in the middle of the pass gets the values
   from the start of the pass.
2. **Code that expects a flush inside the pass to have rebuilt a node, and reads it without asking for a rebuild.**
   stellaris-perf held 1,051 flushes over 72 months with no mismatch reported.

## Proof

- `tools/colony_monthly_batch.py`: nine facts hold on 4.6.0. Twenty wrong manifest values were tried, one of each
  field, each routine exchange and each kind of wrong site. The tool refused eighteen and the adapter generator
  refused the other two (a site without evidence, and too many sites).
- `tests/colony_batch_test.cpp` runs seven engine routines, relocated: the node rebuild, the node clear, the colony
  invalidation, the tail of `OnAddPops`, `OnRemovePops`, and the add-size and move-size routines. The pass, the
  cached-values routine and the flush are stand-ins behind the production hooks.
  - Plain, every forced refresh and every rebuild runs where the engine puts it.
  - Hooked, a pass freezes its node, each pop group is rebuilt in place, and the colony's own refresh comes once at
    the end.
  - A pop group created inside the pass and then freed (its page loses all access) is rebuilt in place while it lives
    and never touched again (I11).
  - Random passes, plain and hooked, each agree with an independent model in every event and every dirty byte. The
    steps cover reads, invalidations, both forced refreshes on any colony, new and existing pop groups, flushes, a
    pass inside a pass, the clear-node flag and another thread.
  - Seventy new pop groups in one pass, the clear-node flag, a pass that drops nothing, and the restore behave as
    described above. The hooks' counters equal the model's.
- The deliberate mutations of the source and their result are in `SESSION_STATE.md`, in the entry of the item that
  built the feature.

The colonies, pop groups and nodes in the test are test objects laid out as the manifest says. Their measurement was
the month-start monthly update at 370 → 345 ms and 397 → 349 ms; the saving here is not measured.

## What this covers of C4

C4 asks that a planet or empire marked dirty many times in one day recalculates once. The batch does that for a
colony's node during its own monthly pass. It does not coalesce invalidations outside the pass.
