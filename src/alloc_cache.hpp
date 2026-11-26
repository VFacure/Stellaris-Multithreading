#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Feature alloc_cache (Caspar; adopted from stellaris-perf by Yidhar, MIT: alloc_cache). The engine allocates and
// frees its big temporary arrays (hundreds of kilobytes, rebuilt on every combat tick) with a plain new and free, so
// each tick takes a cold block from the heap and gives it back. This feature keeps the last few big blocks each
// thread freed and hands the same block out again, still warm in that core's cache.
//
// Hooks: the engine's operator new and free. Only blocks of alloc_cache_min_bytes up to the per-thread limit that
// were allocated through operator new are kept. They stay ordinary blocks of the engine's allocator, with no header,
// so the engine can free one at any time. A block's contents are not cleared; operator new never promised that.
//
// The cache is a layer above the allocator. It allocates with the engine's operator new, frees with the engine's
// free and asks the engine's own size routine how big a block is, so it keeps working when another feature replaces
// the allocator underneath. A block is kept only when that size routine says it still holds what the cache recorded
// for its address; this is what makes a block safe that was freed or resized behind the cache's back.
namespace smt {
constexpr std::size_t alloc_cache_min_bytes = 128 * 1024;
// The most one thread keeps, and so the largest block that is ever kept.
constexpr std::size_t alloc_cache_thread_bytes = 8 * 1024 * 1024;
// Blocks one thread keeps at most.
constexpr int alloc_cache_thread_blocks = 8;

// True when the routines the cache hooks and calls hold their reviewed bytes.
bool alloc_cache_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Binds the cache to the running image, then allocates, sizes and frees one block through the engine's routines.
// False when the size routine does not answer for a block of operator new; the hooks must then stay off.
// Call once, before the hooks are enabled.
bool configure_alloc_cache(const unsigned char* base, const AllocCacheLayout& layout) noexcept;

using OperatorNew = void* (*)(std::size_t bytes);
using Free = void (*)(void* block);
extern OperatorNew original_operator_new;
extern Free original_free;
void* operator_new_entry(std::size_t bytes);
void free_entry(void* block);

struct AllocCacheCounts {
    std::uint64_t hits;       // big allocations answered from a thread's cache
    std::uint64_t misses;     // big allocations that went to the allocator
    std::uint64_t evictions;  // kept blocks given back because the thread's cache was full
    std::uint64_t rejects;    // freed blocks not kept because the size routine says they are smaller than recorded
    std::uint64_t untracked;  // big blocks that could not be recorded; they are simply not kept
    std::uint64_t tracked;    // blocks recorded now
};
AllocCacheCounts alloc_cache_counts() noexcept;
}
