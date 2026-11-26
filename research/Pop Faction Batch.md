# Pop faction batch: not applicable on 4.6.0

stellaris-perf's `pop_faction_batch` (Yidhar, MIT) has nothing to batch on Stellaris 4.6.0 (`6b23d65a…`). The engine
no longer recomputes a faction's support and approval after every pop move. No feature was built, and bit 2^34 stays
free. Static work only: no game was launched. Backlog task P2.

## What they batch on 4.5

On 4.5 every move of pops between pop groups calls `CPopFaction::UpdateSupportAndApproval` for each faction the group
belongs to. A pop-job pass made 325 such calls for 55 factions, 14 ms of the pass. Their option records the calls
inside the monthly colony update and runs one per faction when it ends.

## What 4.6.0 does instead

The faction keeps cached values, and the engine refreshes them once a day in two parallel passes over the factions.
The executable names both:

| Parallel pass (from its type name) | Kernel | What it calls per faction |
| --- | --- | --- |
| `CPopFaction::DailyUpdateCachedValues` | `0x3a10b0` | `0x75d040`, which computes the faction's values from its country's data |
| `CPopFaction::DailyUpdateSelfDoNotReadOthers` | `0x3a1340` | `0x75ec30`, which counts down the faction's timed modifiers and rebuilds its modifier when one ran out |

The faction routines sit beside `pop_faction.cpp` (`0x75d040` to `0x75f2c0`). Their callers are those kernels, the
country update `0x2f3250`, and the GUI (`0x11b8120`). The pop-move code is not among them:

| Routine | Routines reached by direct calls | Faction routines among them |
| --- | --- | --- |
| Move pops between groups, `0x748a50` | 203 | none |
| The job promotion routine, `0xc3fd70` | 188 | none |
| The colony's monthly pass, `0xee2a50` | 501 | none |

So the work their option removes on 4.5 is already done once a day, in parallel, by the engine.

## Limits of this finding

- The reach was followed through direct calls only, six levels deep. A call through a function pointer or a virtual
  table is not followed.
- The 4.6.0 counterpart of their `UpdateSupportAndApproval` is not identified. The executable has no symbol for it.

## What would reopen it

A profile of the running game that shows faction recomputation inside the monthly colony update. The project's
profiling kit (`PROFILING.md`) samples that phase.
