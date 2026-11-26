#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "country_write_watch.hpp"
#include "build_guard.hpp"
#include "weekly_ai.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace smt {
WatchedRoutine original_watch_candidates[watch_candidate_capacity]{};
namespace {
constexpr std::uintptr_t page_size=0x1000;
constexpr std::size_t maximum_ranges=4096;    // watched objects in one window
constexpr std::size_t maximum_spans=1024;     // protected page runs in one window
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
// A run of whole pages this window protected, with the protection it had.
struct Span { std::uintptr_t begin,end; DWORD original; bool no_access; };
// A thread that was let through a protected page for one instruction.
// `code` is the instruction that tripped: a repeating string instruction traps after every element, and its pages stay
// open until it is done, so a block copy trips once per page and not once per byte.
struct Step { DWORD thread=0; std::uint64_t generation=0; std::uintptr_t code=0; std::uintptr_t pages[step_pages]{}; std::size_t count=0; };
struct Trip {
    bool used=false,reported=false;
    // The key.
    std::uint8_t candidate=0; bool write=false,global=false,bystander=false;
    std::uint32_t global_index=0,offset=0; std::uintptr_t code=0;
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
HANDLE log_file=INVALID_HANDLE_VALUE;

// Everything below is guarded by `lock`: the open window, the stepping threads, the trips and the totals.
SRWLOCK lock=SRWLOCK_INIT;
bool armed=false;
std::uint64_t generation=0;
DWORD subject_thread=0;
std::uint32_t subject_country=0;
std::uint8_t subject_candidate=0;
Range ranges[maximum_ranges];
std::size_t range_count=0;
Span spans[maximum_spans];
std::size_t span_count=0;
// The window before this one: a thread that tripped just before it closed finds its page here and simply retries.
Span previous_spans[maximum_spans];
std::size_t previous_count=0;
Step steps[maximum_steps];
Trip trips[maximum_keys];
WatchTotals totals{};
std::uint64_t unreported=0,windows_at_totals=0;

struct Guard {
    Guard() noexcept { AcquireSRWLockExclusive(&lock); }
    ~Guard() { ReleaseSRWLockExclusive(&lock); }
};

const Span* span_of(const Span* list,std::size_t count,std::uintptr_t address) noexcept {
    for(std::size_t i=0;i<count;++i) if(address>=list[i].begin && address<list[i].end) return &list[i];
    return nullptr;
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
void protect_pages(std::uintptr_t begin,std::uintptr_t end,bool no_access) noexcept {
    while(begin<end) {
        MEMORY_BASIC_INFORMATION info{};
        if(!VirtualQuery(reinterpret_cast<const void*>(begin),&info,sizeof(info))) { ++totals.protect_failures; return; }
        const std::uintptr_t region_end=reinterpret_cast<std::uintptr_t>(info.BaseAddress)+info.RegionSize;
        const std::uintptr_t part_end=std::min(end,region_end);
        if(info.State==MEM_COMMIT && writable(info.Protect)) {
            DWORD old=0;
            if(span_count==maximum_spans ||
               !VirtualProtect(reinterpret_cast<void*>(begin),part_end-begin,no_access?PAGE_NOACCESS:PAGE_READONLY,&old))
                ++totals.protect_failures;
            else spans[span_count++]={begin,part_end,info.Protect,no_access};
        }
        begin=part_end;
    }
}

// Opens a window for `subject`: every watched object's pages are protected, except the pages `subject` itself lies on.
void arm(std::uint8_t candidate,const unsigned char* subject) noexcept {
    collect_ranges(subject);
    const std::uintptr_t own_begin=page_floor(reinterpret_cast<std::uintptr_t>(subject));
    const std::uintptr_t own_end=page_ceil(reinterpret_cast<std::uintptr_t>(subject)+bound.country_size);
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
    subject_thread=GetCurrentThreadId();
    subject_country=load<std::uint32_t>(subject+weekly.country_id_offset);
    subject_candidate=candidate;
    ++generation;
    armed=true;
    ++totals.windows;
}

void disarm() noexcept {
    for(std::size_t i=0;i<span_count;++i) {
        DWORD old=0;
        if(!VirtualProtect(reinterpret_cast<void*>(spans[i].begin),spans[i].end-spans[i].begin,spans[i].original,&old))
            ++totals.protect_failures;
    }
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
          (static_cast<std::uint64_t>(key.candidate)<<4)^(key.write?1u:0u)^(key.global?2u:0u)^(key.bystander?4u:0u);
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
    {
        Guard guard;
        if(!armed || !span_of(spans,span_count,address)) {
            // Not a page of the open window. A page of the window just closed, or one another thread is stepping
            // over, is open again by now: the access is simply made again. Anything else is the game's own fault.
            const bool ours=span_of(previous_spans,previous_count,address)!=nullptr;
            return ours && accessible_now(address,write)?EXCEPTION_CONTINUE_EXECUTION:EXCEPTION_CONTINUE_SEARCH;
        }
        seen_generation=generation;
    }
    // The call chain is read outside the lock: it walks the stack, and a fault there must not find the lock held.
    Trip sighting{};
    sighting.depth=capture_stack(*info->ContextRecord,sighting.stack);
    Guard guard;
    const Span* span=armed && generation==seen_generation?span_of(spans,span_count,address):nullptr;
    if(!span) return accessible_now(address,write)?EXCEPTION_CONTINUE_EXECUTION:EXCEPTION_CONTINUE_SEARCH;
    if(const Range* range=range_of(address)) {
        sighting.candidate=subject_candidate;
        sighting.write=write;
        sighting.global=range->global;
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
            int n=std::snprintf(line,sizeof(line),"{\"type\":\"trip\",\"key\":%zu,\"candidate\":\"%s\",\"access\":\"%s\",\"target\":\"%s\"",
                                i,bound.candidates[trip.candidate].name,trip.write?"write":"read",trip.global?"global":"country");
            if(trip.global) n+=std::snprintf(line+n,sizeof(line)-n,",\"global\":\"%s\"",bound.globals[trip.global_index].name);
            else n+=std::snprintf(line+n,sizeof(line)-n,",\"target_country\":%u",trip.target_country);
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
    if(!with_counts) return;
    WatchTotals now;
    { Guard guard; now=totals; }
    char line[640];
    const auto u=[](std::uint64_t value) { return static_cast<unsigned long long>(value); };
    write_line(line,std::snprintf(line,sizeof(line),
        "{\"type\":\"totals\",\"calls\":%llu,\"windows\":%llu,\"unknown_callers\":%llu,\"nested\":%llu,\"trips\":%llu,"
        "\"bystander_trips\":%llu,\"neighbour_trips\":%llu,\"distinct\":%llu,\"dropped\":%llu,\"protect_failures\":%llu,"
        "\"unwatched_objects\":%llu}\n",u(now.calls),u(now.windows),u(now.unknown_callers),u(now.nested),u(now.trips),
        u(now.bystander_trips),u(now.neighbour_trips),u(now.distinct),u(now.dropped),u(now.protect_failures),u(now.unwatched_objects)));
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
        Guard guard;
        ++totals.calls;
        if(!known) { ++totals.unknown_callers; return; }
        if(armed) { ++totals.nested; return; }
        arm(candidate,subject);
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

bool country_write_watch_routines_match(const unsigned char* base,const CountryWriteWatchLayout& layout) noexcept {
    const auto holds=[base](const Routine& routine) { return routine.size && expected_code(base+routine.rva,routine.size,routine.sha256); };
    if(!holds(layout.daily_update) || !holds(layout.deleting_destructor) || !layout.candidate_count) return false;
    for(std::size_t i=0;i<layout.candidate_count;++i) if(!holds(layout.candidates[i].routine)) return false;
    return true;
}

bool configure_country_write_watch(const unsigned char* base,std::uint32_t image_size,const WeeklyAiLayout& weekly_layout,
                                   const CountryWriteWatchLayout& layout,std::uint32_t choice,const wchar_t* log_path) noexcept {
    const std::uint32_t chosen=choice&watch_candidate_bits;
    if(!base || !chosen || (choice&~(watch_candidate_bits|watch_reads)) || layout.candidate_count>watch_candidate_capacity ||
       (chosen>>layout.candidate_count) || !layout.country_size || !log_path) return false;
    image=base;
    image_bytes=image_size;
    weekly=weekly_layout;
    bound=layout;
    trap_reads=(choice&watch_reads)!=0;
    log_file=CreateFileW(log_path,FILE_APPEND_DATA,FILE_SHARE_READ,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(log_file==INVALID_HANDLE_VALUE) return false;
    if(!AddVectoredExceptionHandler(1,&on_exception)) { CloseHandle(log_file); log_file=INVALID_HANDLE_VALUE; return false; }
    char line[1024];
    int n=std::snprintf(line,sizeof(line),"{\"type\":\"start\",\"reads\":%s,\"country_size\":%zu,\"candidates\":[",trap_reads?"true":"false",
                        layout.country_size);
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

WatchTotals country_write_watch_totals() noexcept {
    Guard guard;
    return totals;
}
void flush_country_write_watch() noexcept { write_log(true); }
}
