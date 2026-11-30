# Memory pools (C11)

Backlog task C11: reuse hot short-lived allocations through per-thread pools. Static work on Stellaris 4.6.0
(`6b23d65a…`), the second agent. No game was launched.

## Result

Nothing was built, because no allocation path is left that a per-thread pool would serve. Every allocation the engine
makes while it runs already goes through a per-thread pool.

## What already pools

- **Below 128 KB: mimalloc (2^48 `mimalloc_heap`, the third agent).** The engine's `operator new` (`0x21da170`) allocates
  through the C runtime's base allocation, which `mimalloc_heap` hooks, as it hooks the base release, reallocation,
  `calloc` and size routines. mimalloc serves each thread from its own pages, one free list per size class: a small
  allocation and its free on the same thread are a list pop and push, with no lock. A block freed on another thread goes
  back through mimalloc's delayed free list, one atomic operation.
- **128 KB to 8 MB: the allocation cache (2^32 `alloc_cache`, the first agent).** Each thread keeps up to eight big blocks it
  freed and hands them out again while they are still in its core's cache.
- **Above 8 MB:** mimalloc again, from its huge pages. Blocks this big are rare and not rebuilt per day.
- **mimalloc's options.** stellaris-engine-fixes measured `purge_delay=10000` as no gain (+0.5 %, its two pairs
  disagreed) and the large-page options as a loss (`research/Prior Art - stellaris-engine-fixes.md`). mimalloc runs at
  its defaults.

A third pool for the per-day temporaries of the fleet, pop and modifier passes would sit between the engine and
mimalloc and do what mimalloc's thread-local size classes already do.

## What does not go through the C runtime

The executable's imports were scanned for every call of a heap or virtual memory routine:

| Import | Callers | What they are |
| --- | --- | --- |
| `HeapAlloc`, `HeapFree`, `GetProcessHeap` | the C runtime (`0x220e0ac`, `0x220e0ec`, `0x220e1cc`, `0x221efb0`), and `0x1e62ac0` and `0x1e62da0` | The C runtime is hooked. The two engine routines are one chain: `0x1e62da0` is called once, by `0x1e61b40`, and calls `0x1e62ac0` |
| `HeapReAlloc`, `HeapSize` | the C runtime (`0x2210b60`, `0x2204900`) | Hooked |
| `VirtualAlloc` | one routine, `0x1cfb9b0` | Allocates a 0x28-byte descriptor with `operator new` and commits `size + 0x10` bytes |
| `VirtualFree` | 338 routines (`0x1ff4c0` and on) | The matching releases |

`0x1cfb9b0` has 338 direct callers. Each stores the block into a global and is guarded by a test of that global
(`if (!global) global = block(size)`), sizes 8 bytes to about 3 KB; the ones decoded in full then protect the pages
with `VirtualProtect` once they are written. So each block is made once per global, the first time it is asked for,
and released at exit. None is a per-day temporary.

How it was checked: an import scan of the `.text` section for indirect calls and loads through each import slot, then
the callers of `0x1cfb9b0` decoded one by one (the guard test, the store of the result into a global, the
`VirtualProtect` call). The scripts were scratch work; the method is above.

## What would change this

A profile of the owner's late-game save showing allocator time (mimalloc's or the engine's) at the top of a pass would
reopen C11 for that pass. The way to win there would be to keep the pass's own buffer between calls, not another
allocator layer.
