#pragma once
#include "build_adapter.hpp"
#include "feature_activity.hpp"
#include <cstddef>
#include <cstdint>

// Feature mimalloc_heap (bit 2^48). Adopted from stellaris-engine-fixes by Anodarai (MIT, `mimalloc`);
// re-implemented here. mimalloc itself is Microsoft's (MIT, third_party/mimalloc-2.1.7).
//
// The executable's static C runtime allocates through five routines (_malloc_base, _calloc_base, _realloc_base,
// _free_base, _msize_base) on one Win32 heap. With the feature on, new blocks come from mimalloc. The DLL starts after
// the game has allocated, so blocks from both heaps live side by side: a block mimalloc does not own
// (mi_is_in_heap_region) is freed, sized and reallocated by the engine's own routine, on the heap it came from. No
// block ever changes heap, so the two never meet.
//
// The hooks stay for the life of the process. Turning them off would hand mimalloc blocks to the Win32 heap, so the
// multiplayer latch keeps them (an allocator changes no game result).
//
// Corruption. mimalloc keeps each free block's link to the next one in the block's first word. A write into a
// block after the engine freed it replaces that link, and a release mimalloc that trusts it faults on the next
// allocation of that size (the 2026-11-29 player-path crash, `mi_malloc`+0x3f). The build compiles mimalloc with
// encoded free lists (MI_ENCODE_FREELIST, tools/build.ps1): a link that does not decode to a block of its own page is
// reported and dropped, and the allocation goes on with the page's other lists. The few blocks behind the broken link
// are lost to that page; the block that was written into is still handed out. The report also names where the block
// was freed (heap_swap_trace_frees).
//
// Known difference: _msize of a mimalloc block is its usable size, which can exceed the size asked for (the Win32 heap
// reports the size asked for). _recalloc, which zeroes from the old _msize, then leaves those extra bytes as they were.
namespace smt {
using MallocBase = void* (*)(std::size_t);
using CallocBase = void* (*)(std::size_t, std::size_t);
using ReallocBase = void* (*)(void*, std::size_t);
using FreeBase = void (*)(void*);
using MsizeBase = std::size_t (*)(void*);
extern MallocBase original_malloc_base;
extern CallocBase original_calloc_base;
extern ReallocBase original_realloc_base;
extern FreeBase original_free_base;
extern MsizeBase original_msize_base;

void* malloc_base_entry(std::size_t size);
void* calloc_base_entry(std::size_t count, std::size_t size);
void* realloc_base_entry(void* block, std::size_t size);
void free_base_entry(void* block);
std::size_t msize_base_entry(void* block);

// True when `block` came from mimalloc (exposed for tests).
bool heap_swap_owns(const void* block) noexcept;
bool heap_swap_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Blocks of the old heap handed back to the engine's routines since the swap (diagnostics and tests).
std::uint64_t heap_swap_foreign_frees() noexcept;

// Routes mimalloc's error and warning messages to `report` (one line each, without a newline), counts its corruption
// errors and calls `fault` after each one with the block its message named (0 when none). Call once, before the hooks
// are enabled. Both run on the allocating thread, inside mimalloc: they must not allocate through the engine.
using HeapReport = void (*)(const char* line);
using HeapFault = void (*)(std::uintptr_t block);
void heap_swap_watch(HeapReport report, HeapFault fault) noexcept;
// Corrupted free list entries (and other EFAULT errors) mimalloc reported since heap_swap_watch.
std::uint64_t heap_swap_corruptions() noexcept;
// Its activity counter (feature_activity.hpp); extension.cpp watches the allocation and free detours.
extern ActivityCounter heap_activity;
// True when this mimalloc checks its free lists (MI_ENCODE_FREELIST).
bool heap_swap_checks_free_lists() noexcept;

// Free sites. A corruption report names the block that was written into, but not who freed it. With this on,
// each thread remembers its last 1,024 frees of mimalloc blocks (realloc's moves included): the block, and the first
// return address on the stack that lies in the game's code, which is the engine routine that freed it (the `free` stub
// and this DLL's own frames sit between). When mimalloc reports a corrupted block, one more line names where that
// block was freed and its first 32 bytes. Cost: a few loads and two stores per free. `image` is the game's module; its
// executable sections are the code searched. Call once, before the hooks are enabled. False when `image` has none.
bool heap_swap_trace_frees(const void* image) noexcept;
// True when a thread still remembers freeing `block`; `site` is then that free's game return address, or 0 when no
// game code was on the stack above the hook (the report, and tests).
bool heap_swap_free_site(std::uintptr_t block, std::uintptr_t& site) noexcept;
}
