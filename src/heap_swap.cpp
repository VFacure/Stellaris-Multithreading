#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "heap_swap.hpp"
#include "feature_activity.hpp"
#include "block_guard.hpp"
#include "build_guard.hpp"
#include "mimalloc.h"
#include <atomic>
#include <cerrno>
#include <cstdio>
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

// ---- Free sites ----
// One thread's last frees. Only the thread that claimed a ring writes it; the report reads every ring without a lock,
// and a torn entry there costs one wrong line in a diagnostic, never a wrong free.
constexpr std::size_t ring_size=1024;     // a power of two
constexpr std::size_t ring_count=256;     // threads that record at one time; a thread beyond them records nothing
constexpr std::size_t site_scan=12;       // stack slots from a hook's return address searched for the game's code
struct Freed { std::uintptr_t block, site; };
struct FreeRing {
    std::atomic<bool> claimed;
    volatile DWORD thread;
    volatile std::uint32_t next;
    Freed entries[ring_size];
};
FreeRing rings[ring_count];
thread_local FreeRing* own_ring=nullptr;
thread_local bool ring_refused=false;
// Written by heap_swap_trace_frees before the hooks are enabled; read-only afterwards. Zero: nothing is recorded.
std::uintptr_t code_begin=0, code_end=0, image_base=0;
DWORD ring_exit_slot=FLS_OUT_OF_INDEXES;

void WINAPI ring_exit(void* data) {
    if(auto* ring=static_cast<FreeRing*>(data)) ring->claimed.store(false,std::memory_order_release);
}

FreeRing* claim_ring() noexcept {
    const DWORD error=GetLastError();
    FreeRing* found=nullptr;
    for(FreeRing& ring:rings) {
        bool expected=false;
        if(ring.claimed.compare_exchange_strong(expected,true,std::memory_order_acq_rel)) { found=&ring; break; }
    }
    if(found && !FlsSetValue(ring_exit_slot,found)) {  // without the exit callback the ring would outlive the thread
        found->claimed.store(false,std::memory_order_release);
        found=nullptr;
    }
    if(found) found->thread=GetCurrentThreadId();
    ring_refused=!found;
    own_ring=found;
    SetLastError(error);
    return found;
}

// `slot` is the hook's return-address slot, as the engine's call left it. The engine reaches the hooks through its
// `free` stub (a jump) or, with alloc_cache, through this DLL's frames, so the first word from there up that lies in the
// game's code is the engine routine that freed the block. The words read are callers' frames, which are always mapped.
// Out of line, so the free path keeps its short prologue.
__attribute__((noinline)) void record_free(const void* block, const std::uintptr_t* slot) noexcept {
    FreeRing* ring=own_ring;
    if(!ring) {
        if(ring_refused) return;
        ring=claim_ring();
        if(!ring) return;
    }
    std::uintptr_t site=0;
    for(std::size_t i=0;i<site_scan;++i) {
        const std::uintptr_t value=slot[i];
        if(value>=code_begin && value<code_end) { site=value; break; }
    }
    const std::uint32_t at=ring->next;
    ring->entries[at&(ring_size-1)]={reinterpret_cast<std::uintptr_t>(block),site};
    ring->next=at+1;
}

// The report's extra line: where the written block was freed, and what it holds now. Runs inside mimalloc on the
// allocating thread: it reads memory and formats into the stack, and allocates nothing.
void report_free_site(std::uintptr_t block) noexcept {
    const HeapReport report=reporter.load(std::memory_order_acquire);
    if(!report || !block) return;
    char line[400];
    int n;
    std::uintptr_t site=0;
    const bool found=heap_swap_free_site(block,site);
    if(!code_end) n=std::snprintf(line,sizeof line,"mimalloc: free sites are not recorded; the block at 0x%llx holds",
                                  static_cast<unsigned long long>(block));
    else if(!found) n=std::snprintf(line,sizeof line,"mimalloc: no thread remembers freeing the block at 0x%llx; it holds",
                                    static_cast<unsigned long long>(block));
    else if(!site) n=std::snprintf(line,sizeof line,"mimalloc: the block at 0x%llx was freed with no game code on the "
                                   "stack above the hook; it holds",static_cast<unsigned long long>(block));
    else n=std::snprintf(line,sizeof line,"mimalloc: the block at 0x%llx was freed from 0x%llx (game+0x%llx); it holds",
                         static_cast<unsigned long long>(block),static_cast<unsigned long long>(site),
                         static_cast<unsigned long long>(site-image_base));
    if(n<0 || n>=static_cast<int>(sizeof line)) return;
    const auto* bytes=reinterpret_cast<const unsigned char*>(block);
    for(int i=0;i<32 && n+3<static_cast<int>(sizeof line);++i) n+=std::snprintf(line+n,sizeof line-n," %02x",bytes[i]);
    report(line);
}

// Called after the message. Returning goes on with the allocation: mimalloc's own default would abort in a
// MI_SECURE build, and a game is better served by a few lost blocks.
void heap_error(int error, void*) {
    if(error!=EFAULT) return;
    corruptions.fetch_add(1,std::memory_order_relaxed);
    report_free_site(named_block);
    if(const HeapFault fault=fault_handler.load(std::memory_order_acquire)) fault(named_block);
}
}

bool heap_swap_owns(const void* block) noexcept { return block && mi_is_in_heap_region(block); }

// The hooks are entered by MinHook's jump with the engine's return address at [rsp]. Their entries are two
// instructions that pass that slot on (record_free and the freed-block guard read the caller's stack from it), then the
// bodies below. A size the freed-block guard watches (block_guard.hpp) goes to it first while it is on.
extern "C" void* smt_malloc_base_hook(std::size_t size, const std::uintptr_t* slot) {
    if(block_guard_wants(size))
        if(void* block=guard_allocate(size,slot)) return block;
    return mi_malloc(size);
}

extern "C" void* smt_calloc_base_hook(std::size_t count, std::size_t size, const std::uintptr_t* slot) {
    if(block_guard_active && size && count<=SIZE_MAX/size && block_guard_wants(count*size))
        if(void* block=guard_allocate(count*size,slot)) return block;          // a fresh page is zeroed
    return mi_calloc(count,size);                                              // NULL on overflow
}

namespace {
// A mimalloc block's free: held by the freed-block guard's quarantine while it is on, else mimalloc's at once.
void release_block(void* block, const std::uintptr_t* slot) noexcept {
    if(code_end) record_free(block,slot);
    if(!quarantine_free(block,slot)) mi_free(block);
}
}

extern "C" void* smt_realloc_base_hook(void* block, std::size_t size, const std::uintptr_t* slot) {
    if(!block) return smt_malloc_base_hook(size,slot);
    if(guard_owns(block)) return guard_reallocate(block,size,slot,&mi_malloc);
    if(!heap_swap_owns(block)) return original_realloc_base(block,size);  // stays on the heap it came from
    if(!size) {                                                            // as the C runtime: free, return NULL
        release_block(block,slot);
        return nullptr;
    }
    if(block_guard_active) {
        // With the guard on, a block realloc moves is freed through the guard too: the new block is the guard's when its
        // size is, and the old one is quarantined. A block that grows in place is not freed.
        if(mi_expand(block,size)) return block;
        void* moved=smt_malloc_base_hook(size,slot);
        if(!moved) return nullptr;                                         // as the C runtime: the old block stays
        const std::size_t old_size=mi_usable_size(block);
        std::memcpy(moved,block,old_size<size?old_size:size);
        release_block(block,slot);
        return moved;
    }
    void* moved=mi_realloc(block,size);                                    // NULL on failure, the block untouched
    if(code_end && moved && moved!=block) record_free(block,slot);         // the old block was freed inside mimalloc
    return moved;
}

extern "C" void smt_free_base_hook(void* block, const std::uintptr_t* slot) {
    if(!block) return;
    if(guard_owns(block)) { guard_free(block,slot); return; }
    if(heap_swap_owns(block)) {
        release_block(block,slot);
        return;
    }
    foreign_frees.fetch_add(1,std::memory_order_relaxed);
    original_free_base(block);
}

__attribute__((naked)) void* malloc_base_entry(std::size_t) {
    asm volatile("movq %rsp, %rdx" "\n\t" "jmp smt_malloc_base_hook");
}

__attribute__((naked)) void* calloc_base_entry(std::size_t, std::size_t) {
    asm volatile("movq %rsp, %r8" "\n\t" "jmp smt_calloc_base_hook");
}

__attribute__((naked)) void* realloc_base_entry(void*, std::size_t) {
    asm volatile("movq %rsp, %r8" "\n\t" "jmp smt_realloc_base_hook");
}

__attribute__((naked)) void free_base_entry(void*) {
    asm volatile("movq %rsp, %rdx" "\n\t" "jmp smt_free_base_hook");
}

bool heap_swap_trace_frees(const void* image) noexcept {
    if(!image || code_end) return code_end!=0;
    const auto* base=static_cast<const unsigned char*>(image);
    const auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if(dos->e_magic!=IMAGE_DOS_SIGNATURE) return false;
    const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(base+dos->e_lfanew);
    if(nt->Signature!=IMAGE_NT_SIGNATURE) return false;
    // The span from the first executable section's start to the last one's end: the game's code.
    std::uintptr_t begin=0, end=0;
    const IMAGE_SECTION_HEADER* section=IMAGE_FIRST_SECTION(nt);
    for(WORD i=0;i<nt->FileHeader.NumberOfSections;++i,++section) {
        if(!(section->Characteristics&IMAGE_SCN_MEM_EXECUTE)) continue;
        const std::uintptr_t from=reinterpret_cast<std::uintptr_t>(base)+section->VirtualAddress;
        const std::uintptr_t to=from+section->Misc.VirtualSize;
        if(!begin || from<begin) begin=from;
        if(to>end) end=to;
    }
    if(!begin || end<=begin) return false;
    ring_exit_slot=FlsAlloc(&ring_exit);
    if(ring_exit_slot==FLS_OUT_OF_INDEXES) return false;
    image_base=reinterpret_cast<std::uintptr_t>(base);
    code_begin=begin;
    code_end=end;
    return true;
}

bool heap_swap_free_site(std::uintptr_t block, std::uintptr_t& site) noexcept {
    site=0;
    if(!block) return false;
    for(FreeRing& ring:rings) {
        const std::uint32_t next=ring.next;
        const std::uint32_t kept=next<ring_size?next:static_cast<std::uint32_t>(ring_size);
        for(std::uint32_t k=1;k<=kept;++k) {  // newest first
            const Freed& entry=ring.entries[(next-k)&(ring_size-1)];
            if(entry.block==block) { site=entry.site; return true; }
        }
    }
    return false;
}

std::size_t msize_base_entry(void* block) {
    if(guard_owns(block)) return guard_size(block);
    return heap_swap_owns(block)?mi_usable_size(block):original_msize_base(block);  // NULL: the engine's own error path
}

bool heap_swap_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& h=build.mimalloc_heap;
    for(const Routine* r:{&h.malloc_base,&h.calloc_base,&h.realloc_base,&h.free_base,&h.msize_base,&h.instance_build,
                          &h.instance_release,&h.value_release,&h.link_pass.routine})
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

// The activity summary (feature_activity.hpp). Every allocation is the hot path, so none is counted: slots 0 and 1 are
// the allocation and free detours, watched by extension.cpp (live, every new block is mimalloc's); the old heap's
// blocks freed on the old heap and the corruptions reported are read from the counts above.
namespace smt {
namespace {
void read_heap_activity(std::uint64_t (&t)[activity_slots]) noexcept {
    t[2] = heap_swap_foreign_frees();
    t[3] = heap_swap_corruptions();
}
}
ActivityCounter heap_activity{"mimalloc_heap", mimalloc_heap,
                              {{activity_in_place, "allocation detour live"},
                               {activity_in_place, "free detour live"},
                               {activity_other, "old-heap blocks freed on the old heap"},
                               {activity_other, "heap corruptions reported"}},
                              &read_heap_activity};
}
