# I11: the in-game crash of the release defaults

The second agent, 2026-11-29. The crash is the one from step B of the 2026-11-28 sitting: `build-merged` with the
release defaults, from the 2352.02.08 save, at about 2361.10. Its evidence is in
`research/private/4_6_0_6b23d65a/owner_sitting_2026-11-28_1942/crash_step_B/`. Nothing in this note ran in the game.

## What the minidump shows

**The fault.** On game job thread `0x3db0`, the modifier merge routine `0x2c8c00` runs `call [rax+0x40]` at `0x2c8c28`.
It reads its source's vtable (`mov rax,[rdx]`). The source, `rdx = r12 = 0x1629002bb88`, holds `0xbb8` where its
vtable should be, so the call reads `0xbf8` (the exception's second parameter).

**The call chain.** Return addresses read from the stack, checked against `.pdata` and the call instruction before
each:

| Frame | Address | What it is |
| --- | --- | --- |
| 1 | `0x2c8c28` | the modifier merge (the cascade gate's `merge` routine, which no hook touches) |
| 2 | `0x406ec6` | its wrapper, `0x406e90` |
| 3 | `0xdea0de` | `0xdea090`: merge a component template's modifier holder at `+0x478` into a stack accumulator |
| 4 | `0xde921f` | `0xde8df0`: a ship design's stats, one call of frame 3 per component slot |
| 5, 6 | `0xcc515e`, `0xcc172b` | the AI minister code that values designs |
| 7, 8 | `0x1cb144b`, `0x1cb12d8` | the base AI planner `0x1cb0f70` (behind `weekly_ai`'s `ai_planner_entry`) |
| 9 | `stellaris_mt.dll+0x28571` | `country_ai_update_entry` (`ai_weight_cache`), the call into the country AI update |
| 10 | `0xc93b7f` | the engine's parallel AI update job |

**The object.** `0x1629002bb88 - 0x478 = 0x1629002b710` is a component template: its vtable `0x256c530` is installed
by the constructor `0x726200`, and its key at `+0x20` reads `SMALL_ARMOR_4`. The base constructor `0x71bc80` builds two
modifier holders (`0x1ca500`, 0x180 bytes each), at `+0x2f8` and at `+0x478`. A holder is laid out as:

| Offset | Field | At `+0x2f8` (intact) | At `+0x478` (the crash) |
| --- | --- | --- | --- |
| `+0x00` | vtable `0x251d940` | `0x251d940` | **`0xbb8`** |
| `+0x08` | small vector's vtable `0x251efe8` | (not in the dump) | **`0x2f`** |
| `+0x10` | its data pointer, to `+0x20` | (not in the dump) | **`0xfa0`** |
| `+0x18` | its capacity 4 and count | (not in the dump) | **`0x39`** |
| `+0x20` | its inline ints | | `47` |
| `+0x30` | the modifier (vtable `0x251f008`), entries at `+0x38`, inline at `+0x48` | | intact: one entry, `{3000, type 47}` |
| `+0x88` … `+0x180` | the rest | | identical in layout to the intact holder |

Exactly the first 32 bytes of the holder are wrong. They hold two modifier entries in the engine's 16-byte form
(`{int64 value, int32 type}`): `{3000, 47}` and `{4000, 57}`, that is 3.0 of modifier 47 (the armour component's own
entry) and 4.0 of modifier 57. Something **appended two merged modifier entries through a destination pointer that
pointed at this holder**.

**The writer is not on the stack.** The template was allocated before injection: it lies in the process heap
(`0x162…`), while the game's allocations after injection go to mimalloc (`0x26c…`, `heap_swap`). It was never freed.
So no stale pointer to a freed block can have landed on it. The bytes came through a pointer *read from* memory that
another object reused. That is the signature of a modifier node rebuilt after its owner was freed: the engine's rebuild
reads the node's sources and its own entry storage from the node's memory. If that memory now belongs to something
holding pointers to component template holders, the rebuild merges those holders and writes the merged entries through
one of them.

The other 36 threads were idle at the dump. The pointer `0x1629002bb88` also sits on thread `0x2414`'s stack, which is
the game's crash reporter: those slots are an unwind history table and a copy of the faulting context.

## Which feature

Every default-on feature that writes or rebuilds modifier data was read for one property: does it ever make the engine
rebuild or write into a node *named by an address it kept from earlier*?

| Feature | Verdict |
| --- | --- |
| `colony_monthly_batch` (pop group part) | **Yes.** `node_rebuild_entry` recorded the node of each pop group a colony's monthly pass rebuilt at a reviewed site (add-size `0xeceae4`; move-size `0xecebc6`, the *source* group, and `0xecebcf`, the destination), up to 64 a pass, and `colony_monthly_pass_entry` rebuilt them by address after the pass returned (`src/colony_batch.cpp`, before this change, lines 101–104 and 146). A group freed between its request and the end of the pass was rebuilt from freed memory. The feature's own note listed this as open risk 2 (`research/Colony Monthly Batch.md`). |
| `modifier_cascade_gate`, `modifier_coalesce` | No. The gate rebuilds the node the engine's own call hands it, at once. Coalesce only compares a kept address with the one the engine hands over. |
| `colony_monthly_batch` (colony part), `pop_jobs_node_batch` | No. The colony is the pass's own argument. The pop-job part only drops two calls, leaving the nodes dirty for their next reader. |
| `ai_weight_cache`, `weekly_ai` (the DLL frames on the stack) | No. The country update entry only counts. The weight cache writes 8 bytes to the engine's own out pointer. The planner gate skips or calls the planner, and runs its counters. |
| `modifier_scratch` | No. It repeats the engine's own inline-slot hit of `0x34ef50` exactly. |
| `ai_build_plan_keep` | No. It keeps plan items that the plan owns (`Clear` `0xc5eaa0` deletes them), and `ResolveColony` `0xd0a660` finds colonies by id with a full-id check. |
| `alloc_cache`, `mimalloc_heap` | No. Every stale size record is checked against the allocator's own size before a block is kept. Foreign blocks go back to the heap they came from. |
| `combat_no_copy`, `ai_ship_regen_weekly`, `ship_exp_idle` | No. They hand the engine its own const object, or skip a call. None keeps a pointer. |

Across that list, the pop group replay is the only code in the DLL that names an engine object by an address kept past
the engine's call for it. Its failure mode is the one the dump shows.

**What is not proven.** The minidump holds the victim, not the write. Whether a monthly pass frees a group it created
or emptied before it returns was not traced through the pass's 22 callees. The engine's own vanilla runs that day went
about 150 game years without this crash (the 50-year step A, and the roughly 100-year unmodded first attempt at step B).
The modded runs had one crash in about 20 game years. The reviewer's 50-year run from the 2352 save is the check.

## The fix

`colony_monthly_batch` no longer puts any rebuild off. Inside a colony's pass, a pop group's node is rebuilt where the
engine asks for it, as in the engine. The batch keeps what makes it pay: the colony's node is frozen (its rebuild
requests inside the pass are dropped), its cached values are left to the end, and the flush is held.

A group rebuilt inside the pass is built from the frozen colony node. Its rebuild asks for the colony's, which is
dropped and so marks the colony's refresh as owed. When the pass ends, the colony is rebuilt, its cached values are
recomputed, and `invalidate_colony` marks the colony's dependants dirty through the engine's own lists. So every group
built during the pass is rebuilt from the final state, exactly as the replay intended, and the batch names no object but
the colony.

**Cost.** The deferral did not save rebuilds by itself. It only moved them, and a node already clean returns at once.
It could save the repeat rebuilds of a group asked for several times in one pass. The colony's node, which each of
those rebuilds would have refreshed first, stays frozen either way. The loss is the second and later rebuilds of a group
touched more than once in a month's pass. That is a small share of the batch's measured gain, which comes from the
frozen colony node and the held flush. It cannot be measured outside the game.

## Proof

`tests/colony_batch_test.cpp`, with the engine's own rebuild, clear, invalidate, add-size and move-size routines,
relocated:

- **The I11 case.** A pass creates a pop group whose node sits on a page of its own. The group is then freed (the page
  loses all access), and the pass goes on and ends. The group's node is rebuilt once, in place, while it lives, and is
  never touched again. A vectored handler turns any later touch into `FAIL: a pop group freed inside the pass had its
  node touched after it was freed (I11)`.
- The anchor pass, the many-groups pass (70 new groups, each rebuilt in place, in order), and the 4,000-round
  differential against the independent model, which now has no deferral.
- **The mutation.** Putting the old replay back makes the I11 case fail with that message. The run is recorded in
  the earlier queue entry.
