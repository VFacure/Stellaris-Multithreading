# Why the freed-block guard caught nothing, and the guard that cannot go blind

Follows a development note on the load crash's writer (not in the repository). Nothing in this note ran in the game: the evidence is the
The tester's four guarded boots of `build-merged` `2d446e23` (61 mods, every release feature on, `mimalloc_heap = on`,
`freed_block_guard = on`), two of which crashed during load, and their logs and dumps.

**Result.** The writer is **not named yet**, and the reason is now known and fixed. The earlier guard ran out of its memory
budget partway through the load and from then on watched nothing, without saying so. The two crashes came after that
point. The guarded crashes also moved the target: the writer's block is most likely between 225 and 3,584 bytes, a range
the earlier guard never covered. The guard is rebuilt so that every freed block is watched, whatever its size, for the whole
load, and its log says when anything is declined.

## Why the guard logged nothing

- **The budget ran out.** One change gave every guarded block pages of its own, with a budget of 3 GiB of live pages
  (786,432 pages). All four logs end on the same line: 1,507,328 guarded allocations, about 861,000 frees, so about
  646,000 live blocks holding about 780,000 live pages, `declined 0`. Most live blocks were therefore one-page blocks,
  which is the 193–224 byte class (the crashed node's): a whole 4 KiB page for each 216-byte node. The next allocation
  was past the budget.
- **The log stopped with it.** The `totals` line was written only from a served guarded allocation. Past the budget
  every guarded size went back to mimalloc (`declined`), nothing was served, so nothing more was written. A boot that
  ran on for minutes after that looked like a log that simply ended.
- **The crashes came after.** The crashes are in the end-of-load check (`0x3dcd06`, the trigger walk, and `0x3da46b`,
  the registered-definition check), the last thing the load does. The two crashed boots' logs end at the same count as
  the two that passed, so both crashed after the budget ran out. From then to the crash, nothing new was guarded.

The crash dumps could not confirm the counters at the crash, which is the second defect below. The logs alone settle
it: four boots, four logs ending at the same allocation count with live pages at the budget.

## What the guarded crashes add

| Boot | Fault | Value | Field address | Page offset | `addr mod 0x200` |
| --- | --- | --- | --- | --- | --- |
| 10:39 | `+0x3dcd00` | `0x1e87a` | `0x500e298fa80` | `0xa80` | `0x80` |
| 10:44 | `+0x3dcd03` | `0x1e87a` | `0x3bb5682fa80` | `0xa80` | `0x80` |
| 11:31 | `+0x3da46b` | `0x1e91c` | `0x2f0bb879a80` | `0xa80` | `0x80` |
| 11:36 | `+0x3dcd06` | `0x1e870` | `0x37588730a80` | `0xa80` | `0x80` |
| 11:41 | `+0x3da46b` | `0x1e921` | `0x5973588ca80` | `0xa80` | `0x80` |
| 13:10 (guard on) | `+0x3dcd06` | `0x1e873` | `0x2ad89117680` | `0x680` | `0x80` |
| 13:14 (guard on) | `+0x3da46b` | `0x1e873` | `0x401a510c480` | `0x480` | `0x80` |

- At `+0x3dcd06` the walk has loaded child `rcx` from the list at `rbx` and its vtable `rax=[rcx]`; at `+0x3da46b` the
  registry check has loaded object `rcx=[rbx+8]` and `rax=[rcx]`. In both guarded crashes the object is otherwise
  intact (read from the dumps, `131033` and `131503`). Only the low half of its vtable is `0x0001e873`.
- **The page offset is not fixed after all.** With the guard on, the fields sit at `0x680` and `0x480`. The earlier reading
  (a page-aligned writer block, field at `+0xa80`) explained the first five crashes but not these two.
- **What holds in all seven is `address ≡ 0x80 (mod 0x200)`.** By chance that is one in four per crash. The victims
  are mimalloc blocks at 128-byte-aligned addresses (the 13:10 list's other children sit at `…7900`, `…8600`, `…9000`,
  `…8500`, `…8580`, `…7180`), and the nodes of 10:39 and 10:44 are 224-byte blocks.
- **So the writer's block is most likely in a 512-byte-aligned class of mimalloc's: 512, 1,024, 1,536, 2,048, 2,560,
  3,072 or 3,584 bytes,** with its field at `+0x80` (or `+0x280` and the like). A freed block of such a class is handed
  out again at once, and the 128- and 224-byte objects that end up over the same address take the store. **the earlier guard
  never covered 225 to 3,584 bytes.** With the guard on, mimalloc's layout changes (the guarded sizes leave it), which is
  why the page offset moved while the `mod 0x200` rule did not.
- The same value in both guarded boots (`0x1e873`) and close values in the others fit the earlier reading of a running count
  stored repeatedly through a kept pointer.

## A second defect: the crash dump dropped the game's data

The guarded crashes' dumps hold 32 thread stacks, the registers' surroundings, and the extension's data section **cut at
8.5 MiB of 14.5 MiB**. The game's own data section (`.data`, 14 MiB) and the extension's TLS template are missing, so the
guard's counters at the crash could not be read.

The cause is in `keep()` (`src/crash_dump.cpp`). Each `VirtualQuery` region became one memory record, and a module's
data section is many regions: pages written since load and pages not yet written differ in protection. The 192 records
ran out partway through the extension's data, and every later range (the rest of it, its TLS, the game's data) was
silently skipped. `settle_ranges()` later merged the adjacent records back into one, which hid the cause. Now a range
that continues the last one kept extends it.

## The guard, rebuilt (`src/block_guard.*`, same switch)

Every block mimalloc_heap serves is watched after its free, in one of two ways (`block_guard.hpp` has the whole contract):

- **Pages, for 3,585 bytes up to 1 GiB.** As before (own pages, decommitted at the free, never reused; a stale access
  faults at its instruction and is logged with its stack, sites, offset and value), but the 193–224 class is gone
  (those blocks now go to the quarantine) and the upper bound rises from 1 MiB to 1 GiB. These blocks commit about what
  mimalloc would commit for them anyway, so the budget rises to 8 GiB of live pages and the region to 1 TiB.
- **A quarantine, for every smaller block** (and for a page-sized block the pages decline). At its free the block is
  zeroed and held back from mimalloc, first in first out, up to 4 Mi blocks or 2 GiB. When it leaves, every byte is read.
  One that is not zero is a stale write, logged once per (free site, size, offset) as `stale_write` with the block, its
  size, the offset, the 32- and 64-bit values there, how many bytes changed, the block's **first word at its free** (an
  object's vtable, which names its class), where it was freed, the freeing thread, and how many frees later it was read.
  Only then does mimalloc get it back. While a block is held, a stale store lands in no live object.
  - It does not name the instruction. The class, the free site and the offset are what lead to the code that kept the
    pointer. If needed, a follow-up can give pages to the one class the report names, and those name the instruction.
- **A block realloc moves is freed through the guard.** Before, `mi_realloc` freed the old block inside mimalloc, out of
  the guard's sight.
- **The log cannot go quiet.** `totals` is written every 2^16 guarded events of either kind, and the first decline of each
  kind (`budget`, `region`, `commit`) writes a `declined` line with the counts at that moment.

Cost, while the switch is on: up to 2 GiB plus 160 MiB held by the quarantine, a clear and a read of every freed block
under 1 MiB, and a page commit and decommit per larger block. Expect a slower load.

## Proof

- `tests/block_guard_test.cpp` (in `tools/test.ps1`), 46 checks through the production hook entries on mimalloc:
  - pages: sizes either side of 3,585 bytes and up to 64 MiB; alignment, zeroing, `_msize`, calloc; the crash modelled
    on a freed 4,000-byte block (+0x80, `0x1e87a`) and on a 12 KiB one (+0xa80); a second instruction, a stale read,
    overflows, a double free, repeats, no reuse, realloc in, out and to zero;
  - the quarantine: **the crash modelled**: a 32-bit store of `0x1e873` at +0x80 of a freed 512-byte object, reported
    with size, offset, value, bytes changed, class and free site; its address not handed out to 1,000 allocations of its
    size while held; 1,000 clean blocks released without a report; the slot bound releasing the oldest block by itself
    (4 Mi frees); a realloc move quarantining the old block, and one moving a mimalloc block onto pages;
  - eight threads freeing and storing into freed blocks of both kinds at once: every store found, the counts add up,
    and the totals go on.
- `tests/crash_dump_test.cpp`: the child splits a writable section into 512 regions, more than the dump has records, and
  marks its last page with its process id. The dump must hold the mark.

**Mutations, each caught** (scratch copies of `src/`; the project's files were never edited for them):

| Mutation | Checks that fail |
| --- | --- |
| no zeroing at the free | 4 |
| nothing held (freed at once) | 9 |
| released without a check | 7 |
| totals counted on page allocations only (the earlier log) | 1 |
| realloc frees the old block inside mimalloc | 2 |
| pages end at 1 MiB (the earlier range) | 2 |
| the dump keeps no continuing range together | 5 |

Not tested: the `declined` lines (reaching 8 GiB of live pages or 1 TiB of address space in a test is not practical; the
code path is three counters and one line).

## For the tester: the diagnostic boots

The build: `build-merged\` (`stellaris_mt.dll` `4d451bd1…`, `winmm.dll` `a6c27f64…`), suite 86 of 86. In its
`stellaris_mt.ini`, keep every release feature as it is and set:

```
mimalloc_heap = on
freed_block_guard = on
```

Boot the 61-mod playset to the main menu **3 times**. Then send `stellaris_mt_guard.log` (and any `stellaris_mt_crash.log`
and dump) to a worker. What to look for:

1. **The writer:** a `stale_write` line whose `value32` is about `0x1e8xx`–`0x1e9xx`, or a `trip` with such a `value`.
   Its `size`, `offset`, `first_word` and `free_sites` name the object that was freed and the engine routine that freed
   it, which leads to the code that kept a pointer to it. Expect it in every boot: the count is written each load, and
   only its landing on a vital field is chance.
2. **If such a line appears and the boots stop crashing,** the cause is confirmed: a store through a pointer kept after
   the free.
3. **If a boot still crashes with no such line,** look at the `totals` and `declined` lines first. A `declined` line, or
   `held` at the slot bound with the crash long after, says the window was too short. No decline and no line says the
   writer is not a stale pointer into a heap block, and the earlier other ideas come next (an out-of-bounds write from a
   neighbour, memory the engine freed outside these hooks).

The crash dump now also keeps the game's data and the whole of the extension's, so the guard's counters at a crash can
be read from it.
