# Allocation cache

Feature `alloc_cache` (bit 2^32). Adopted from stellaris-perf by Yidhar (MIT), their `alloc_cache`, and re-implemented
for Stellaris 4.6.0 (`6b23d65a…`). Static work only: no game was launched. Backlog tasks P2 and C11.

## What the engine does

The engine allocates its big temporary arrays with `operator new` and releases them with `free`. In a battle the
per-fleet targeting tables, hundreds of kilobytes each, are built and released on every combat tick. Each tick takes
a cold block from the heap and gives it back.

## What the cache does

Each thread keeps the last big blocks it freed and gets the same block back from `operator new`, still warm in that
core's cache.

- **Which blocks.** Blocks of 128 KB up to 8 MB that were allocated through `operator new`. Smaller and larger blocks
  go to the engine untouched.
- **How many.** Up to 8 blocks and 8 MB per thread. When a thread's cache is full, the oldest blocks are released.
- **Size classes.** A request is rounded up to a multiple of 64 KB and allocated at that capacity. A kept block serves
  a request of its own capacity or of the capacity one step below.
- **Contents.** A served block is not cleared. `operator new` never promised that.
- **Thread end.** A thread that ends releases everything it kept.

The blocks stay ordinary blocks of the engine's allocator, with no header. The engine can release one at any time.

### The record, and why a size question guards it

The cache records the address and capacity of every big block it allocates, in a fixed table with no lock on the
read side. `free` looks the address up; an address that is not recorded costs one probe.

A record can go stale. The engine can release or resize a recorded block by a path the hooks do not see, such as
`realloc`. The heap may then hand the same address out again as a smaller block. So before a freed block is kept, the
cache asks the allocator's own size routine. The block is kept only when the answer is at least the recorded
capacity; otherwise the record is dropped and the engine's `free` runs. A block that passes really holds that many
bytes, whatever its history.

A block already kept by the same thread is not kept twice.

### Start-up check

Before hooking, the cache allocates one block through the engine's `operator new`, asks the size routine about it and
frees it. When the size routine does not answer for that block, the cache stays off and `SMT_ActiveFeatures` reports
the feature as not active. This is what happens when some other tool has replaced the allocator in a way the size
routine does not follow.

## Where things are on 4.6.0

| What | Address | How it was found |
| --- | --- | --- |
| `operator new` | `0x21da170`, 60 bytes | The allocation call of every array growth; `operator new[]` at `0x21da1b4` jumps to it |
| `operator delete` | `0x21da1ac` | The jump that follows `operator new`; it reaches `free` through one more jump |
| `free` | `0x21e8ed4`, 17 bytes | A stub that jumps to the base release |
| Base allocation (`_malloc_base`) | `0x220e1cc`, 94 bytes | Calls `HeapAlloc` with the heap handle at `0x3336fd0` |
| Base release (`_free_base`) | `0x220e0ac`, 61 bytes | Calls `HeapFree` with the same handle |
| Size routine (`_msize_base`) | `0x2204900`, 57 bytes | Tail-calls `HeapSize` with the same handle |

The DLL hooks `operator new` and `free`, and calls the size routine. `tools/alloc_cache.py` checks the chain from the
instructions: `operator new` allocates through the base allocation, `operator delete` reaches `free`, `free` only
jumps to the base release, the three base routines use one heap handle, and both hooked entries begin with enough
movable bytes for a hook.

## Stacking with a replaced allocator

The cache is a layer above the allocator. It allocates with the engine's `operator new`, releases with the engine's
`free`, and asks the engine's size routine. It hooks none of the base routines. A feature that replaces the base
routines, such as the third agent's `mimalloc_heap`, sits underneath: the cache's calls reach whatever those routines have
become, so the size question is answered by the allocator that owns the block.

stellaris-perf differs here. It hooks the base release and asks `HeapSize` on the C runtime's heap directly, which a
replaced allocator would not answer.

## Proof

- `tools/alloc_cache.py`: six facts hold on 4.6.0. It refused 17 wrong manifest values: every exchange of two
  routines, four real but wrong routines, a zeroed hash, a changed external and a shortened routine.
- `tests/alloc_cache_test.cpp` runs the engine's five routines, relocated and joined as in the game, on a private
  heap whose system calls the test counts. The production hooks sit on the relocated `operator new` and `free`:
  - plain, every allocation and release reaches the heap;
  - hooked, a thread gets its big block back with its contents and no heap call;
  - size classes, the minimum and the thread limit, a block resized in place, a block the size routine cannot answer
    for, a block freed twice, the count and byte limits, a block served a hundred times, and an ended thread;
  - 1,200 big blocks alive at once, half released, and every remaining one found again;
  - eight threads doing random allocations and releases, also of each other's blocks, with every block's contents
    checked before its release;
  - the start-up check against a size routine that fails and one that answers too little;
  - the restore.
- 30 deliberate mutations of the source were each seen to fail. Four survived the first version of the test. One was
  a malformed mutation. Three showed missing cases, which were added: the byte limit on an empty cache, the kept-byte
  count over many reuses, and a lookup that must pass the slot of a released block.

Not provable offline: that the game's threads end through a path that runs the exit callback, and the saving itself.
Their measurement was −7 to −8 % wall time and −16 to −27 % CPU in a large battle; the saving here is not measured.

## What this covers of C11

C11 asks that hot short-lived allocations be reused through pools. The cache covers the big blocks. Small blocks are
not pooled; a replaced allocator is the layer that helps those.
