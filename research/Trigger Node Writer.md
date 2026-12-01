# The writer behind the modded load crash, narrowed, and the diagnostic that catches it

The second agent. Follows `research/Modded Boot Crash.md`. Nothing in this note ran in the game: the crashes are the
The reviewer's boots (61 mods, every release feature on), and their logs and dumps are the evidence.

**Result.** The writer is **not named yet**, but the evidence now says what kind of writer it is, and the build carries a
diagnostic made to catch exactly that kind.

- **One writer, every crash.** In all seven crashes (three's lock, four after it), the bad pointer keeps its
  high half and its low 32 bits hold a number between 125,040 and 125,220 (`0x1e870` to `0x1e923`).
- **The field it hits is always at `0xa80` within its 4 KiB page,** whatever object lives there. Victims include a node's
  children pointer at `+0x80` and other objects' vtables at `+0`, which is why two crashes read `0x7ff6…` (the
  executable's half) instead of a heap half. A stale pointer to a freed block of one size class cannot do that, because
  its field's page offset would change with the block. A stale pointer to a **page-aligned block** can. In mimalloc,
  those are the medium blocks, whose size classes are multiples of 4 KiB, so every such block starts on a page.
  - The victims all lie in mimalloc's own address range, and only mimalloc reuses a freed block at once. That is why
    the same mods boot 8 times of 8 without the extension.
- **The earlier lock is not the writer, and it did not help:** with it, 4 of 5 boots crashed (3 of 5 before).
- **The diagnostic:** `freed_block_guard`, a new switch, off in a fresh install. Freed blocks of the guarded sizes are
  never reused and are made inaccessible, so the stale store faults at its own instruction. The log names that
  instruction, its stack, where the block was allocated and freed, the offset and the value stored. The game then goes
  on.

## The seven crashes

| Boot | Fault | Bad value | Field address | Page offset | What the field was |
| --- | --- | --- | --- | --- | --- |
| 09:44 | `+0x3dcd03` | `0x3ff0001e920` | (node not in the dump) | | a children list pointer (`+0x80`) |
| 10:39 | `+0x3dcd00` | `0x5000001e87a` | `0x500e298fa80` | `0xa80` | node `…fa00`, `+0x80` |
| 10:44 | `+0x3dcd03` | `0x3bb0001e87a` | `0x3bb5682fa80` | `0xa80` | node `…fa00`, `+0x80` |
| 11:27 | `+0x3dcd03` | `0x2cf0001e923` | (node not in the log) | | a children list pointer (`+0x80`) |
| 11:31 | `+0x3da46b` | `0x7ff60001e91c` | `0x2f0bb879a80` | `0xa80` | a registered definition's vtable (`+0`) |
| 11:36 | `+0x3dcd06` | `0x7ff60001e870` | `0x37588730a80` | `0xa80` | a child trigger's vtable (`+0`) |
| 11:41 | `+0x3da46b` | `0x7ff60001e921` | `0x5973588ca80` | `0xa80` | a registered definition's vtable (`+0`) |

The 10:39 and 10:44 rows are from the dumps (`research/private/4_6_0_6b23d65a/modded_boot_crash_2026-11-29/`). The other
rows are read from each crash log's registers: `+0x3da46b` is `call [rax+0x60]` after `mov rax,[rcx]` in the end-of-load
check `0x3da420`, so `rcx` is the object and `rax` its vtable. The page offsets agree; the 64 KiB offsets
(`fa80`, `fa80`, `9a80`, `0a80`, `ca80`) do not.

The 10:39 node's neighbours, `0xe0` bytes either side, are intact nodes of the same class. Only its `+0x80` low half
changed, and its `{capacity 1, size 1}` is a real one-child list.

The values fall in two clusters, about `0x1e870`–`0x1e87a` and `0x1e91c`–`0x1e923`, 169 apart: a count, nearly the same
each boot. It is written repeatedly (the last value before the end-of-load walk is the one seen), so it reads like a
running total kept in a block the engine has already freed.

## What the static work ruled out

- **The engine's own vector code.** The composite trigger's children list is an object at node `+0x78`:
  {allocator `0x24d3228`, data `+0x80`, capacity `+0x88`, size `+0x8c`}. Its constructor (`0x3dddf0`) and its growth
  (`0x297320`, from the child reader `0x3dc1e0`) write `+0x80` only as a whole 64-bit pointer.
- **My an earlier change free-site thunks** (`src/heap_swap.cpp`). They pass the return slot and write only the DLL's static rings.
  Every modded boot so far ran with them, so they were checked first.
- **`define_tuning`.** It writes only the executable's own define globals, and only at their own addresses.
- **This DLL's direct stores.** `stellaris_mt.dll` (the crashing build) holds no 32-bit store at `0xa80` or at
  `0xa80 + n × 0x1000` (n up to 31), and none at `0xa40`, `0xa50`, `0xa70` or `0xa78`.
  - Of our layouts, only two use a field at `+0x80` on 4.6.0, and neither runs before the main menu:
    `path_cache.flags_offset` (AI fleet paths) and `pulse_spread.country_type_flags_offset` (a read).
- **The engine's direct stores.** In `stellaris.exe`, every real store at `+0xa80`, `+0x1a80`, `+0x4a80` or `+0xfa80`
  (each routine decoded from its unwind entry) is a 64-bit constructor initialisation or a stack slot in a large frame,
  not a running count.
  - So the writer reaches the field through a computed address or a kept pointer to it, which only a runtime catch
    names reliably.

The 0x1e87a value is not a script hash: the engine's string hash `0x1cf63b0` is MurmurHash3 (32-bit), random-looking.

## The diagnostic: `freed_block_guard`

`src/block_guard.*` (Feature2 bit 25, the second agent). It lives inside the `mimalloc_heap` hooks (`src/heap_swap.cpp`) and
hooks nothing of its own.

- **Guarded sizes:** 193 to 224 bytes (mimalloc's class of the crashed node, which an earlier change suspected) and 3,585 bytes to
  1 MiB. That covers mimalloc's 4 KiB class (3,585 to 4,096 bytes) and the medium blocks, which the page offsets point to, plus the large ones above them.
- **Each guarded block gets pages of its own** in a 256 GiB reserved region. The block ends where its last page ends,
  and the page after it is never committed. At its free, its pages are decommitted, and no address in the region is ever
  handed out twice.
- **A stale access faults at its instruction.** The handler (first in the vectored chain) opens that one page for one
  instruction and single-steps it. A write lands in a scratch page, and a read sees zeros. Then the page is decommitted
  again, and the game goes on. So **with the guard on, the stale store reaches no live object, and the boot should not
  crash**, which is itself a check that the writer is in a guarded size.
- **The log** (`stellaris_mt_guard.log` beside the DLL, one JSON object per line):
  - `start`: the ranges, the region and the budget.
  - `trip`: once per (instruction, kind), with `kind` one of `after_free`, `overflow` or `wild`. It carries the access,
    the address, the offset in the block, the block size, the instruction (`game+0x…` or `smt+0x…`), the thread, the
    value written, the allocation and free sites (`game+0x…`, the first game return addresses above the heap hook), the
    freeing thread, and up to 20 code addresses from the faulting stack. An `smt+0x…` address there names our feature,
    through the DLL's symbols.
  - `count`: a key's repeats, at powers of two.
  - `double_free`: a second free of a guarded block, logged and ignored.
  - `totals`: every 65,536 guarded allocations.
- **Budget:** at most 3 GiB of live guarded pages. Past it, or past the region, new blocks are mimalloc's again
  (`declined` in the totals). Expect a slower load and more memory.
- **Limits:**
  - blocks allocated before the guard started, other sizes, and a mimalloc block realloc'd into a guarded size are not
    watched;
  - while one thread steps over a page, another thread's access to that page passes unseen;
  - a system call that writes a freed block fails instead of faulting;
  - a wild write into a live block is not seen.

### Proof

`tests/block_guard_test.cpp`, in `tools/test.ps1`, runs through the production hook entries on mimalloc, with the test
executable standing in for the game. It passes 37 checks:

- the size ranges and their edges;
- alignment, zeroing, `_msize` and calloc;
- the crash modelled: a 32-bit store of `0x1e87a` at `+0x80` of a freed 216-byte block, logged with its instruction
  (inside the test's own function), offset, size, value, allocation and free sites, and stack;
- the later crashes modelled: a store of `0x1e97c` at `+0xa80` of a freed 12 KiB block;
- a second instruction storing into the same freed block;
- a stale read (sees zeros);
- overflow past a small and a medium block;
- repeats counted, a double free, no address reused;
- realloc inside, out of the guard and to zero;
- eight threads at once, where every stale store is caught and the counts add up.

**Mutations, each caught:**

| Mutation | Checks that fail |
| --- | --- |
| no decommit at the free | 10 |
| freed pages reused | 3 |
| a page left open after its first trip | 3 |
| no guard page between blocks | 2 |

The bit is offered wherever `mimalloc_heap` is (the generator refuses it otherwise). It is an observer, so a fresh
install writes `freed_block_guard = off`. The settings test, `tools/hook_overlaps.py`, `tools/features_table.py`
(FEATURES.md) and the I3 audit (the log file) know it.

## For the reviewer: the diagnostic boots

In `stellaris_mt.ini`, keep every release feature as it is and set:

```
mimalloc_heap = on
freed_block_guard = on
```

Boot the 61-mod playset to the main menu 3 to 6 times. Then send `stellaris_mt_guard.log` (and any
`stellaris_mt_crash.log` or dump) to a worker. What to look for:

1. **The writer:** an `after_free` trip whose `value` is about `0x1e8xx`–`0x1e9xx`. Its `instruction`, `stack`,
   `alloc_sites` and `free_sites` name the code that stores the count and the block it kept after the free. That is the
   fix's target.
2. **If such a trip appears and the boots stop crashing**, the cause is confirmed.
3. **If no such trip appears and a boot still crashes**, the writer's block is not in a guarded size (for example the
   2 KiB class, whose blocks sit at two page offsets). That is evidence too: widening the range is a one-line change in
   `block_guard.hpp`.

The mimalloc-off boots the reviewer is running now are worth finishing. The guard needs `mimalloc_heap` on, and a clean run
with it off confirms the allocator dependence.
