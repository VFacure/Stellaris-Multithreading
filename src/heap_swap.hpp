#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Feature mimalloc_heap (bit 2^48, Melchior). Adopted from stellaris-engine-fixes by Anodarai (MIT, `mimalloc`);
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
}
