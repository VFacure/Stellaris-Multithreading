# Modifier cascade gate

Feature `modifier_cascade_gate` (bit 2^22). Adopted from stellaris-perf by Yidhar (MIT), their `modifier_cascade_gate`,
and re-implemented for Stellaris 4.6.0 (`6b23d65a…`). Static work only: no game was launched. Backlog tasks P2 and C4.

## What the engine does

A modifier node holds one object's computed modifier: a country, a planet, a fleet, a ship. Nodes depend on each
other. A planet's node is built from its country's node, so the country's node keeps a list of its children.

When game code invalidates a node, three things happen in a row:

1. The node's dirty byte is set.
2. The **cascade** routine marks every child dirty, recursively, and unlinks the children from the node.
3. The **enqueue** routine puts the node in the modifier manager's dirty set.

The next flush rebuilds every dirty node. A reader that needs a dirty node before the flush rebuilds it on the spot,
through the **rebuild** routine.

A country's node is invalidated several times a day, and each time every node of the country is rebuilt: its planets,
pop groups, fleets, ships, armies, starbases and leaders. stellaris-perf measured that the country's rebuilt modifier
is identical to the previous one nine times out of ten, so most of that work changes nothing.

## What the gate does

The gate hooks the cascade routine. A call from a reviewed site, with every category selected, is **held**:

1. The node's content is read under the node's lock.
2. The node is rebuilt at once, on the calling thread, by the engine's own rebuild routine.
3. The content is read again. When it differs, the engine's cascade runs. When it is the same, no child is touched.

The site then enqueues the node as it always does. The node is clean by then, so the flush skips it.

While the gate rebuilds a node, the rebuild itself cascades that node with a category mask. Those calls are dropped.
In the engine's own flow they find no child, because step 2 above unlinked every child before the rebuild.

Every other caller of the cascade routine reaches the engine unchanged.

**Content** is what a child can read from its parent: the modifier's entries (value and type) and its parent records
(multiplier, category, and the source name's own hash). Records are compared as a set, because a rebuild may list the
same records in another order. A source name is a new object at every rebuild, so its address is not content; its
hash virtual is.

The gate leaves the engine's cascade whenever it cannot decide:

- the node's lock is taken. The rebuild takes that lock, and the caller might be the holder;
- the content cannot be read before or after the rebuild: a negative count, a missing array, or a source name whose
  table or hash virtual lies outside the game's image.

## Where things are on 4.6.0

| What | Address | How it was found |
| --- | --- | --- |
| Cascade (`CModifierNodeBase::InvalidateChildren`) | `0x2d18c0`, 884 bytes | Same size and neighbours as the 4.4.6 routine in `Modifier Lifecycle.md`; called by the per-child invalidation |
| Enqueue (`CModifierNodeManager::AddInvalid`) | `0x2d2b50`, 126 bytes | The FNV hash of the node id, then the manager's pending byte |
| Per-child invalidation | `0x2d2bd0`, 99 bytes | Applies the child's mask, sets the dirty byte, calls the cascade and the enqueue |
| Rebuild (`CModifierNodeBase::Update`) | `0x2d1270`, 137 bytes | Takes the slim lock at node `+0x110`, clears the dirty byte, calls the delegate at `+0x48` |
| Merge a modifier in | `0x2c8c00`, 497 bytes | Walks the entries at `+0x38` / `+0x44`, appends a parent record |
| Append a parent record | `0x2d7080`, 479 bytes | Writes a 32-byte record: multiplier `+8`, name `+0x10`, category `+0x18` |
| Empty source name | `0x2a1c7b0` | Its hash virtual, at table offset `0x28`, is `xor eax, eax ; ret` |

The node keeps its id at `+8`, its delegate at `+0x48`, its modifier at `+0x50`, its mask at `+0xfc`, its dirty byte at
`+0x108` and its lock at `+0x110`. The two lock imports are `AcquireSRWLockExclusive` and `ReleaseSRWLockExclusive`.

`tools/modifier_cascade_gate.py` checks each of these from the instructions and refuses a manifest that disagrees.

## The held sites

| Site | Routine | Node |
| --- | --- | --- |
| `0x2d9757` | `CCountry::InvalidateModifier` `0x2d9720` (102 callers) | The country's main node, country `+0x35e0` |
| `0xbdce60` | The relay network routine `0xbdcde0` beside `relay_network_manager.cpp` | The country's relay node, country `+0xa00` |

The relay routine is called from `CCountry::DailyUpdate` (`0x7be712`) and from the relay network update (`0xbdd190`).
stellaris-perf holds three calls on 4.5: the country's own invalidation and two relay invalidations. The first
site is the same call. The second is the 4.6.0 routine that matches their description of the relay invalidations; whether
their other relay call is one of the inlined copies below is not established.

The manifest holds the sites as a list, so adding one is a manifest entry and no code. `--candidates` lists every
full-mask cascade call in the executable with the shape of a held site.

### Sites not held

4.6.0 has inlined copies of both invalidations in other routines: nine more that invalidate a node at `+0x35e0` and
six more at `+0xa00`. They are not held. Each needs evidence of what object it invalidates and of what its routine
does after the call, and none has it yet. They run the engine's cascade, so they cost nothing but the saving.

## What differs from the engine

1. **A child that depended on the country-wide cascade.** A child whose own inputs changed without an invalidation
   of its own is refreshed in the engine by the next country cascade. With the gate it waits for its own next
   invalidation, or for the next change of the country's content. stellaris-perf measured about seven such nodes a
   day on a late save, colonies and planets mostly.
2. **A caller that invalidates before it changes the data.** The gate rebuilds at the invalidation. If the caller
   changes the country's data afterwards, the rebuilt node holds the old content and stays clean until the country's
   next invalidation. The engine would have rebuilt it later, with the new data. stellaris-perf rebuilds at the same
   moment and ships this as its default; they did not report a case. It cannot be ruled out statically for the 102
   callers.
3. **Another thread rebuilding the same node at the same moment.** If another thread rebuilds the node between the
   site setting the dirty byte and the gate reading the content, the gate compares the new content with itself and
   holds the cascade. The site's own dirty byte opens the same window in the engine.

Items 2 and 3 are the open risks. Only a live game can measure them: the DLL counts held, released, suppressed and
undecided invalidations (`smt::cascade_gate_counts`), and the modded-versus-vanilla profile shows the flush.

## Proof

- `tools/modifier_cascade_gate.py`: six groups of facts hold on 4.6.0. It refused 24 wrong manifest values, one of
  each field and each routine exchange.
- `tests/modifier_cascade_gate_test.cpp` runs the engine's rebuild routine and both site routines, relocated, around
  a stand-in cascade behind the production hook:
  - plain, every invalidation cascades and rebuilds nothing;
  - hooked, unchanged content is rebuilt at once and cascades to no child;
  - eleven kinds of change each cascade exactly once;
  - 30,000 random invalidations over six countries agree with an independent comparison;
  - a taken lock, six kinds of unreadable content, content unreadable after the rebuild, a rebuild that invalidates
    another country, a masked call from a held site, other callers, and the restore all behave as described above.
- 34 deliberate mutations of the source were each seen to fail. Two survived the first version of the test: content
  that becomes unreadable after the rebuild, and one site too many with every site valid. Both cases were added.

The node, the modifier and the source names in the test are test objects laid out as the manifest says. The cascade
routine itself is a stand-in: its own instructions are not run. Their measurement was the daily flush at
10,100 → 3,500 rebuilds; the saving here is not measured.

## What this covers of C4

C4 asks that a planet or empire marked dirty many times in one day recalculates once. The gate covers the largest
case stellaris-perf found: the country's and the relay network's cascades. It does not coalesce repeated
invalidations of other nodes, and it does not touch the flush.
