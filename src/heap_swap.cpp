#include "heap_swap.hpp"
#include "build_guard.hpp"
#include "mimalloc.h"
#include <atomic>

namespace smt {
MallocBase original_malloc_base=nullptr;
CallocBase original_calloc_base=nullptr;
ReallocBase original_realloc_base=nullptr;
FreeBase original_free_base=nullptr;
MsizeBase original_msize_base=nullptr;

namespace {
std::atomic<std::uint64_t> foreign_frees{0};
}

bool heap_swap_owns(const void* block) noexcept { return block && mi_is_in_heap_region(block); }

void* malloc_base_entry(std::size_t size) { return mi_malloc(size); }

void* calloc_base_entry(std::size_t count, std::size_t size) { return mi_calloc(count,size); }  // NULL on overflow

void* realloc_base_entry(void* block, std::size_t size) {
    if(!block) return mi_malloc(size);
    if(!heap_swap_owns(block)) return original_realloc_base(block,size);  // stays on the heap it came from
    if(!size) { mi_free(block); return nullptr; }                         // as the C runtime: free, return NULL
    return mi_realloc(block,size);                                         // NULL on failure, the block untouched
}

void free_base_entry(void* block) {
    if(!block) return;
    if(heap_swap_owns(block)) { mi_free(block); return; }
    foreign_frees.fetch_add(1,std::memory_order_relaxed);
    original_free_base(block);
}

std::size_t msize_base_entry(void* block) {
    return heap_swap_owns(block)?mi_usable_size(block):original_msize_base(block);  // NULL: the engine's own error path
}

bool heap_swap_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& h=build.mimalloc_heap;
    for(const Routine* r:{&h.malloc_base,&h.calloc_base,&h.realloc_base,&h.free_base,&h.msize_base})
        if(!r->size || !expected_code(base+r->rva,r->size,r->sha256)) return false;
    return true;
}

std::uint64_t heap_swap_foreign_frees() noexcept { return foreign_frees.load(std::memory_order_relaxed); }
}
