# Modifier coalescing (C4)

Feature `modifier_coalesce` (bit 2^51), the third agent, backlog task C4. It is built on the first agent's `modifier_cascade_gate`
(bit 2^22; `research/Modifier Cascade Gate.md`) and needs it: without the gate it stays off. Stellaris 4.6.0
(`6b23d65a…`). Static work only: no game was launched.

## The problem it takes on

The gate holds a country's modifier invalidation at two reviewed call sites, `CCountry::InvalidateModifier`
(`0x2d9757`) and the country's relay node (`0xbdce60`). At each one it rebuilds the node at once and cascades to the
children only when the content changed. A country's node is invalidated several times a day from the 102 callers of
`CCountry::InvalidateModifier`. So the gate rebuilds it each time, even when nothing reads it in between. C4 asks that a
node marked dirty many times in one day be recalculated once.

## The rule

For a node that belongs to an **AI** country:

1. The **first held invalidation of a game day** goes through the gate as before: rebuild now, then compare. The
   comparison is stricter than the gate's own. The children are left alone only when the rebuilt content equals both
   the content just before the rebuild and the content the children were last left with. The result is recorded as
   that node's settlement for the day.
2. **Every later held invalidation that day** is left to the engine as it stands. The site has already set the node's
   dirty byte and enqueues it after the call, so the engine rebuilds it once, when its flush or a reader needs it. The
   gate does not rebuild and does not cascade.
3. If the gate cannot read the content after its rebuild, the settlement is forgotten, and the gate's cascade runs as
   it would without this feature.

Human countries, a node whose country is not in the registry (the relay routine falls back to the engine's null
country), and an unknown date (before the game state exists) keep the gate's behaviour exactly.

## What differs from the gate alone

A child (planet, pop group, fleet, ship, army, starbase, leader) built from an AI country may keep content from earlier
in the day. That happens when the country's modifier changes after its first held invalidation of the day. The
engine's own rebuild of the deferred node still sends its category-masked cascades to the children, which are still
linked, so the children covered by those categories are refreshed anyway. The rest catch up at the country's first held
invalidation of a later day, because the comparison in rule 1 includes the content they were left with. This matches
the owner's rule that only the player's empire needs day-by-day precision (2026-11-25).

The one open risk is a country with no held invalidation on later days. Its children stay where they are until the
next one. With 102 callers, a day without an invalidation is unusual, but it is not ruled out statically.

## Where the country is

Each held site's routine sets the node from its country right before `mov rcx, rbx ; call cascade`:

| Site | Instruction | Node offset |
| --- | --- | --- |
| `0x2d9757` | `0x2d9734: lea rbx, [rcx + 0x35e0]` | `0x35e0` |
| `0xbdce60` | `0xbdce40: add rbx, 0xa00` | `0xa00` |

The gate pins both routines by hash, so the DLL reads the offsets from those reviewed bytes at start-up. A routine
without that shape gives no offset, and the feature stays off. `tools/modifier_coalesce.py` finds the same offsets
independently by disassembly. The country is then confirmed through the registry (the full id must match its slot), and
`is_ai` is read as the weekly AI reads it (no human player). No new manifest layout is needed.

## Proof

`tests/modifier_coalesce_test.cpp` runs the production gate and coalescer:

- The two site routines come from the gate's private fixture and sit at their own RVAs in a fake image. Each
  invalidation enters the gate through the site's own `call` instruction, so the gate sees the return address it sees
  in the game. The registry, the date and the countries are laid out with the build's offsets. The rebuild and the
  engine cascade are stand-ins.
- Ten invalidations in one day: the gate alone rebuilds ten times; coalesced, it rebuilds once, and the engine's rebuild
  takes the dirty node once more.
- Human and unregistered countries rebuild every time. A change after the day's first invalidation reaches the children
  on the next day's first one, the relay node is coalesced on its own, and an unknown date coalesces nothing. An
  unreadable result is forgotten.
- A random run covers 60 days over 8 countries (AI and human), with data changes, readers and a daily flush, under five
  seeds. The children hold the node's content after every held invalidation of a human country, and after each day's
  first one of an AI country. The gate alone, on the same sequence, rebuilds 3,600 times; coalesced, 2,592 (−28 %).
- 14 deliberate source mutations, 13 caught. The survivor drops the unknown-date guard in `coalesce_defer`. It is
  equivalent: a settlement is never recorded for an unknown day, so the lookup cannot match. One mutation survived the
  first version of the test (an unreadable result not forgotten), and a case was added for it.

The saving in the game is not measured. The modded-versus-vanilla profile (C1) shows the flush, and
`smt::coalesce_counts()` counts deferred, settled and caught-up invalidations.

## The hook in the gate

`modifier_cascade_gate.cpp` gained one null-by-default pointer, `cascade_gate_coalescer`. With it null the gate is
unchanged, and the gate test passes as before. `configure_modifier_coalesce` sets it before the hooks are enabled.

## Not done

The item's optional second step was to put AI planets' modifier refresh on the weekly cadence through
`smt::ai_cadence_skip`. It did not fall out of this work: planets are children of the country's node, and their own
invalidations do not pass the gate's held sites.
