# C-107: the player-path crash in `mi_malloc`

Caspar, 2026-11-29. Nothing here ran in the game. The Star boots the game; this note says what to look for.

## What crashed

The Star ran step P (the player install) with `build-merged` (C-106 + B-36: `winmm.dll` `8d6b6672…`,
`stellaris_mt.dll` `949c8a14…`) from `2352.02.08.sav`. The loader said `status 0 (ok)`. The game ran 1,539 days at the
fastest speed and then died at 01:19:27: an access violation in `stellaris_mt.dll` at `+0x3875f`.

`llvm-objdump` of that DLL puts `+0x3875f` inside mimalloc's inlined fast path:

```
mi_malloc:
  mov  eax, [_tls_index]
  mov  rcx, gs:[0x58]
  mov  rax, [rcx+rax*8]
  mov  rcx, [rax+0x4a850]      ; this thread's heap (TLS)
  ...
  mov  r8,  [rcx+rax+0xe8]     ; heap->pages_free_direct[size]
  mov  rax, [r8+0x10]          ; page->free
  test rax, rax
  je   generic
  mov  rcx, [rax]              ; +0x3875f: block->next   <- the fault
  mov  [r8+0x10], rcx          ; page->free = next
```

So the heap and the page were sound. The page's free list head, `page->free`, held an address that is not mapped. A
release mimalloc stores each free block's link to the next one in the block's first 8 bytes, unchecked. The head came
from the previous allocation of that size, which read it from the first word of the block it handed out. **That block's
first word had been overwritten while it was free.** This is a write into a freed block, or a write past the end of
the block before it (mimalloc's blocks in one page have the same size and touch), or a double free. Nothing else
produces an unmapped link with a sound page around it.

## What it is not

The suspects in the item, each checked:

| Suspect | Verdict | How |
|---|---|---|
| A free, realloc or msize that sends a block to the wrong heap | No | `heap_swap_owns` is `mi_is_in_heap_region`: the segment map (mimalloc's own 32 MiB segments) or an arena (mimalloc's own reservation). A Win32 heap block can be in neither. The player-path test frees, sizes and reallocates 400 old blocks from 512 threads made after the swap: every one goes to the engine's routines, none to mimalloc, contents intact. |
| A thread made before or after the swap without a mimalloc heap | No | mimalloc's default heap is in native TLS (`_tls_index`), which Windows gives every thread of a DLL loaded with `LoadLibrary`. A thread without a heap takes `_mi_heap_empty` and is set up on its first allocation. The test's threads all start after the swap, as the game's do now. |
| Thread exit: the C runtime frees its per-thread data after mimalloc gave the thread's heap up | No | The test's fiber-local callback, registered after mimalloc's, frees the thread's block and allocates and frees another, on 512 exiting threads, with Windows reusing their thread blocks. mimalloc's checks (below) report nothing. |
| `alloc_cache` beside mimalloc | No | It keeps only blocks of 128 KiB and more, which mimalloc serves from large pages, one block per page, never from the small pages of a free list like the faulting one (the fault is in the path for 1 KiB and less). A kept block stays allocated in mimalloc's eyes. |
| Something only the WinMain start brings | Partly | Starting at WinMain moves almost everything the game allocates, its databases included, onto mimalloc. Injected at 2352, most long-lived engine objects stayed on the Win32 heap. A stale write that lands in a Win32 heap block can do quiet damage; in a mimalloc block it breaks the free list at once. |

## The cause, as far as the evidence goes

A write into freed memory. The writer is not identified: Windows Error Reporting kept no dump and the game's crash
reporter wrote an empty folder, so no register, no stack and no memory survived. Two facts narrow it:

- **stellaris-engine-fixes runs the same swap** (mimalloc under the same five routines, from the very start of the
  process) for its players, and the I11 crash (`research/I11 Crash.md`) was traced to one of our own features writing
  through freed memory (the mechanism was proven; the write itself was not caught). So the writer is more likely in
  this extension than in the game.
- **B-36's fix removed one such writer** (the colony batch's replay over freed pop groups) from `build-merged`. This
  crash happened with that fix in. Either a second writer exists, or B-36's was not the only path of the first one.

This is a "not reproduced" result in the sense of the handbook's D2: the stand-in cannot run the game's day, and the
evidence that would name the writer was never written. The fix below makes sure the next one is.

## The fix

1. **mimalloc checks its free lists** (`src/mimalloc_build.c`, `MI_ENCODE_FREELIST`). Each link is stored encoded with
   per-page keys. A link that does not decode to a block of its own page is reported and dropped; the allocation goes
   on with the page's other lists. The cost of a broken link is a few blocks of one page, not the game. A stale write
   of almost any value fails the check: to pass, it would have to encode a block of the same page with that page's
   random keys. `MI_SECURE` stays 0 (no guard pages, no abort). `tools/build.ps1` now compiles this file in place of
   mimalloc's `static.c`, so the settings live in one place.
2. **The report** (`heap_swap_watch`, `src/heap_swap.cpp`). mimalloc's messages go to `stellaris_mt_crash.log` beside
   the DLL, for example `mimalloc: error: thread 0x…: corrupted free list entry of size 48b at 0x…: value 0x…`. The
   block named is the one that was written into, and the value is what the writer left there (after decoding).
3. **Crash evidence** (`src/crash_dump.*`), installed by `SMT_Initialize` for every start:
   - the first fault in the game or the DLL (access violation, illegal instruction, stack overflow, divide by zero)
     writes `stellaris_mt_crash.dmp` and a line with the module, offset, faulting address and registers, then lets the
     exception go on, so the game's own handling is unchanged. Its vectored handler is registered last, behind the
     features' own fence handlers;
   - the first heap corruption writes `stellaris_mt_heap.dmp`, and the game goes on;
   - a dedicated thread writes each dump while the faulting thread waits. The dump holds every thread's stack and the
     memory it points at, this DLL's data (mimalloc's and the features' state), the game's data, and 64 KiB around each
     register of the faulting thread and around the reported block. No admin rights; nothing is allocated on the
     engine's heap. `dbghelp.dll` is loaded from the system folder by full path.
4. **Step P collects it** (`tools/owner_sitting.ps1`). The mod's start-up writes (`stellaris_mt.log` and the three
   evidence files) are backed up if the owner's folder already holds them, cleared before the start, copied into
   `step_P\` afterwards and listed as `player.crash_evidence`, and the owner's old copies are put back by hash.

## Proof

`tests/heap_swap_test.cpp` (in `tools/test.ps1` as before), on the engine's real five routines, relocated:

- **The player path:** 512 threads made after the swap, eight at a time, over 400 blocks of the old heap and their
  own; each exits through a fiber-local callback that frees and allocates after mimalloc's own exit. No corruption
  reported, no block reached the wrong heap, every content intact.
- **A write into a freed block:** 64 blocks of 48 bytes freed, the last one overwritten with two modifier entries
  `{3000, 47}` `{4000, 57}` (I11's pattern), then 400 allocations of that size. They all succeed; the corruption is
  reported once, naming the written block; `stellaris_mt_heap.dmp` (about 360 KB, `MDMP`) and the report line are
  written.
- **A fault:** a child process installs the evidence and writes to `0x10`. It dies of `0xC0000005` as before (the
  handler changes nothing), leaving `stellaris_mt_crash.dmp` (about 400 KB) and
  `crash: exception 0xc0000005 at …+0x…, write address 0x10, thread …; rax … r15 …`.
- **Mutation:** the same test linked with mimalloc as it was built before (`static.c`, no checks) fails with
  `FAIL: an allocation after a write into a freed block faulted (C-107, …)`: the player path's failure, reproduced.
- `tests/test_owner_sitting.py`'s player install now also plants an old `stellaris_mt_crash.log` and checks it is
  backed up, not taken as this start's, and put back.

## Cost

A scratch benchmark (eight threads, 4 M malloc and free pairs each, sizes 8 B to 4 KB, a 4,096-block window, best of
five): 66 to 69 ns per pair before, 94 to 102 ns with the checks. The check (decode, and "is the next block in this
page") is on every allocation from a free list. stellaris-engine-fixes measured mimalloc at −4.4 % ms per day against
the Win32 heap; the checks give back some of that. The Star's 50-year step P measures what is left: compare main-thread
CPU per day with this run's 0.146 s (vanilla 0.189 s).

## For the Star

- **Rerun step P** with the rebuilt `build-merged`, 50 years from `2352.02.08`. Afterwards look in `step_P\` for
  `stellaris_mt_crash.log` and the dumps (`player.crash_evidence` lists them):
  - a `corrupted free list entry` line means the writer struck again and the game survived it. The value and the
    heap dump's memory around the block show what was written; send them to a worker;
  - `stellaris_mt_crash.dmp` means a fault mimalloc could not absorb (a write into a block in use, or a fault
    elsewhere); its stack names the code.
- **INI-only candidates on today's `build-merged`, for diagnosis only** (the owner's rule: no build ships with a
  feature off). They are independent of each other; `alloc_cache` runs above whichever allocator is underneath.
  - `mimalloc_heap = off`: the writer then lands in Win32 heap blocks. A Windows heap fail-fast (`0xC0000374`,
    `ntdll`) or a fault in game code would confirm a writer independent of mimalloc; a clean run would not clear it,
    since the Win32 heap tolerates many stale writes.
  - `alloc_cache = off`: removes the one feature that keeps freed blocks for reuse. If the crash stops with this off
    and mimalloc on, the cache is the writer's partner (a block it hands out while someone still writes into it).

## After C-107

B-37's note (`research/I13 Writer.md`) has the runs since, the audit of every default-on feature, and the free site
that the report now adds: the engine routine that freed the written block, and the block's first 32 bytes.
