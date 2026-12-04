#include "alloc_cache.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <windows.h>
#include <atomic>
#include <initializer_list>

// The address table and the size classes follow stellaris-perf's perf_alloc.cpp (Yidhar, MIT; notice in CREDITS.md).
namespace smt {
OperatorNew original_operator_new = nullptr;
Free original_free = nullptr;

namespace {
constexpr std::size_t step = 64 * 1024;  // recorded capacities are multiples of this
constexpr std::size_t failed_size = static_cast<std::size_t>(-1);

using SizeOf = std::size_t (*)(void* block);
SizeOf engine_size = nullptr;  // written by configure_alloc_cache before the hooks are enabled

// ---- Which addresses are big blocks of operator new, and how big ----
// One word per block: the address (16-byte aligned, so its low 4 bits are free) shifted up, and the capacity in steps
// in the low 12 bits. 0 is an empty slot, 1 a slot whose block left. A lookup ends at the first empty slot.
constexpr std::uint32_t table_bits = 13, table_size = 1u << table_bits, probe_limit = 64;
constexpr std::uint64_t empty = 0, left = 1, capacity_mask = 0xfff;
std::atomic<std::uint64_t> table[table_size];
std::atomic<std::int64_t> tracked{0};

std::uint64_t key_of(std::uintptr_t block) noexcept { return static_cast<std::uint64_t>(block >> 4) << 12; }
std::uint32_t home_of(std::uintptr_t block) noexcept {
    return static_cast<std::uint32_t>((static_cast<std::uint64_t>(block >> 4) * 0x9e3779b97f4a7c15ull) >> (64 - table_bits));
}
std::atomic<std::uint64_t>& slot(std::uint32_t index) noexcept { return table[index & (table_size - 1)]; }

// The recorded capacity of `block`, or 0.
std::size_t recorded(std::uintptr_t block) noexcept {
    const std::uint64_t key = key_of(block);
    const std::uint32_t home = home_of(block);
    for (std::uint32_t k = 0; k < probe_limit; ++k) {
        const std::uint64_t value = slot(home + k).load(std::memory_order_acquire);
        if (value > left && (value & ~capacity_mask) == key) return static_cast<std::size_t>(value & capacity_mask) * step;
        if (value == empty) return 0;
    }
    return 0;
}

bool record(std::uintptr_t block, std::size_t capacity) noexcept {
    const std::uint64_t key = key_of(block), value = key | (capacity / step);
    const std::uint32_t home = home_of(block);
    std::uint32_t free_at = probe_limit;
    for (std::uint32_t k = 0; k < probe_limit; ++k) {
        std::atomic<std::uint64_t>& s = slot(home + k);
        const std::uint64_t seen = s.load(std::memory_order_acquire);
        if (seen > left && (seen & ~capacity_mask) == key) {  // an old record of this address: the block left unseen
            s.store(value, std::memory_order_release);
            return true;
        }
        if (seen <= left && free_at == probe_limit) free_at = k;
        if (seen == empty) break;
    }
    for (std::uint32_t k = free_at; k < probe_limit; ++k) {
        std::atomic<std::uint64_t>& s = slot(home + k);
        std::uint64_t seen = s.load(std::memory_order_acquire);
        if (seen <= left && s.compare_exchange_strong(seen, value, std::memory_order_acq_rel)) {
            tracked.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

void forget(std::uintptr_t block) noexcept {
    const std::uint64_t key = key_of(block);
    const std::uint32_t home = home_of(block);
    for (std::uint32_t k = 0; k < probe_limit; ++k) {
        const std::uint32_t index = home + k;
        std::uint64_t seen = slot(index).load(std::memory_order_acquire);
        if (seen == empty) return;
        if (seen <= left || (seen & ~capacity_mask) != key) continue;
        if (!slot(index).compare_exchange_strong(seen, left, std::memory_order_acq_rel)) return;
        tracked.fetch_sub(1, std::memory_order_relaxed);
        // Slots whose blocks left, at the end of a run, become empty again, so lookups stay short.
        if (slot(index + 1).load(std::memory_order_acquire) == empty) {
            for (std::uint32_t back = index, n = 0; n < probe_limit; ++n, --back) {
                std::uint64_t expected = left;
                if (!slot(back).compare_exchange_strong(expected, empty, std::memory_order_acq_rel)) break;
            }
        }
        return;
    }
}

// ---- What each thread keeps ----
struct Kept { void* block; std::size_t capacity; };
struct ThreadCache {
    std::atomic<bool> claimed;
    int count;
    std::size_t bytes;
    Kept kept[alloc_cache_thread_blocks];  // oldest first
};
constexpr int cache_limit = 512;  // threads that keep blocks at one time; a thread beyond that keeps none
ThreadCache caches[cache_limit];
thread_local ThreadCache* own_cache = nullptr;
thread_local bool cache_refused = false;
DWORD exit_slot = FLS_OUT_OF_INDEXES;  // only for its thread-exit callback

std::atomic<std::uint64_t> hits{0}, misses{0}, evictions{0}, rejects{0}, untracked{0};

void give_back(const Kept& kept) noexcept {
    forget(reinterpret_cast<std::uintptr_t>(kept.block));
    original_free(kept.block);
}

// Nothing stays kept for a thread that is gone.
void WINAPI thread_exit(void* data) {
    auto* cache = static_cast<ThreadCache*>(data);
    if (!cache) return;
    for (int i = 0; i < cache->count; ++i) give_back(cache->kept[i]);
    cache->count = 0;
    cache->bytes = 0;
    own_cache = nullptr;
    cache->claimed.store(false, std::memory_order_release);
}

ThreadCache* claim_cache() noexcept {
    const DWORD error = GetLastError();
    ThreadCache* found = nullptr;
    for (ThreadCache& cache : caches) {
        bool expected = false;
        if (cache.claimed.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) { found = &cache; break; }
    }
    if (found && !FlsSetValue(exit_slot, found)) {  // without the exit callback the blocks would outlive the thread
        found->claimed.store(false, std::memory_order_release);
        found = nullptr;
    }
    cache_refused = !found;
    own_cache = found;
    SetLastError(error);
    return found;
}

ThreadCache* this_thread() noexcept {
    if (own_cache) return own_cache;
    return cache_refused ? nullptr : claim_cache();
}

void* big_new(std::size_t bytes) {
    const std::size_t capacity = (bytes + step - 1) & ~(step - 1);
    ThreadCache* cache = this_thread();
    if (!cache) return original_operator_new(bytes);
    for (int i = 0; i < cache->count; ++i) {
        const std::size_t kept = cache->kept[i].capacity;
        if (kept != capacity && kept != capacity + step) continue;
        void* block = cache->kept[i].block;
        cache->bytes -= kept;
        for (int j = i + 1; j < cache->count; ++j) cache->kept[j - 1] = cache->kept[j];
        --cache->count;
        hits.fetch_add(1, std::memory_order_relaxed);
        return block;
    }
    void* block = original_operator_new(capacity);
    if (block && !record(reinterpret_cast<std::uintptr_t>(block), capacity)) untracked.fetch_add(1, std::memory_order_relaxed);
    misses.fetch_add(1, std::memory_order_relaxed);
    return block;
}

// True when the block was kept; false when the engine's free must run.
bool big_free(void* block) {
    const auto address = reinterpret_cast<std::uintptr_t>(block);
    const std::size_t capacity = recorded(address);
    if (!capacity) return false;
    // The record may be stale: the block may have been freed or resized by a path the cache does not see, and this
    // may be another, smaller block at the same address. The allocator's own answer decides.
    const std::size_t actual = engine_size(block);
    if (actual == failed_size || actual < capacity) {
        rejects.fetch_add(1, std::memory_order_relaxed);
        forget(address);
        return false;
    }
    ThreadCache* cache = this_thread();
    if (!cache) {
        forget(address);
        return false;
    }
    for (int i = 0; i < cache->count; ++i)
        if (cache->kept[i].block == block) return true;  // already kept by this thread: never keep one block twice
    Kept evicted[alloc_cache_thread_blocks];
    int evicted_count = 0;
    while (cache->count > 0 && (cache->count == alloc_cache_thread_blocks || cache->bytes + capacity > alloc_cache_thread_bytes)) {
        evicted[evicted_count++] = cache->kept[0];
        cache->bytes -= cache->kept[0].capacity;
        for (int j = 1; j < cache->count; ++j) cache->kept[j - 1] = cache->kept[j];
        --cache->count;
    }
    cache->kept[cache->count++] = {block, capacity};
    cache->bytes += capacity;
    evictions.fetch_add(static_cast<std::uint64_t>(evicted_count), std::memory_order_relaxed);
    for (int i = 0; i < evicted_count; ++i) give_back(evicted[i]);
    return true;
}
}

bool alloc_cache_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& layout = build.alloc_cache;
    for (const Routine* routine : {&layout.operator_new, &layout.free, &layout.malloc_base, &layout.free_base, &layout.size_base})
        if (!routine->size || !expected_code(base + routine->rva, routine->size, routine->sha256)) return false;
    return true;
}

bool configure_alloc_cache(const unsigned char* base, const AllocCacheLayout& layout) noexcept {
    auto* image = const_cast<unsigned char*>(base);
    engine_size = reinterpret_cast<SizeOf>(image + layout.size_base.rva);
    const auto engine_new = reinterpret_cast<OperatorNew>(image + layout.operator_new.rva);
    const auto engine_free = reinterpret_cast<Free>(image + layout.free.rva);
    void* probe = engine_new(alloc_cache_min_bytes);
    if (!probe) return false;
    const std::size_t answered = engine_size(probe);
    engine_free(probe);
    if (answered == failed_size || answered < alloc_cache_min_bytes) return false;
    exit_slot = FlsAlloc(&thread_exit);
    return exit_slot != FLS_OUT_OF_INDEXES;
}

void* operator_new_entry(std::size_t bytes) {
    if (bytes >= alloc_cache_min_bytes && bytes <= alloc_cache_thread_bytes) return big_new(bytes);
    return original_operator_new(bytes);
}

void free_entry(void* block) {
    if (block && big_free(block)) return;
    original_free(block);
}

AllocCacheCounts alloc_cache_counts() noexcept {
    const std::int64_t now = tracked.load(std::memory_order_relaxed);
    return {hits.load(std::memory_order_relaxed), misses.load(std::memory_order_relaxed), evictions.load(std::memory_order_relaxed),
            rejects.load(std::memory_order_relaxed), untracked.load(std::memory_order_relaxed),
            now > 0 ? static_cast<std::uint64_t>(now) : 0};
}
}

// The activity summary's view of the counts above (feature_activity.hpp).
namespace {
void read_alloc_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    const smt::AllocCacheCounts c = smt::alloc_cache_counts();
    t[0] = c.hits;
    t[1] = c.misses;
    t[2] = c.evictions;
    t[3] = c.rejects;
    t[4] = c.untracked;
}
smt::ActivityCounter alloc_activity{"alloc_cache", smt::alloc_cache,
                                    {{smt::activity_work, "big blocks from a thread's cache"},
                                     {smt::activity_other, "to the allocator"},
                                     {smt::activity_other, "evicted"},
                                     {smt::activity_declined, "not kept: smaller than recorded"},
                                     {smt::activity_declined, "not kept: not recorded"}},
                                    &read_alloc_activity};
}
