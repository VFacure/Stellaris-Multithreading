# Pop-job node batch

Feature `pop_jobs_node_batch` (bit 2^35). Adopted from stellaris-perf by Yidhar (MIT), their `pop_jobs_node_batch` in
its default mode, and re-implemented for Stellaris 4.6.0 (`6b23d65a…`). Static work only: no game was launched.
Backlog tasks P2 and C4.

## What the engine does

The pop-job assignment ends with a promotion loop. A promotion moves pops from one pop group into the pop group of
the job's category. When that group does not exist yet, the routine creates it. After a move into a group it created,
the routine rebuilds two modifier nodes at once: the source group's and the new group's.

A pop group's node is built from its colony's node, and the colony's from the planet's. A group's rebuild
invalidates both again, so each of the two rebuilds also rebuilds the colony's and the planet's node.

stellaris-perf measured 267 such calls in the first monthly pass on a late save, 6.1 ms of a 50 ms pass. They watched
the nodes afterwards: about half were never read again before the next pass.

## What the feature does

The two rebuild calls are skipped. Both nodes stay dirty. Their next reader rebuilds them, as it does for any node
the engine invalidates.

The feature shares the node rebuild hook with the colony monthly batch (`src/colony_batch.*`). A call that returns to
one of the two reviewed sites is dropped. Every other call of the rebuild routine is untouched by this feature.

A move into a pop group that already existed makes no rebuild in the engine, and nothing changes there.

## Where things are on 4.6.0

| What | Address | How it was found |
| --- | --- | --- |
| Node rebuild (`CModifierNodeBase::Update`) | `0x2d1270`, 137 bytes | The routine the cascade gate and the colony batch use |
| The promotion routine | `0xc3fd70`, 1,918 bytes | Names `GROWTH_CAT_PROMOTION`; holds the two calls |
| The source group's rebuild | `0xc4033b` | `lea rcx, [r14+0x18]` then the call |
| The new group's rebuild | `0xc40344` | `lea rcx, [rdi+0x18]` then the call, right after the first |

Their 4.5 sites are nine bytes apart, as these are.

`tools/pop_jobs_node_batch.py` checks, from the instructions, that the two calls come back to back after two moves
into a pop group a call on that path returned, and that the path for an existing pop group jumps past both.

## What differs from stellaris-perf

They skip the two calls only while a pop-job pass runs: a window their plugin opens around every call of the job
routine. Here the calls are skipped whenever they are made.

On 4.6.0 the promotion routine is reached by a tail jump from one routine, `0xc40a90`. That routine has four callers:
the job routine (`0xc2fb28`), two calls in `0xf661f0`, and one in `0x194f400`. The last three are not inside the job
routine. Their promotions lose the two rebuilds too. The reason the skip is safe does not depend on the caller: the
nodes are dirty, and a reader that asks for a dirty node rebuilds it.

## Open risk

A reader that uses a pop group's node without asking for a rebuild first, because the engine had just rebuilt it. Such
a reader would see the node's last content. None is known. stellaris-perf ships the skip as its default and reported
no case. Only a live game can measure it; the DLL counts the skipped calls (`smt::pop_jobs_node_skipped`).

## Proof

- `tools/pop_jobs_node_batch.py`: four facts hold on 4.6.0.
- `tests/pop_jobs_node_batch_test.cpp` runs the engine's own promotion code and rebuild routine, relocated. The
  promotion routine is entered where its two paths part and left at its next call, with the registers and the frame
  those instructions read.
  - Plain, a move into a created pop group rebuilds both dirty nodes at once. A move into an existing pop group
    rebuilds nothing.
  - Hooked, neither node is rebuilt, both stay dirty, and a later reader rebuilds each one once.
  - Random promotions, with the hook switched on and off, each follow that rule.
- The deliberate mutations of the source and the wrong manifest values, with their results, are in
  `SESSION_STATE.md`, in the entry of the item that built the feature.

Their measurement was the first pop-job pass at 49.8 → 41.4 ms; the saving here is not measured.
