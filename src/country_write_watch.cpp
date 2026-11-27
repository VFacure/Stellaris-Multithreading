#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "country_write_watch.hpp"
#include "build_guard.hpp"
#include "country_owned.hpp"
#include "weekly_ai.hpp"
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace smt {
WatchedRoutine original_watch_candidates[watch_candidate_capacity]{};
WatchMallocBase original_watch_malloc=nullptr;
WatchCallocBase original_watch_calloc=nullptr;
WatchReallocBase original_watch_realloc=nullptr;
WatchFreeBase original_watch_free=nullptr;
namespace {
constexpr std::uintptr_t page_size=0x1000;
constexpr std::size_t maximum_ranges=4096;    // watched objects in one window
constexpr std::size_t maximum_spans=32768;    // protected page runs in one window (watch_heap fences every region)
constexpr std::size_t maximum_own=8192;       // blocks one window's run allocates (watch_heap)
constexpr std::size_t maximum_owned=512;      // blocks a window finds owned before the run starts (watch_heap, C-104)
constexpr std::size_t maximum_contested=1024; // objects the other countries' lists name, for one window
constexpr std::size_t pointer_vector_size=0x18;      // a scratch pool vector: vtable, data, int32 capacity, int32 count
constexpr std::uint32_t scratch_element_limit=1u<<20; // elements one scratch buffer may hold; more is not a buffer of ours
constexpr std::size_t maximum_unfenceable=64; // allocations whose protection the system refuses to change
constexpr std::size_t maximum_kept_open=2048; // allocations a heap fence leaves open: stacks, TEBs, the PEB
constexpr std::size_t maximum_kept_pages=256;  // single heap pages it leaves open: the vectored handler entries
constexpr std::size_t maximum_keys=32768;     // distinct trips in the log; a copy loop makes one per element it stores
constexpr std::size_t maximum_steps=32;       // threads stepping over a page at one moment
constexpr std::size_t step_pages=4;           // pages one instruction can touch
constexpr std::size_t stack_depth=8;
constexpr std::uint64_t totals_every=256;     // windows between two totals lines
constexpr DWORD trap_flag=0x100;

std::uintptr_t page_floor(std::uintptr_t address) noexcept { return address&~(page_size-1); }
std::uintptr_t page_ceil(std::uintptr_t address) noexcept { return (address+page_size-1)&~(page_size-1); }
template<class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

// A watched object: a country (tag = its id) or a global (tag = its index in the layout).
struct Range { std::uintptr_t begin,end; std::uint32_t tag; bool global; };
// What a trip touched. `objects` spans hold countries and globals (a byte of them in no range is a neighbour's);
// `image` and `heap` spans are watch_heap's fence, `own` is a heap write into a block the run allocated, and `owned` one
// into memory the window found owned before the run started: an object the subject's lists name, or the watching
// thread's own scratch pool (country_owned.hpp, WatchThreadScratch).
enum Target : std::uint8_t { country_target, global_target, image_target, heap_target, own_target, owned_target };
enum SpanKind : std::uint8_t { objects_span, image_span, heap_span };
// A run of whole pages this window protected, with the protection it had.
struct Span { std::uintptr_t begin,end; DWORD original; bool no_access; SpanKind kind; };
struct Block { std::uintptr_t begin,end; bool owned=false; };
// A thread that was let through a protected page for one instruction.
// `code` is the instruction that tripped: a repeating string instruction traps after every element, and its pages stay
// open until it is done, so a block copy trips once per page and not once per byte.
struct Step { DWORD thread=0; std::uint64_t generation=0; std::uintptr_t code=0; std::uintptr_t pages[step_pages]{}; std::size_t count=0; };
struct Trip {
    bool used=false,reported=false;
    // The key.
    std::uint8_t candidate=0; bool write=false,global=false,bystander=false; Target target=country_target;
    std::uint32_t global_index=0,offset=0; std::uintptr_t code=0;
    std::uint16_t section=0;  // the save watch's section (candidate save_candidate)
    // The first sighting.
    std::uint32_t subject_country=0,target_country=0; std::uintptr_t address=0;
    std::uintptr_t stack[stack_depth]{}; std::size_t depth=0;
    std::uint64_t count=0,written_count=0;
};

// Written once by configure_country_write_watch before a hook is enabled, then only read.
const unsigned char* image=nullptr;
std::uint32_t image_bytes=0;
WeeklyAiLayout weekly{};
CountryWriteWatchLayout bound{};
bool trap_reads=false;
bool fence_heap=false;
std::uintptr_t user_lowest=0,user_highest=0;
HANDLE log_file=INVALID_HANDLE_VALUE;
using QueryThread=LONG(NTAPI*)(HANDLE,int,void*,ULONG,ULONG*);
QueryThread query_thread=nullptr;
// THREAD_BASIC_INFORMATION (class 0 of NtQueryInformationThread).
struct ThreadBasic { LONG exit_status; void* teb; void* process; void* thread; ULONG_PTR affinity; LONG priority; LONG base_priority; };
// The thread whose window has the heap fenced: the allocation entries read it without the lock and lock only when it
// is their own.
volatile DWORD fenced_thread=0;
// The watch's own vectored handler entry, and ntdll's image: exception dispatch writes a reference count beside each
// entry (ntdll's list head, then per entry Flink, Blink and a pointer to its count, which are heap blocks). A fenced
// entry would fault inside the dispatch that is handling a fault, so those pages stay open.
void* handler_entry=nullptr;
std::uintptr_t ntdll_begin=0,ntdll_end=0;

// The save watch (save_split.hpp): written once by configure_save_watch before a section hook runs, then only read.
// Its windows use the candidate index past the country candidates.
constexpr std::uint8_t save_candidate=watch_candidate_capacity;
const SaveSection* save_sections=nullptr;
std::size_t save_section_count=0;
constexpr std::size_t maximum_own_ranges=4;

// Everything below is guarded by `lock`: the open window, the stepping threads, the trips and the totals.
SRWLOCK lock=SRWLOCK_INIT;
bool armed=false;
std::uint64_t generation=0;
DWORD subject_thread=0;
std::uint32_t subject_country=0;
std::uint8_t subject_candidate=0;
std::uint16_t subject_section=0;
Range ranges[maximum_ranges];
std::size_t range_count=0;
Span spans[maximum_spans];
std::size_t span_count=0;
// The window before this one: a thread that tripped just before it closed finds its page here and simply retries.
Span previous_spans[maximum_spans];
std::size_t previous_count=0;
Step steps[maximum_steps];
Block own_blocks[maximum_own];
std::size_t own_count=0;
// Allocations the system would not protect (a refused VirtualProtect at fence time, C-104): each is logged once with
// its error and skipped from then on. Nothing was changed there, so nothing needs restoring; the log names the hole.
struct Unfenceable { std::uintptr_t allocation,begin; std::size_t size; DWORD protect,type,error; bool reported; };
Unfenceable unfenceable[maximum_unfenceable];
std::size_t unfenceable_count=0;
Trip trips[maximum_keys];
WatchTotals totals{};
std::uint64_t unreported=0,windows_at_totals=0;

struct Guard {
    Guard() noexcept { AcquireSRWLockExclusive(&lock); }
    ~Guard() { ReleaseSRWLockExclusive(&lock); }
};

// `list` is sorted by begin (arm sorts it), and its spans do not overlap.
const Span* span_of(const Span* list,std::size_t count,std::uintptr_t address) noexcept {
    const Span* after=std::upper_bound(list,list+count,address,[](std::uintptr_t value,const Span& span) { return value<span.begin; });
    if(after==list) return nullptr;
    const Span* found=after-1;
    return address<found->end?found:nullptr;
}
const Block* own_block(std::uintptr_t address) noexcept {
    // The newest blocks first: a run writes most into what it allocated last.
    for(std::size_t i=own_count;i-->0;) if(address>=own_blocks[i].begin && address<own_blocks[i].end) return &own_blocks[i];
    return nullptr;
}
bool refused(std::uintptr_t allocation) noexcept {
    for(std::size_t i=0;i<unfenceable_count;++i) if(unfenceable[i].allocation==allocation) return true;
    return false;
}
const Range* range_of(std::uintptr_t address) noexcept {
    // `ranges` is sorted by begin: the last range that starts at or before the address is the only one that can hold it.
    const Range* after=std::upper_bound(ranges,ranges+range_count,address,
                                        [](std::uintptr_t value,const Range& range) { return value<range.begin; });
    if(after==ranges) return nullptr;
    const Range* found=after-1;
    return address<found->end?found:nullptr;
}
bool writable(DWORD protection) noexcept {
    const DWORD kind=protection&0xff;
    return !(protection&PAGE_GUARD) && (kind==PAGE_READWRITE || kind==PAGE_WRITECOPY);
}
// Whether the access that just faulted would succeed now (its page was opened again since).
bool accessible_now(std::uintptr_t address,bool write) noexcept {
    MEMORY_BASIC_INFORMATION info{};
    if(!VirtualQuery(reinterpret_cast<const void*>(address),&info,sizeof(info)) || info.State!=MEM_COMMIT || (info.Protect&PAGE_GUARD))
        return false;
    const DWORD kind=info.Protect&0xff;
    if(write) return kind==PAGE_READWRITE || kind==PAGE_WRITECOPY || kind==PAGE_EXECUTE_READWRITE || kind==PAGE_EXECUTE_WRITECOPY;
    return kind!=PAGE_NOACCESS && kind!=0;
}

// The registry's country objects other than `subject`, then the globals, sorted by address.
void collect_ranges(const unsigned char* subject) noexcept {
    range_count=0;
    const auto add=[](std::uintptr_t begin,std::size_t size,std::uint32_t tag,bool global) {
        if(range_count==maximum_ranges) { ++totals.unwatched_objects; return; }
        ranges[range_count++]={begin,begin+size,tag,global};
    };
    const auto* registry=load<const unsigned char*>(image+weekly.country_registry_global_rva);
    const std::uint32_t count=registry?load<std::uint32_t>(registry+weekly.registry_count_offset):0;
    const auto* entries=registry?load<const unsigned char*>(registry+weekly.registry_entries_offset):nullptr;
    for(std::uint32_t i=0;entries && i<count;++i) {
        const auto* object=load<const unsigned char*>(entries+i*weekly.registry_entry_stride+weekly.registry_entry_object_offset);
        if(!object || object==subject) continue;
        // Only an object of the country class has the reviewed size.
        if(load<const unsigned char*>(object)!=image+bound.country_vtable_rva) { ++totals.unwatched_objects; continue; }
        add(reinterpret_cast<std::uintptr_t>(object),bound.country_size,load<std::uint32_t>(object+weekly.country_id_offset),false);
    }
    for(std::size_t i=0;i<bound.global_count;++i) {
        const auto& global=bound.globals[i];
        const auto* at=image+global.rva;
        if(global.pointer) at=load<const unsigned char*>(at);
        if(at) add(reinterpret_cast<std::uintptr_t>(at),global.size,static_cast<std::uint32_t>(i),true);
    }
    std::sort(ranges,ranges+range_count,[](const Range& a,const Range& b) { return a.begin<b.begin; });
}

// Protects the committed, writable part of [begin, end), one call per region of equal protection.
void protect_pages(std::uintptr_t begin,std::uintptr_t end,bool no_access,SpanKind kind=objects_span) noexcept {
    while(begin<end) {
        MEMORY_BASIC_INFORMATION info{};
        if(!VirtualQuery(reinterpret_cast<const void*>(begin),&info,sizeof(info))) { ++totals.protect_failures; return; }
        const std::uintptr_t region_end=reinterpret_cast<std::uintptr_t>(info.BaseAddress)+info.RegionSize;
        const std::uintptr_t part_end=std::min(end,region_end);
        const auto allocation=reinterpret_cast<std::uintptr_t>(info.AllocationBase);
        if(info.State==MEM_COMMIT && writable(info.Protect) && (kind==objects_span || !refused(allocation))) {
            DWORD old=0;
            if(span_count==maximum_spans) ++totals.protect_failures;
            else if(VirtualProtect(reinterpret_cast<void*>(begin),part_end-begin,no_access?PAGE_NOACCESS:PAGE_READONLY,&old))
                spans[span_count++]={begin,part_end,info.Protect,no_access,kind};
            else if(kind!=objects_span && unfenceable_count<maximum_unfenceable) {
                // The heap fence's own region: the system kept its protection, so the fence has a hole there, which
                // the log names. A watched object's page that will not protect stays a protection failure.
                unfenceable[unfenceable_count++]={allocation,reinterpret_cast<std::uintptr_t>(info.BaseAddress),info.RegionSize,
                                                  info.Protect,info.Type,GetLastError(),false};
                ++totals.unfenced_regions;
                totals.unfenced_bytes+=info.RegionSize;
            } else ++totals.protect_failures;
        }
        begin=part_end;
    }
}

// The allocations a heap fence leaves open, found before anything is fenced and outside the lock: listing the threads
// can take the process heap's lock, which a thread stopped on a fenced page may hold.
struct KeptOpen { std::uintptr_t bases[maximum_kept_open]; std::size_t count=0; std::uintptr_t pages[maximum_kept_pages]; std::size_t page_count=0; };
void keep_page(KeptOpen& kept,const void* address) noexcept {
    if(address && kept.page_count<maximum_kept_pages) kept.pages[kept.page_count++]=page_floor(reinterpret_cast<std::uintptr_t>(address));
}
void keep_open(KeptOpen& kept,const void* address) noexcept {
    MEMORY_BASIC_INFORMATION info{};
    if(address && VirtualQuery(address,&info,sizeof(info)) && info.AllocationBase && kept.count<maximum_kept_open)
        kept.bases[kept.count++]=reinterpret_cast<std::uintptr_t>(info.AllocationBase);
}
void collect_kept_open(KeptOpen& kept) noexcept {
    kept.count=0;
    kept.page_count=0;
    // Every vectored handler entry and its reference count, from the watch's own entry round the list.
    const auto* node=static_cast<const std::uintptr_t*>(handler_entry);
    for(std::size_t walked=0;node && walked<maximum_kept_pages/2;++walked) {
        const auto at=reinterpret_cast<std::uintptr_t>(node);
        if(at>=ntdll_begin && at<ntdll_end) {           // the list head: step over it
            node=reinterpret_cast<const std::uintptr_t*>(node[0]);
            if(node==handler_entry) break;
            continue;
        }
        keep_page(kept,node);
        keep_page(kept,node+3);                          // an entry may straddle a page
        keep_page(kept,reinterpret_cast<const void*>(node[2]));
        node=reinterpret_cast<const std::uintptr_t*>(node[0]);
        if(node==handler_entry) break;
    }
    std::sort(kept.pages,kept.pages+kept.page_count);
    const auto* teb=reinterpret_cast<const unsigned char*>(NtCurrentTeb());
    keep_open(kept,static_cast<const unsigned char*>(reinterpret_cast<const NT_TIB*>(teb)->StackBase)-1);  // this thread's stack
    keep_open(kept,teb);
    keep_open(kept,*reinterpret_cast<void* const*>(teb+0x60));  // the PEB
    // Every other thread's environment block and stack.
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    if(snapshot==INVALID_HANDLE_VALUE) return;
    THREADENTRY32 row{};
    row.dwSize=sizeof(row);
    const DWORD process=GetCurrentProcessId();
    for(BOOL more=Thread32First(snapshot,&row);more;more=Thread32Next(snapshot,&row)) {
        if(row.th32OwnerProcessID!=process) continue;
        HANDLE thread=OpenThread(THREAD_QUERY_INFORMATION,FALSE,row.th32ThreadID);
        if(!thread) continue;
        ThreadBasic basic{};
        if(query_thread && query_thread(thread,0,&basic,sizeof(basic),nullptr)>=0 && basic.teb) {
            keep_open(kept,basic.teb);
            const auto* tib=static_cast<const NT_TIB*>(basic.teb);
            keep_open(kept,static_cast<const unsigned char*>(tib->StackBase)-1);
        }
        CloseHandle(thread);
    }
    CloseHandle(snapshot);
}
std::uint64_t microseconds() noexcept {
    LARGE_INTEGER now{},frequency{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return frequency.QuadPart?static_cast<std::uint64_t>(now.QuadPart)*1000000ull/static_cast<std::uint64_t>(frequency.QuadPart):0;
}
// watch_heap: fences every committed private read-write region and the executable's writable image pages, except the
// allocations kept open and the subject's own pages. Pages the object pass protected are read-only by now, so they
// are left to it.
void fence_process(const KeptOpen& kept,std::uintptr_t own_begin,std::uintptr_t own_end,const WatchOwnRange* own,
                   std::size_t own_count) noexcept {
    const auto base=reinterpret_cast<std::uintptr_t>(image),image_end=base+image_bytes;
    // What stays open inside a fenced region: the subject's own pages and the kept pages, sorted by address.
    struct Hole { std::uintptr_t begin,end; };
    Hole holes[maximum_kept_pages+1+maximum_own_ranges];
    std::size_t hole_count=0;
    holes[hole_count++]={own_begin,own_end};
    for(std::size_t i=0;i<own_count;++i) {
        const auto begin=reinterpret_cast<std::uintptr_t>(own[i].begin);
        holes[hole_count++]={page_floor(begin),page_ceil(begin+own[i].size)};
    }
    for(std::size_t i=0;i<kept.page_count;++i) holes[hole_count++]={kept.pages[i],kept.pages[i]+page_size};
    std::sort(holes,holes+hole_count,[](const Hole& a,const Hole& b) { return a.begin<b.begin; });
    std::uintptr_t guarded[64]; std::size_t guarded_count=0;
    const auto open=[&](std::uintptr_t allocation) {
        for(std::size_t i=0;i<kept.count;++i) if(kept.bases[i]==allocation) return true;
        for(std::size_t i=0;i<guarded_count;++i) if(guarded[i]==allocation) return true;
        return false;
    };
    for(std::uintptr_t at=user_lowest;at<user_highest;) {
        MEMORY_BASIC_INFORMATION info{};
        if(!VirtualQuery(reinterpret_cast<const void*>(at),&info,sizeof(info)) || !info.RegionSize) break;
        const auto begin=reinterpret_cast<std::uintptr_t>(info.BaseAddress),end=begin+info.RegionSize;
        at=end;
        if(info.State!=MEM_COMMIT) continue;
        const auto allocation=reinterpret_cast<std::uintptr_t>(info.AllocationBase);
        // A guard page below committed pages is a stack the thread list missed (it comes first in address order).
        if(info.Protect&PAGE_GUARD) { if(guarded_count<64) guarded[guarded_count++]=allocation; continue; }
        // The executable's range holds only its image in the game (the test's model image is private memory).
        const bool in_image=begin>=base && end<=image_end && writable(info.Protect);
        const bool heap=info.Type==MEM_PRIVATE && info.Protect==PAGE_READWRITE;
        if((!in_image && !heap) || open(allocation)) continue;
        const SpanKind kind=in_image?image_span:heap_span;
        // The region less the holes.
        std::uintptr_t from=begin;
        for(std::size_t i=0;i<hole_count && from<end;++i) {
            if(holes[i].end<=from || holes[i].begin>=end) continue;
            if(holes[i].begin>from) protect_pages(from,holes[i].begin,false,kind);
            from=std::max(from,holes[i].end);
        }
        if(from<end) protect_pages(from,end,false,kind);
    }
}

// Opens a window for `subject`: every watched object's pages are protected, except the pages `subject` itself lies on.
// A save window has no subject: what it owns is the `own` ranges, which the heap fence leaves open.
// `own_ranges` names the save section's output; the own-block table (`own_count`) starts empty in every fenced window.
void arm(std::uint8_t candidate,const unsigned char* subject,const KeptOpen* kept,const WatchOwnRange* own=nullptr,
         std::size_t own_ranges=0,const Block* owned=nullptr,std::size_t owned_found=0) noexcept {
    collect_ranges(subject);
    const std::uintptr_t own_begin=subject?page_floor(reinterpret_cast<std::uintptr_t>(subject)):0;
    const std::uintptr_t own_end=subject?page_ceil(reinterpret_cast<std::uintptr_t>(subject)+bound.country_size):0;
    span_count=0;
    // Globals first (always read-only), then countries; within a kind, touching runs are merged.
    for(const bool global:{true,false}) {
        const bool no_access=!global && trap_reads;
        std::uintptr_t run_begin=0,run_end=0;
        const auto flush=[&] {
            if(run_begin==run_end) return;
            // The subject's own pages stay open: what is left of the run is the part before them and the part after.
            if(run_begin<own_begin) protect_pages(run_begin,std::min(run_end,own_begin),no_access);
            if(run_end>own_end) protect_pages(std::max(run_begin,own_end),run_end,no_access);
            run_begin=run_end=0;
        };
        for(std::size_t i=0;i<range_count;++i) {
            if(ranges[i].global!=global) continue;
            const std::uintptr_t begin=page_floor(ranges[i].begin),end=page_ceil(ranges[i].end);
            if(run_begin!=run_end && begin<=run_end) { run_end=std::max(run_end,end); continue; }
            flush();
            run_begin=begin; run_end=end;
        }
        flush();
    }
    if(kept) {
        const std::uint64_t started=microseconds();
        const std::size_t before=span_count;
        fence_process(*kept,own_begin,own_end,own,own_ranges);
        totals.fenced_regions+=span_count-before;
        totals.fence_microseconds+=microseconds()-started;
        own_count=0;
        for(std::size_t i=0;i<owned_found;++i) own_blocks[own_count++]=owned[i];
        totals.owned_objects+=owned_found;
        fenced_thread=GetCurrentThreadId();
    }
    std::sort(spans,spans+span_count,[](const Span& a,const Span& b) { return a.begin<b.begin; });
    subject_thread=GetCurrentThreadId();
    subject_country=subject?load<std::uint32_t>(subject+weekly.country_id_offset):0;
    subject_candidate=candidate;
    ++generation;
    armed=true;
    ++totals.windows;
    if(candidate<watch_candidate_capacity) ++totals.candidate_windows[candidate];
}

void disarm() noexcept {
    const std::uint64_t started=fenced_thread?microseconds():0;
    fenced_thread=0;
    for(std::size_t i=0;i<span_count;++i) {
        DWORD old=0;
        if(!VirtualProtect(reinterpret_cast<void*>(spans[i].begin),spans[i].end-spans[i].begin,spans[i].original,&old))
            ++totals.protect_failures;
    }
    if(started) totals.fence_microseconds+=microseconds()-started;
    std::memcpy(previous_spans,spans,span_count*sizeof(Span));
    previous_count=span_count;
    span_count=0;
    armed=false;
    ++generation;
}

std::size_t capture_stack(const CONTEXT& fault,std::uintptr_t* out) noexcept {
    CONTEXT context=fault;
    std::size_t depth=0;
    while(depth<stack_depth) {
        DWORD64 module_base=0;
        if(auto* function=RtlLookupFunctionEntry(context.Rip,&module_base,nullptr)) {
            void* handler_data=nullptr;
            DWORD64 frame=0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER,module_base,context.Rip,function,&context,&handler_data,&frame,nullptr);
        } else {
            // A leaf routine: the return address is at the stack pointer.
            if(!accessible_now(context.Rsp,false)) break;
            context.Rip=*reinterpret_cast<const DWORD64*>(context.Rsp);
            context.Rsp+=8;
        }
        if(!context.Rip) break;
        out[depth++]=context.Rip;
    }
    return depth;
}

Trip* trip_for(const Trip& key) noexcept {
    std::uint64_t hash=key.code*0x9e3779b97f4a7c15ull;
    hash^=(static_cast<std::uint64_t>(key.offset)<<20)^(static_cast<std::uint64_t>(key.global_index)<<8)^
          (static_cast<std::uint64_t>(key.candidate)<<4)^(key.write?1u:0u)^(key.global?2u:0u)^(key.bystander?4u:0u)^
          (static_cast<std::uint64_t>(key.target)<<12)^(static_cast<std::uint64_t>(key.section)<<40);
    hash*=0xff51afd7ed558ccdull;
    for(std::size_t probe=0;probe<maximum_keys;++probe) {
        Trip& slot=trips[(hash+probe)%maximum_keys];
        if(!slot.used) {
            // A quarter of the table stays free, so a lookup of a known key stays short.
            if(totals.distinct>=maximum_keys*3/4) return nullptr;
            slot=key;
            slot.used=true;
            ++totals.distinct;
            ++unreported;
            return &slot;
        }
        if(slot.candidate==key.candidate && slot.write==key.write && slot.global==key.global && slot.bystander==key.bystander &&
           slot.target==key.target && slot.section==key.section &&
           slot.global_index==key.global_index && slot.offset==key.offset && slot.code==key.code) return &slot;
    }
    return nullptr;
}

Step* step_of(DWORD thread,bool create) noexcept {
    Step* free_slot=nullptr;
    for(auto& step:steps) {
        if(step.thread==thread) return &step;
        if(!step.thread && !free_slot) free_slot=&step;
    }
    if(create && free_slot) { *free_slot=Step{}; free_slot->thread=thread; free_slot->generation=generation; }
    return create?free_slot:nullptr;
}

LONG CALLBACK on_exception(EXCEPTION_POINTERS* info) noexcept {
    const auto* record=info->ExceptionRecord;
    const DWORD thread=GetCurrentThreadId();
    if(record->ExceptionCode==static_cast<DWORD>(EXCEPTION_SINGLE_STEP)) {
        Guard guard;
        Step* step=step_of(thread,false);
        if(!step) return EXCEPTION_CONTINUE_SEARCH;
        // Still on the instruction that tripped: a repeating string instruction between two elements. Step again.
        if(info->ContextRecord->Rip==step->code) {
            info->ContextRecord->EFlags|=trap_flag;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        // The instruction is done: its pages are protected again, when the window they belong to is still open.
        for(std::size_t i=0;i<step->count;++i) {
            const Span* span=armed && step->generation==generation?span_of(spans,span_count,step->pages[i]):nullptr;
            DWORD old=0;
            if(span && !VirtualProtect(reinterpret_cast<void*>(step->pages[i]),page_size,span->no_access?PAGE_NOACCESS:PAGE_READONLY,&old))
                ++totals.protect_failures;
        }
        *step=Step{};
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if(record->ExceptionCode!=static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION) || record->NumberParameters<2 ||
       record->ExceptionInformation[0]>1) return EXCEPTION_CONTINUE_SEARCH;
    const bool write=record->ExceptionInformation[0]==1;
    const std::uintptr_t address=record->ExceptionInformation[1];
    std::uint64_t seen_generation=0;
    bool walk_stack=true;
    {
        Guard guard;
        const Span* seen=armed?span_of(spans,span_count,address):nullptr;
        if(!seen) {
            // Not a page of the open window. A page of the window just closed, or one another thread is stepping
            // over, is open again by now: the access is simply made again. Anything else is the game's own fault.
            const bool ours=span_of(previous_spans,previous_count,address)!=nullptr;
            return ours && accessible_now(address,write)?EXCEPTION_CONTINUE_EXECUTION:EXCEPTION_CONTINUE_SEARCH;
        }
        seen_generation=generation;
        // Other threads write the heap all the time; their trips there are counted, not traced.
        walk_stack=seen->kind==objects_span || thread==subject_thread;
    }
    // The call chain is read outside the lock: it walks the stack, and a fault there must not find the lock held.
    Trip sighting{};
    if(walk_stack) sighting.depth=capture_stack(*info->ContextRecord,sighting.stack);
    Guard guard;
    const Span* span=armed && generation==seen_generation?span_of(spans,span_count,address):nullptr;
    if(!span) return accessible_now(address,write)?EXCEPTION_CONTINUE_EXECUTION:EXCEPTION_CONTINUE_SEARCH;
    const Range* range=span->kind==objects_span?range_of(address):nullptr;
    if(span->kind!=objects_span) {
        // The heap fence: the executable's data is keyed by its RVA, the heap by the storing instruction.
        const bool in_image=span->kind==image_span;
        const Block* block=!in_image && thread==subject_thread?own_block(address):nullptr;
        const bool own=block && !block->owned,owned=block && block->owned;
        sighting.candidate=subject_candidate;
        sighting.section=subject_section;
        sighting.write=write;
        sighting.bystander=thread!=subject_thread;
        sighting.target=in_image?image_target:own?own_target:owned?owned_target:heap_target;
        sighting.offset=in_image?static_cast<std::uint32_t>(address-reinterpret_cast<std::uintptr_t>(image)):0;
        sighting.code=reinterpret_cast<std::uintptr_t>(record->ExceptionAddress);
        sighting.subject_country=subject_country;
        sighting.address=address;
        if(sighting.bystander) ++totals.bystander_trips;
        else ++(in_image?totals.image_trips:own?totals.own_trips:owned?totals.owned_trips:totals.heap_trips);
        if(Trip* trip=trip_for(sighting)) ++trip->count;
        else ++totals.dropped;
    } else if(range) {
        sighting.candidate=subject_candidate;
        sighting.section=subject_section;
        sighting.write=write;
        sighting.global=range->global;
        sighting.target=range->global?global_target:country_target;
        sighting.bystander=thread!=subject_thread;
        sighting.global_index=range->global?range->tag:0;
        sighting.offset=static_cast<std::uint32_t>(address-range->begin);
        sighting.code=reinterpret_cast<std::uintptr_t>(record->ExceptionAddress);
        sighting.subject_country=subject_country;
        sighting.target_country=range->global?0:range->tag;
        sighting.address=address;
        ++(sighting.bystander?totals.bystander_trips:totals.trips);
        if(Trip* trip=trip_for(sighting)) ++trip->count;
        else ++totals.dropped;
    } else ++totals.neighbour_trips;
    // Open the page for this one instruction. Without a free step slot it stays open until the window closes.
    const std::uintptr_t page=page_floor(address);
    DWORD old=0;
    if(!VirtualProtect(reinterpret_cast<void*>(page),page_size,span->original,&old)) {
        ++totals.protect_failures;
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if(Step* step=step_of(thread,true); step && step->count<step_pages) {
        step->generation=generation;
        step->code=reinterpret_cast<std::uintptr_t>(record->ExceptionAddress);
        step->pages[step->count++]=page;
        info->ContextRecord->EFlags|=trap_flag;
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

void write_line(const char* text,int length) noexcept {
    DWORD written=0;
    if(length>0 && log_file!=INVALID_HANDLE_VALUE) WriteFile(log_file,text,static_cast<DWORD>(length),&written,nullptr);
}
// A code address as the log spells it: an RVA of the game executable, or module+offset outside it.
void spell_address(std::uintptr_t address,char* out,std::size_t size) noexcept {
    const auto base=reinterpret_cast<std::uintptr_t>(image);
    if(address>=base && address<base+image_bytes) { std::snprintf(out,size,"0x%llx",static_cast<unsigned long long>(address-base)); return; }
    HMODULE module=nullptr;
    wchar_t path[MAX_PATH];
    if(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(address),&module) && module) {
        const DWORD n=GetModuleFileNameW(module,path,MAX_PATH);
        const wchar_t* name=path;
        for(DWORD i=0;i<n && i<MAX_PATH;++i) if(path[i]==L'\\' || path[i]==L'/') name=path+i+1;
        char narrow[64]; std::size_t k=0;
        for(;name<path+n && k+1<sizeof(narrow);++name) {
            const wchar_t c=*name;
            // Plain letters, digits, dot, dash and underscore only: the name goes into a JSON string.
            narrow[k++]=(c<128 && ((c>=L'0' && c<=L'9') || (c>=L'A' && c<=L'Z') || (c>=L'a' && c<=L'z') || c==L'.' || c==L'-' || c==L'_'))
                        ?static_cast<char>(c):'_';
        }
        narrow[k]=0;
        std::snprintf(out,size,"%s+0x%llx",narrow,static_cast<unsigned long long>(address-reinterpret_cast<std::uintptr_t>(module)));
        return;
    }
    std::snprintf(out,size,"unmapped+0x%llx",static_cast<unsigned long long>(address));
}

// Writes the trip lines not written yet and, with `with_counts`, a count line for every key that grew and a totals line.
// The lock is held only to copy; the file is written outside it.
void write_log(bool with_counts) noexcept {
    for(std::size_t i=0;i<maximum_keys;++i) {
        Trip trip;
        bool first=false,grew=false;
        {
            Guard guard;
            if(!trips[i].used) continue;
            first=!trips[i].reported;
            grew=with_counts && trips[i].count!=trips[i].written_count;
            if(!first && !grew) continue;
            trip=trips[i];
            trips[i].reported=true;
            if(first) --unreported;
            if(grew) trips[i].written_count=trip.count;
        }
        // Room for the fixed fields and for stack_depth spelled addresses of at most sizeof(code) bytes each.
        char line[2048],code[96];
        if(first) {
            spell_address(trip.code,code,sizeof(code));
            static constexpr const char* target_names[]={"country","global","image","heap","own","owned"};
            const bool saving=trip.candidate==save_candidate;
            int n=std::snprintf(line,sizeof(line),"{\"type\":\"trip\",\"key\":%zu,\"candidate\":\"%s\",\"access\":\"%s\",\"target\":\"%s\"",
                                i,saving?"save":bound.candidates[trip.candidate].name,trip.write?"write":"read",target_names[trip.target]);
            if(saving && trip.section<save_section_count)
                n+=std::snprintf(line+n,sizeof(line)-n,",\"section\":\"%s\",\"site\":\"0x%llx\"",save_sections[trip.section].key,
                                 static_cast<unsigned long long>(save_sections[trip.section].site));
            if(trip.target==global_target) n+=std::snprintf(line+n,sizeof(line)-n,",\"global\":\"%s\"",bound.globals[trip.global_index].name);
            else if(trip.target==country_target) n+=std::snprintf(line+n,sizeof(line)-n,",\"target_country\":%u",trip.target_country);
            n+=std::snprintf(line+n,sizeof(line)-n,",\"offset\":\"0x%x\",\"code\":\"%s\",\"thread\":\"%s\",\"subject_country\":%u,\"address\":\"0x%llx\",\"stack\":[",
                             trip.offset,code,trip.bystander?"other":"watched",trip.subject_country,static_cast<unsigned long long>(trip.address));
            for(std::size_t k=0;k<trip.depth;++k) {
                spell_address(trip.stack[k],code,sizeof(code));
                n+=std::snprintf(line+n,sizeof(line)-n,"%s\"%s\"",k?",":"",code);
            }
            n+=std::snprintf(line+n,sizeof(line)-n,"]}\n");
            write_line(line,n);
        }
        if(grew) write_line(line,std::snprintf(line,sizeof(line),"{\"type\":\"count\",\"key\":%zu,\"count\":%llu}\n",i,
                                               static_cast<unsigned long long>(trip.count)));
    }
    // Each refused allocation once, the first log write after the window that met it.
    for(std::size_t i=0;i<maximum_unfenceable;++i) {
        Unfenceable region{};
        {
            Guard guard;
            if(i>=unfenceable_count) break;
            if(unfenceable[i].reported) continue;
            unfenceable[i].reported=true;
            region=unfenceable[i];
        }
        char line[320];
        write_line(line,std::snprintf(line,sizeof(line),
            "{\"type\":\"unfenced\",\"allocation\":\"0x%llx\",\"address\":\"0x%llx\",\"size\":%llu,\"protect\":\"0x%lx\","
            "\"memory_type\":\"0x%lx\",\"error\":%lu}\n",static_cast<unsigned long long>(region.allocation),
            static_cast<unsigned long long>(region.begin),static_cast<unsigned long long>(region.size),
            static_cast<unsigned long>(region.protect),static_cast<unsigned long>(region.type),static_cast<unsigned long>(region.error)));
    }
    if(!with_counts) return;
    WatchTotals now;
    { Guard guard; now=totals; }
    char line[2048];
    const auto u=[](std::uint64_t value) { return static_cast<unsigned long long>(value); };
    int n=std::snprintf(line,sizeof(line),
        "{\"type\":\"totals\",\"calls\":%llu,\"windows\":%llu,\"unknown_callers\":%llu,\"nested\":%llu,\"trips\":%llu,"
        "\"bystander_trips\":%llu,\"neighbour_trips\":%llu,\"distinct\":%llu,\"dropped\":%llu,\"protect_failures\":%llu,"
        "\"unwatched_objects\":%llu,\"image_trips\":%llu,\"heap_trips\":%llu,\"own_trips\":%llu,\"own_overflow\":%llu,"
        "\"fenced_regions\":%llu,\"fence_microseconds\":%llu,\"owned_trips\":%llu,\"owned_objects\":%llu,\"owned_contested\":%llu,"
        "\"owned_unresolved\":%llu,\"unfenced_regions\":%llu,\"unfenced_bytes\":%llu,\"candidate_windows\":{",u(now.calls),u(now.windows),u(now.unknown_callers),u(now.nested),u(now.trips),
        u(now.bystander_trips),u(now.neighbour_trips),u(now.distinct),u(now.dropped),u(now.protect_failures),u(now.unwatched_objects),
        u(now.image_trips),u(now.heap_trips),u(now.own_trips),u(now.own_overflow),u(now.fenced_regions),u(now.fence_microseconds),
        u(now.owned_trips),u(now.owned_objects),u(now.owned_contested),u(now.owned_unresolved),u(now.unfenced_regions),u(now.unfenced_bytes));
    // Each name is printed to at most 40 characters (the manifest's are a word), so eight of them always fit.
    for(std::size_t i=0;i<bound.candidate_count && i<watch_candidate_capacity;++i)
        n+=std::snprintf(line+n,sizeof(line)-n,"%s\"%.40s\":%llu",i?",":"",bound.candidates[i].name,u(now.candidate_windows[i]));
    n+=std::snprintf(line+n,sizeof(line)-n,"}}\n");
    write_line(line,n);
}

// The memory a window finds owned before its run starts (C-104), read before anything is fenced: the watching thread's
// scratch pool (WatchThreadScratch) and the objects the subject's lists name (country_owned.hpp), less any object a list
// of another country names too, which stays heap and is counted in `owned_contested`.
struct OwnedFound { Block blocks[maximum_owned]; std::size_t count=0; std::uint64_t contested=0,overflow=0,unresolved=0; };
const unsigned char* engine_tls_block() noexcept {
    // The executable's implicit TLS block is slot 0 of the thread's TLS array (TEB+0x58), as the engine reads it.
    const auto* teb=reinterpret_cast<const unsigned char*>(NtCurrentTeb());
    const auto* array=load<const unsigned char* const*>(teb+0x58);
    return array?array[0]:nullptr;
}
void collect_owned(std::uint8_t candidate,const unsigned char* subject,OwnedFound& found) noexcept {
    const auto add=[&found](const void* begin,std::size_t size) {
        if(!begin || !size) return;
        if(found.count==maximum_owned) { ++found.overflow; return; }
        const auto at=reinterpret_cast<std::uintptr_t>(begin);
        found.blocks[found.count++]={at,at+size,true};
    };
    const WatchThreadScratch& scratch=bound.thread_scratch;
    const auto* tls=scratch.initializer.size?engine_tls_block():nullptr;
    const auto* pool=tls && load<std::uint8_t>(tls+scratch.tls_guard_offset)?load<const unsigned char*>(tls+scratch.tls_slot_offset):nullptr;
    if(pool) {
        add(pool,scratch.pool_size);
        for(std::size_t vector=0;vector+pointer_vector_size<=scratch.pool_size;vector+=pointer_vector_size) {
            const auto* data=load<const unsigned char*>(pool+vector+8);
            const std::uint32_t capacity=load<std::uint32_t>(pool+vector+0x10),count=load<std::uint32_t>(pool+vector+0x14);
            if(!data || capacity>owned_list_limit || count>capacity) continue;
            add(data,capacity*sizeof(void*));
            if(vector) continue;   // only the first vector's entries are buffers of the reviewed class
            for(std::uint32_t i=0;i<count;++i) {
                const auto* buffer=load<const unsigned char*>(data+i*sizeof(void*));
                if(!buffer || load<const unsigned char*>(buffer)!=image+scratch.buffer_vtable_rva) continue;
                add(buffer,scratch.buffer_size);
                const auto* elements=load<const unsigned char*>(buffer+8);
                const std::uint32_t room=load<std::uint32_t>(buffer+0x10);
                if(elements && room<=scratch_element_limit) add(elements,room*scratch.element_size);
            }
        }
    }
    if(!candidate_owns_lists(bound,candidate)) return;
    const std::size_t offset=bound.candidates[candidate].country_offset;
    const unsigned char* others[maximum_contested];
    std::size_t other_count=0;
    bool all_contested=false;   // more names than the table holds: no object can be shown to be the subject's alone
    const auto* registry=load<const unsigned char*>(image+weekly.country_registry_global_rva);
    const std::uint32_t countries=registry?load<std::uint32_t>(registry+weekly.registry_count_offset):0;
    const auto* entries=registry?load<const unsigned char*>(registry+weekly.registry_entries_offset):nullptr;
    for(std::uint32_t i=0;entries && i<countries;++i) {
        const auto* object=load<const unsigned char*>(entries+i*weekly.registry_entry_stride+weekly.registry_entry_object_offset);
        if(!object || object==subject || load<const unsigned char*>(object)!=image+bound.country_vtable_rva) continue;
        for_each_owned_object(image,bound,candidate,object+offset,[&](const unsigned char* named,std::size_t) {
            if(other_count<maximum_contested) others[other_count++]=named; else all_contested=true;
        });
    }
    found.unresolved=for_each_owned_object(image,bound,candidate,subject+offset,[&](const unsigned char* named,std::size_t size) {
        bool contested=all_contested;
        for(std::size_t k=0;k<other_count && !contested;++k) contested=others[k]==named;
        if(contested) ++found.contested; else add(named,size);
    }).unresolved;
}

// One watched call: the window opens when it is made and closes when it returns or unwinds.
struct Window {
    bool open=false;
    Window(std::uint8_t candidate,void* argument) noexcept {
        // Inside an open window nothing is read: the argument may be another country, which is protected right now.
        {
            Guard guard;
            if(armed) { ++totals.calls; ++totals.nested; return; }
        }
        const auto* subject=static_cast<const unsigned char*>(argument);
        if(subject) subject-=bound.candidates[candidate].country_offset;
        // Only a country the registry knows under its own id is watched: any other caller runs unwatched.
        const bool known=subject && country_by_id(image,weekly,load<std::uint32_t>(subject+weekly.country_id_offset))==subject &&
                         load<const unsigned char*>(subject)==image+bound.country_vtable_rva;
        // A local: two threads may open windows one after the other, and this list is only this window's.
        KeptOpen kept;
        OwnedFound owned;
        if(known && fence_heap) { collect_kept_open(kept); collect_owned(candidate,subject,owned); }
        Guard guard;
        ++totals.calls;
        if(!known) { ++totals.unknown_callers; return; }
        if(armed) { ++totals.nested; return; }
        arm(candidate,subject,fence_heap?&kept:nullptr,nullptr,0,owned.blocks,owned.count);
        totals.owned_contested+=owned.contested;
        totals.owned_unresolved+=owned.unresolved;
        totals.own_overflow+=owned.overflow;
        open=true;
    }
    ~Window() {
        if(!open) return;
        bool new_trips=false,due=false;
        {
            Guard guard;
            disarm();
            new_trips=unreported!=0;
            due=totals.windows-windows_at_totals>=totals_every;
            if(due) windows_at_totals=totals.windows;
        }
        if(new_trips || due) write_log(due);
    }
};

template<std::size_t Index> std::uintptr_t watched_entry(void* a,void* b,void* c,void* d) {
    Window window(static_cast<std::uint8_t>(Index),a);
    return original_watch_candidates[Index](a,b,c,d);
}
}

const WatchedRoutine watch_candidate_entries[watch_candidate_capacity]={
    &watched_entry<0>,&watched_entry<1>,&watched_entry<2>,&watched_entry<3>,
    &watched_entry<4>,&watched_entry<5>,&watched_entry<6>,&watched_entry<7>};

namespace {
// A block the watched thread allocated in its window is its own. Other threads, and calls outside a window, only pass
// through: they read `fenced_thread` and take no lock.
void remember(void* block,std::size_t size) noexcept {
    if(!block || fenced_thread!=GetCurrentThreadId()) return;
    Guard guard;
    if(!armed || subject_thread!=GetCurrentThreadId()) return;
    if(own_count==maximum_own) { ++totals.own_overflow; return; }
    const auto begin=reinterpret_cast<std::uintptr_t>(block);
    own_blocks[own_count++]={begin,begin+(size?size:1)};
}
void forget(void* block) noexcept {
    if(!block || fenced_thread!=GetCurrentThreadId()) return;
    Guard guard;
    const auto begin=reinterpret_cast<std::uintptr_t>(block);
    for(std::size_t i=own_count;i-->0;)
        if(own_blocks[i].begin==begin) { own_blocks[i]=own_blocks[--own_count]; return; }
}
}
void* watch_malloc_entry(std::size_t size) {
    void* block=original_watch_malloc(size);
    remember(block,size);
    return block;
}
void* watch_calloc_entry(std::size_t count,std::size_t size) {
    void* block=original_watch_calloc(count,size);
    if(block && (!count || size<=SIZE_MAX/count)) remember(block,count*size);
    return block;
}
void* watch_realloc_entry(void* block,std::size_t size) {
    void* moved=original_watch_realloc(block,size);
    // A block freed (size 0) or moved is forgotten; the block it became is the run's when the run made it.
    if(!size || moved) forget(block);
    if(moved) remember(moved,size);
    return moved;
}
void watch_free_entry(void* block) {
    forget(block);
    original_watch_free(block);
}

bool country_write_watch_routines_match(const unsigned char* base,const CountryWriteWatchLayout& layout) noexcept {
    const auto holds=[base](const Routine& routine) { return routine.size && expected_code(base+routine.rva,routine.size,routine.sha256); };
    if(!holds(layout.daily_update) || !holds(layout.deleting_destructor) || !layout.candidate_count) return false;
    for(std::size_t i=0;i<layout.candidate_count;++i) if(!holds(layout.candidates[i].routine)) return false;
    // What the owned memory was read from (C-104): each list's object size, and the scratch pool's slot and size.
    for(std::size_t i=0;i<layout.owned_count;++i) if(!holds(layout.owned[i].deleting_destructor)) return false;
    if(layout.thread_scratch.initializer.size && !holds(layout.thread_scratch.initializer)) return false;
    return true;
}

bool configure_country_write_watch(const unsigned char* base,std::uint32_t image_size,const WeeklyAiLayout& weekly_layout,
                                   const CountryWriteWatchLayout& layout,std::uint32_t choice,const wchar_t* log_path) noexcept {
    const std::uint32_t chosen=choice&watch_candidate_bits;
    if(!base || !(chosen || (choice&watch_save)) || (choice&~watch_choice_bits) || layout.candidate_count>watch_candidate_capacity ||
       (chosen>>layout.candidate_count) || !layout.country_size || !log_path) return false;
    image=base;
    image_bytes=image_size;
    weekly=weekly_layout;
    bound=layout;
    trap_reads=(choice&watch_reads)!=0;
    fence_heap=(choice&watch_heap)!=0;
    if(fence_heap) {
        SYSTEM_INFO system{};
        GetSystemInfo(&system);
        user_lowest=reinterpret_cast<std::uintptr_t>(system.lpMinimumApplicationAddress);
        user_highest=reinterpret_cast<std::uintptr_t>(system.lpMaximumApplicationAddress);
        query_thread=reinterpret_cast<QueryThread>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"NtQueryInformationThread")));
        if(!query_thread) return false;
    }
    log_file=CreateFileW(log_path,FILE_APPEND_DATA,FILE_SHARE_READ,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(log_file==INVALID_HANDLE_VALUE) return false;
    handler_entry=AddVectoredExceptionHandler(1,&on_exception);
    if(!handler_entry) { CloseHandle(log_file); log_file=INVALID_HANDLE_VALUE; return false; }
    if(const auto* ntdll=reinterpret_cast<const unsigned char*>(GetModuleHandleW(L"ntdll.dll"))) {
        const auto* nt=ntdll+*reinterpret_cast<const LONG*>(ntdll+0x3c);
        ntdll_begin=reinterpret_cast<std::uintptr_t>(ntdll);
        ntdll_end=ntdll_begin+reinterpret_cast<const IMAGE_NT_HEADERS64*>(nt)->OptionalHeader.SizeOfImage;
    }
    char line[1024];
    int n=std::snprintf(line,sizeof(line),"{\"type\":\"start\",\"reads\":%s,\"heap\":%s,\"save\":%s,\"country_size\":%zu,\"candidates\":[",
                        trap_reads?"true":"false",fence_heap?"true":"false",(choice&watch_save)?"true":"false",layout.country_size);
    bool first=true;
    for(std::size_t i=0;i<layout.candidate_count;++i) {
        if(!(chosen&(1u<<i))) continue;
        n+=std::snprintf(line+n,sizeof(line)-n,"%s\"%s\"",first?"":",",layout.candidates[i].name);
        first=false;
    }
    n+=std::snprintf(line+n,sizeof(line)-n,"],\"globals\":[");
    for(std::size_t i=0;i<layout.global_count;++i) n+=std::snprintf(line+n,sizeof(line)-n,"%s\"%s\"",i?",":"",layout.globals[i].name);
    n+=std::snprintf(line+n,sizeof(line)-n,"]}\n");
    write_line(line,n);
    return true;
}

void configure_save_watch(const SaveSection* sections,std::size_t count) noexcept {
    save_sections=sections;
    save_section_count=count;
}

namespace {
bool section_open=false;   // guarded by `lock`
KeptOpen section_kept;     // the saving thread's own: one save window at a time
}
bool open_section_window(std::size_t section,const WatchOwnRange* own,std::size_t own_count) noexcept {
    if(!save_sections || section>=save_section_count || own_count>maximum_own_ranges || log_file==INVALID_HANDLE_VALUE) return false;
    {
        Guard guard;
        if(armed) { ++totals.calls; ++totals.nested; return false; }
    }
    // Outside the lock, as in a country window: listing the threads can take the process heap's lock.
    if(fence_heap) collect_kept_open(section_kept);
    Guard guard;
    ++totals.calls;
    if(armed) { ++totals.nested; return false; }
    subject_section=static_cast<std::uint16_t>(section);
    arm(save_candidate,nullptr,fence_heap?&section_kept:nullptr,own,own_count);
    section_open=true;
    return true;
}
void close_section_window() noexcept {
    std::uint16_t section=0;
    {
        Guard guard;
        if(!section_open) return;
        section_open=false;
        disarm();
        section=subject_section;
        subject_section=0;
        windows_at_totals=totals.windows;
    }
    // A save opens only a few dozen windows, so each writes its trips, counts and totals, then a `save_section` line that
    // says the section was watched (a section with no trip is clean only on that evidence): the log is whole when the
    // save returns, whenever the game is closed afterwards.
    write_log(true);
    char line[256];
    write_line(line,std::snprintf(line,sizeof(line),"{\"type\":\"save_section\",\"section\":\"%s\",\"site\":\"0x%llx\"}\n",
                                  save_sections[section].key,static_cast<unsigned long long>(save_sections[section].site)));
}

WatchTotals country_write_watch_totals() noexcept {
    Guard guard;
    return totals;
}
void flush_country_write_watch() noexcept { write_log(true); }
}
