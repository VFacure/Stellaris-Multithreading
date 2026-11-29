# B-40: the stale stamp into freed 2 KiB objects (I12, the modded load crash)

**Superseded by `research/B-41 Modifier Links.md`:** the writer is Init Game's modifier link pass, the root cause is fixed
there, and the shield below is removed.

Balthazar, 2026-11-29. Static work and dumps only: no game was launched. The evidence is the Star's three guarded boots
of `build-merged` `4d451bd1…` with the 61 mods (`research/private/4_6_0_6b23d65a/guard_v2_boots_2026-11-29/`: three
`*_guard.log`, the crash logs and our own minidumps).

## What the engine does

With the 61-mod playset, the game's load thread keeps pointers to objects of mimalloc's 2,048-byte class (1,793 to
2,048 bytes asked for) after they are freed. Later it stores one 32-bit value, about `0x1e848` + 0 to 0xe2 (125,000 to
125,226), at **+0x280 of each of them**. mimalloc gives an emptied 64 KiB page to whatever size class needs a page
next. So the stores land inside live objects of other classes: a vtable's low half (the crashes at `+0x3da46b`), a
vector's data pointer (`+0x43f096`), and earlier a trigger node's children list (C-108, B-38, B-39).

## The evidence

- **Boot 2's dump** (`150155/stellaris_mt_crash.dmp`). The 64 KiB page at `0x2f7f7bd0000` holds 896-byte objects
  (stride `0x380`, vtable `game+0x2751098` at each start). The value `0x1e870` sits at `0x…b280`, `0x…ba80`,
  `0x…c280` and `0x…ca80`. That is +0x280 of the page's 2,048-byte slots 22 to 25, which cut the 896-byte objects at
  +0, +0x100, +0x200 and +0x300. The first is the crash: the object at `0x2f7f7bdb280` (rcx) has the vtable
  `0x7ff60001e870`, read at `+0x3da46b`. So the writer walked memory that is now 896-byte objects as four 2,048-byte
  objects, allocated in a row (mimalloc hands out a fresh page's slots in order).
- **Boot 1's dump** (`145724`): the same, at slots 10 and 11 of the page at `0x5b18b8f0000`, both `0x1e870`, the
  second one the crash (rcx `0x5b18b8f5a80`).
- **Boot 3's dump** (`150558`): the loop at `+0x43f090` walks a vector whose data pointer at +0x10 reads
  `0x5fb0001e8f1`: the high half of a heap pointer, the low half the stamp.
- **The guard v2 logs.** 12 and 13 `stale_write`s, every one at +0x280 of a quarantined 2,048-byte block (plus one
  64-byte block at `0x…a280`, which is +0x280 of a 2,048-byte slot), detected at release, 4,194,305 frees after each
  free. The quarantine held **every** freed block of 3,584 bytes or less for those 4 Mi frees and found no stamp in
  any block of another size. So the stamped objects were freed more than 4 Mi frees (about a tenth of the load)
  before the stamps. The blocks the log names are later tenants of the same addresses.

## Two readings this round rules out

1. **"The script reader frees its text buffers and keeps writing into them"** (the item's reading). The free sites
   `game+0xc086a4`, `+0xc0866f`, `+0xc0868a` (through `+0x1ce2338`) and `+0xc0858d` (through `+0x1ce15d0`) are one
   routine, `0xc08510`: it rebuilds a script text by splicing replacements into it, from the last edit to the first,
   with the engine's string type (a 16-byte allocator header, then the usual small-buffer string; `0x1ce2220`
   appends, `0x1cdf750` allocates through the header, `0x1d1c5d0` frees). Its 2,048-byte buffers are freed and
   reallocated by the million during the load, so they are the likeliest next tenants of a freed 2,048-byte slot.
   They are victims, not the stamped objects: the stamped objects died a tenth of a load earlier, and in boot 2 the
   stamped slots hold 896-byte objects.
2. **"On the Win32 heap the stamp lands harmlessly."** A model of the sequence on a Win32 heap with the
   low-fragmentation heap on (32 freed 1,900-byte objects, then 2,000 896-byte ones, then the stamps) puts the stamps
   inside live 896-byte objects in 19 of 20 runs; mimalloc does in 20 of 20. Vanilla's survival is the luck of its
   layout, not a property of its heap. Routing the class back to the engine's heap would only move the odds, so it
   is not the fix.

## Who writes it

Not named to the instruction. The writer's object is 1,793 to 2,048 bytes and the field is at +0x280. The stamp is a
32-bit store on the game's load thread (`reader` equals `free_thread` in every stale write). The value is not a
plain counter: the values found in quarantine are not in time order. Statically:

- this DLL has no 32-bit store at +0x280 that could do it (four instructions: two on the stack, one `sub`, one
  constant 1);
- the game has 621 32-bit stores at +0x280. 236 of them store a register into an object off the stack. Three of those
  are fed by a global just before (all constructors), the two in short loops step by 0x310, and none is a loop over
  2,048-byte objects. Too many allocation sites ask for this class (one size, 0x7b0, has over 80) for one to stand out.

Nothing in our features frees these objects: our hooks hand every free to mimalloc or the guard as it comes, and
`alloc_cache` keeps only 128 KB to 8 MB blocks. Whether the stamp is the engine's own or reached through one of our
hooks is settled by the shield's first trip (below). Its `instruction` is `game+…` for the engine, `smt+…` for us.

## The fix: the 2 KiB class's shield

`mimalloc_heap` now always starts the freed-block guard in **shield** mode (`src/block_guard.*`, started in
`src/extension.cpp`). Every block of 1,793 to 2,048 bytes gets a page of its own, in a reserved 1 TiB region, ending
on the page's last byte with an uncommitted page after it. At its free the page is decommitted and its address is
never handed out again. A stale store into it faults. The vectored handler logs it once per instruction (an
`after_free` trip: the instruction, offset, size, value, allocation and free sites, stack), lets it through into a
scratch page and decommits that page again. Nothing is quarantined and no other size is paged. Every other block is
mimalloc's, as before. realloc stays `mi_realloc` unless the new size is the shield's class.

- With `freed_block_guard = on`, the shield becomes the full B-38/B-39 diagnostic, with this class paged too.
- Past its 8 GiB live budget or its region, a block of the class goes back to mimalloc. The first decline is logged.
- **Cost.** One allocation and its free of the class cost about 2.4 µs instead of about 40 ns (`stale_stamp_test`).
  Every other size costs what it did. The live memory of the class doubles (a 4 KiB page per block). How often the
  game allocates this class in play is not measured here: the Star's 10-year step P measures it (vanilla 706.5 s;
  the full build ran 545 to 620 s).

## Proof

`tests/stale_stamp_test.cpp` (in `tools/test.ps1`, group `mimalloc_heap`), through the production hook entries:

- Before the shield, every replay of the sequence (32 objects of 1,900 bytes freed, the page collected, 2,000
  896-byte objects, the stamp `0x1e870` at +0x280 of each freed object) changes live 896-byte objects: up to 31 in a
  replay. This is the crash.
- With the shield, no replay changes a live object, all 160 stamps fault, and the log names the storing
  instruction, `"offset":"0x280"`, `"block_size":1900`, `"value":"0x1e870"`, and the allocation and free sites.
- The sizes, calloc, realloc in and out of the class, and eight threads stamping at once are covered as well.
- 5 of 5 mutations caught (scratch copies of `src/`): the class not paged, no decommit at the free, realloc into
  the class left to `mi_realloc`, the shield quarantining, the shield paging the large sizes.

`tests/block_guard_test.cpp` now expects the diagnostic's two paged ranges.

## For the Star

Boot `build-merged` with the 61 mods 6 times, `mimalloc_heap = on`, `freed_block_guard = off`, every other feature
as released. Then:

- send `stellaris_mt_guard.log`: its `after_free` trips name the writer;
- send any crash log and dump;
- run the 10-year step P from 2352 on vanilla for the speed.

A boot that still crashes with a trip in the log means a second writer, and the trip names it.
