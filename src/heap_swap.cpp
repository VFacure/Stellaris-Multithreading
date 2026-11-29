#include "heap_swap.hpp"
#include "build_guard.hpp"
#include "mimalloc.h"
#include <atomic>
#include <cerrno>
#include <cstring>

// Defined by src/mimalloc_build.c, the one place mimalloc's build settings live.
extern "C" const int smt_mimalloc_free_list_checks;

namespace smt {
MallocBase original_malloc_base=nullptr;
CallocBase original_calloc_base=nullptr;
ReallocBase original_realloc_base=nullptr;
FreeBase original_free_base=nullptr;
MsizeBase original_msize_base=nullptr;

namespace {
std::atomic<std::uint64_t> foreign_frees{0};
std::atomic<std::uint64_t> corruptions{0};
std::atomic<HeapReport> reporter{nullptr};
std::atomic<HeapFault> fault_handler{nullptr};
// mimalloc passes its prefix ("mimalloc: error: ") and its message in two calls; the prefix waits here.
thread_local char pending[96];
// The block the last message on this thread named (" at 0x..."), for the fault handler.
thread_local std::uintptr_t named_block=0;

std::uintptr_t block_named(const char* line) {
    const char* at=std::strstr(line," at 0x");
    if(!at) return 0;
    std::uintptr_t value=0;
    for(const char* c=at+6;;++c) {
        const char d=*c;
        const int digit=d>='0' && d<='9'?d-'0':d>='a' && d<='f'?d-'a'+10:d>='A' && d<='F'?d-'A'+10:-1;
        if(digit<0) return value;
        value=value<<4|static_cast<std::uintptr_t>(digit);
    }
}

void heap_output(const char* message, void*) {
    if(!message) return;
    std::size_t n=std::strlen(message);
    if(!n || (message[n-1]!='\n' && message[n-1]!='\r')) {  // a prefix: kept for the message that follows
        if(n>=sizeof(pending)) n=sizeof(pending)-1;
        std::memcpy(pending,message,n);
        pending[n]='\0';
        return;
    }
    char line[640];
    const std::size_t p=std::strlen(pending);
    std::memcpy(line,pending,p);
    pending[0]='\0';
    if(p+n>=sizeof(line)) n=sizeof(line)-1-p;
    std::memcpy(line+p,message,n);
    n+=p;
    while(n && (line[n-1]=='\n' || line[n-1]=='\r')) --n;
    line[n]='\0';
    if(!n) return;  // mimalloc flushes its start-up buffer, a lone newline, when the output is registered
    named_block=block_named(line);
    if(const HeapReport report=reporter.load(std::memory_order_acquire)) report(line);
}

// Called after the message. Returning goes on with the allocation: mimalloc's own default would abort in a
// MI_SECURE build, and a game is better served by a few lost blocks.
void heap_error(int error, void*) {
    if(error!=EFAULT) return;
    corruptions.fetch_add(1,std::memory_order_relaxed);
    if(const HeapFault fault=fault_handler.load(std::memory_order_acquire)) fault(named_block);
}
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

void heap_swap_watch(HeapReport report, HeapFault fault) noexcept {
    reporter.store(report,std::memory_order_release);
    fault_handler.store(fault,std::memory_order_release);
    mi_register_output(&heap_output,nullptr);
    mi_register_error(&heap_error,nullptr);
    mi_option_enable(mi_option_show_errors);
}

std::uint64_t heap_swap_corruptions() noexcept { return corruptions.load(std::memory_order_relaxed); }

bool heap_swap_checks_free_lists() noexcept { return smt_mimalloc_free_list_checks!=0; }
}
