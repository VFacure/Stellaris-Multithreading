#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "block_guard.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>

// Feature2::freed_block_guard (Balthazar, B-38). See block_guard.hpp for what it watches and what it cannot see.
namespace smt {
bool block_guard_active=false;

namespace {
// Per page, in a side table committed as pages are handed out (a block's own pages are decommitted at its free). Every
// page of a block, and the guard page after it, names the block's first page (`owner`, plus one: 0 is a page no block
// ever had). The block's own record is its first page's.
enum : std::uint32_t { never=0, live=1, freed=2 };
struct Meta {
    std::uint32_t owner;           // first page of the block that holds this page, plus one; 0: none
    std::uint32_t size;            // first page only: the size asked for
    std::atomic<std::uint32_t> state;
    std::uint32_t free_thread;
    std::uint32_t alloc_site[2];   // the first game return addresses above the heap hook, as RVAs; 0: none
    std::uint32_t free_site[2];
};
static_assert(sizeof(Meta)==32);
constexpr std::size_t page_count=guard_reserve_bytes/guard_page_bytes;
constexpr std::size_t meta_chunk_bytes=std::size_t{1}<<20;
constexpr std::size_t meta_chunk_entries=meta_chunk_bytes/sizeof(Meta);

unsigned char* region=nullptr;
Meta* meta=nullptr;
std::atomic<std::size_t> meta_committed{0};   // entries
SRWLOCK meta_lock=SRWLOCK_INIT;
std::atomic<std::size_t> next_page{0};
std::atomic<std::size_t> live_pages{0};
std::atomic<std::uint64_t> allocations{0}, frees{0}, declined{0}, double_frees{0}, trips{0}, distinct{0};

std::uintptr_t game_base=0, game_end=0, game_code_begin=0, game_code_end=0;
std::uintptr_t dll_base=0, dll_end=0, dll_code_begin=0, dll_code_end=0;

HANDLE log_file=INVALID_HANDLE_VALUE;
SRWLOCK log_lock=SRWLOCK_INIT;

void write_line(const char* text, int length) noexcept {
    if(log_file==INVALID_HANDLE_VALUE || length<=0) return;
    AcquireSRWLockExclusive(&log_lock);
    DWORD written=0;
    WriteFile(log_file,text,static_cast<DWORD>(length),&written,nullptr);
    ReleaseSRWLockExclusive(&log_lock);
}

// The span from a module's first executable section to its last one's end, and the module's whole image.
bool module_spans(const void* module, std::uintptr_t& base, std::uintptr_t& end, std::uintptr_t& code_begin,
                  std::uintptr_t& code_end) noexcept {
    const auto* bytes=static_cast<const unsigned char*>(module);
    const auto* dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes);
    if(!bytes || dos->e_magic!=IMAGE_DOS_SIGNATURE) return false;
    const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(bytes+dos->e_lfanew);
    if(nt->Signature!=IMAGE_NT_SIGNATURE) return false;
    base=reinterpret_cast<std::uintptr_t>(bytes);
    end=base+nt->OptionalHeader.SizeOfImage;
    code_begin=code_end=0;
    const IMAGE_SECTION_HEADER* section=IMAGE_FIRST_SECTION(nt);
    for(WORD i=0;i<nt->FileHeader.NumberOfSections;++i,++section) {
        if(!(section->Characteristics&IMAGE_SCN_MEM_EXECUTE)) continue;
        const std::uintptr_t from=base+section->VirtualAddress, to=from+section->Misc.VirtualSize;
        if(!code_begin || from<code_begin) code_begin=from;
        if(to>code_end) code_end=to;
    }
    return code_begin && code_end>code_begin;
}

bool in_game_code(std::uintptr_t value) noexcept { return value>=game_code_begin && value<game_code_end; }
bool in_dll_code(std::uintptr_t value) noexcept { return value>=dll_code_begin && value<dll_code_end; }

// The first `count` words from `slot` up that lie in the game's code (the heap hook's callers), as RVAs. The words read
// are callers' frames, which are always mapped.
void game_sites(const std::uintptr_t* slot, std::uint32_t* out, int count) noexcept {
    int found=0;
    for(int i=0;i<24 && found<count && slot;++i)
        if(in_game_code(slot[i])) out[found++]=static_cast<std::uint32_t>(slot[i]-game_base);
    for(;found<count;++found) out[found]=0;
}

int describe(char* out, std::size_t room, std::uintptr_t address) noexcept {
    if(address>=game_base && address<game_end)
        return std::snprintf(out,room,"\"game+0x%llx\"",static_cast<unsigned long long>(address-game_base));
    if(address>=dll_base && address<dll_end)
        return std::snprintf(out,room,"\"smt+0x%llx\"",static_cast<unsigned long long>(address-dll_base));
    return std::snprintf(out,room,"\"0x%llx\"",static_cast<unsigned long long>(address));
}

int sites_text(char* out, std::size_t room, const std::uint32_t* sites, int count) noexcept {
    int n=std::snprintf(out,room,"[");
    bool first=true;
    for(int i=0;i<count && n>0 && static_cast<std::size_t>(n)<room;++i) {
        if(!sites[i]) continue;
        n+=std::snprintf(out+n,room-n,"%s\"game+0x%x\"",first?"":",",sites[i]);
        first=false;
    }
    if(n>0 && static_cast<std::size_t>(n)<room) n+=std::snprintf(out+n,room-n,"]");
    return n;
}

bool ensure_meta(std::size_t index) noexcept {
    if(index<meta_committed.load(std::memory_order_acquire)) return true;
    AcquireSRWLockExclusive(&meta_lock);
    bool ok=true;
    while(ok && index>=meta_committed.load(std::memory_order_relaxed)) {
        const std::size_t have=meta_committed.load(std::memory_order_relaxed);
        ok=VirtualAlloc(meta+have,meta_chunk_bytes,MEM_COMMIT,PAGE_READWRITE)!=nullptr;
        if(ok) meta_committed.store(have+meta_chunk_entries,std::memory_order_release);
    }
    ReleaseSRWLockExclusive(&meta_lock);
    return ok;
}

unsigned char* page_of(std::size_t index) noexcept { return region+index*guard_page_bytes; }
std::size_t rounded(std::size_t size) noexcept { return (size+15)&~std::size_t{15}; }
std::size_t pages_for(std::size_t size) noexcept { return (rounded(size)+guard_page_bytes-1)/guard_page_bytes; }
// The block whose first page is `first`: it ends where its last page ends, so a store past its end meets the guard page.
unsigned char* block_of(std::size_t first, std::size_t size) noexcept {
    return page_of(first)+pages_for(size)*guard_page_bytes-rounded(size);
}
// The first page of the block that holds `block`, or page_count when no block does.
std::size_t first_page(const void* block) noexcept {
    const std::size_t page=(reinterpret_cast<std::uintptr_t>(block)-reinterpret_cast<std::uintptr_t>(region))/guard_page_bytes;
    if(page>=meta_committed.load(std::memory_order_acquire) || !meta[page].owner) return page_count;
    return meta[page].owner-1;
}

void write_totals() noexcept {
    char line[320];
    const int n=std::snprintf(line,sizeof line,
        "{\"totals\":{\"allocations\":%llu,\"frees\":%llu,\"live\":%llu,\"declined\":%llu,\"double_frees\":%llu,"
        "\"trips\":%llu,\"distinct\":%llu}}\r\n",
        static_cast<unsigned long long>(allocations.load()),static_cast<unsigned long long>(frees.load()),
        static_cast<unsigned long long>(live_pages.load()),static_cast<unsigned long long>(declined.load()),
        static_cast<unsigned long long>(double_frees.load()),static_cast<unsigned long long>(trips.load()),
        static_cast<unsigned long long>(distinct.load()));
    if(n>0 && n<static_cast<int>(sizeof line)) write_line(line,n);
}

// ---- Trips ----
// Keys: (instruction, kind). The first sighting is logged in full; a repeat bumps the count, logged at powers of two.
constexpr std::size_t key_capacity=4096;
struct Key { std::atomic<std::uint64_t> key; std::atomic<std::uint64_t> count; };
Key keys[key_capacity];
enum Kind : int { after_free=0, overflow=1, wild=2 };
const char* const kind_names[]={"after_free","overflow","wild"};

// Returns the key's count after this sighting; 0 when the table is full.
std::uint64_t sight(std::uintptr_t instruction, int kind, std::uint64_t& number) noexcept {
    const std::uint64_t key=(static_cast<std::uint64_t>(instruction)<<2|static_cast<std::uint64_t>(kind))+1;
    std::size_t at=static_cast<std::size_t>((key*0x9e3779b97f4a7c15ull)>>52)&(key_capacity-1);
    for(std::size_t probe=0;probe<key_capacity;++probe,at=(at+1)&(key_capacity-1)) {
        std::uint64_t seen=keys[at].key.load(std::memory_order_acquire);
        if(!seen && keys[at].key.compare_exchange_strong(seen,key,std::memory_order_acq_rel)) seen=key;
        if(seen==key) { number=at; return keys[at].count.fetch_add(1,std::memory_order_relaxed)+1; }
    }
    return 0;
}

// One faulting access per thread, between the fault and the single step after it. A fixed table, so the handler never
// allocates or touches thread-local storage.
constexpr std::size_t step_capacity=512;
struct Step {
    std::atomic<DWORD> thread;
    std::uintptr_t address, instruction, page;
    std::size_t first;             // the block's first page; page_count for a page no block had
    int kind, access;
};
Step steps[step_capacity];

Step* step_of(DWORD thread, bool claim) noexcept {
    for(Step& step:steps) if(step.thread.load(std::memory_order_acquire)==thread) return &step;
    if(!claim) return nullptr;
    for(Step& step:steps) {
        DWORD expected=0;
        if(step.thread.compare_exchange_strong(expected,thread,std::memory_order_acq_rel)) return &step;
    }
    return nullptr;
}

void log_trip(const Step& step, const CONTEXT& context, std::uint64_t key_number) noexcept {
    char line[2048];
    int n=std::snprintf(line,sizeof line,"{\"trip\":\"%s\",\"key\":%llu,\"access\":\"%s\",\"address\":\"0x%llx\",",
                        kind_names[step.kind],static_cast<unsigned long long>(key_number),
                        step.access==1?"write":step.access==8?"execute":"read",
                        static_cast<unsigned long long>(step.address));
    static const Meta none{};
    const Meta& m=step.first<page_count?meta[step.first]:none;
    if(step.first<page_count) {
        const std::uintptr_t block=reinterpret_cast<std::uintptr_t>(block_of(step.first,m.size));
        n+=std::snprintf(line+n,sizeof line-n,"\"offset\":\"%s0x%llx\",\"block_size\":%u,",
                         step.address<block?"-":"",
                         static_cast<unsigned long long>(step.address<block?block-step.address:step.address-block),m.size);
    }
    n+=std::snprintf(line+n,sizeof line-n,"\"instruction\":");
    n+=describe(line+n,sizeof line-n,step.instruction);
    n+=std::snprintf(line+n,sizeof line-n,",\"thread\":%lu",GetCurrentThreadId());
    if(step.access==1) {  // the value the instruction stored, read back from the scratch page
        const std::uintptr_t page_end=step.page+guard_page_bytes;
        unsigned long long value=0;
        const std::size_t bytes=page_end-step.address<8?page_end-step.address:8;
        std::memcpy(&value,reinterpret_cast<const void*>(step.address),bytes);
        n+=std::snprintf(line+n,sizeof line-n,",\"value\":\"0x%llx\"",value);
    }
    n+=std::snprintf(line+n,sizeof line-n,",\"alloc_sites\":");
    n+=sites_text(line+n,sizeof line-n,m.alloc_site,2);
    n+=std::snprintf(line+n,sizeof line-n,",\"free_sites\":");
    n+=sites_text(line+n,sizeof line-n,m.free_site,2);
    n+=std::snprintf(line+n,sizeof line-n,",\"free_thread\":%u,\"stack\":[",m.free_thread);
    // Code addresses on the faulting thread's stack, from its stack pointer up: the game's routines and this DLL's
    // frames (which name the feature, through the DLL's symbols).
    const auto* tib=reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    const auto* word=reinterpret_cast<const std::uintptr_t*>(context.Rsp);
    const auto* top=reinterpret_cast<const std::uintptr_t*>(tib->StackBase);
    int listed=0;
    for(int i=0;i<4096 && word+i<top && listed<20 && n>0 && n<static_cast<int>(sizeof line)-64;++i) {
        const std::uintptr_t value=word[i];
        if(!in_game_code(value) && !in_dll_code(value)) continue;
        if(listed++) line[n++]=',';
        n+=describe(line+n,sizeof line-n,value);
    }
    if(n>0 && n<static_cast<int>(sizeof line)-4) n+=std::snprintf(line+n,sizeof line-n,"]}\r\n");
    if(n>0 && n<static_cast<int>(sizeof line)) write_line(line,n);
}

LONG CALLBACK on_exception(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD& record=*info->ExceptionRecord;
    CONTEXT& context=*info->ContextRecord;
    if(record.ExceptionCode==EXCEPTION_SINGLE_STEP) {
        Step* step=step_of(GetCurrentThreadId(),false);
        if(!step) return EXCEPTION_CONTINUE_SEARCH;
        std::uint64_t number=0;
        const std::uint64_t count=sight(step->instruction,step->kind,number);
        if(count==1) {
            distinct.fetch_add(1,std::memory_order_relaxed);
            log_trip(*step,context,number);
        } else if(count && !(count&(count-1))) {
            char line[160];
            const int n=std::snprintf(line,sizeof line,"{\"count\":{\"key\":%llu,\"seen\":%llu}}\r\n",
                                      static_cast<unsigned long long>(number),static_cast<unsigned long long>(count));
            if(n>0 && n<static_cast<int>(sizeof line)) write_line(line,n);
        }
        // Closed again: the page holds nothing live (a freed page is never handed out again, and a guard page or a page
        // no block had is never committed).
        VirtualFree(reinterpret_cast<void*>(step->page),guard_page_bytes,MEM_DECOMMIT);
        context.EFlags&=~0x100u;
        step->thread.store(0,std::memory_order_release);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if(record.ExceptionCode!=EXCEPTION_ACCESS_VIOLATION || record.NumberParameters<2) return EXCEPTION_CONTINUE_SEARCH;
    const std::uintptr_t address=static_cast<std::uintptr_t>(record.ExceptionInformation[1]);
    const std::uintptr_t start=reinterpret_cast<std::uintptr_t>(region);
    if(!region || address-start>=guard_reserve_bytes) return EXCEPTION_CONTINUE_SEARCH;
    const std::uintptr_t page=address&~static_cast<std::uintptr_t>(guard_page_bytes-1);
    const std::size_t first=first_page(reinterpret_cast<const void*>(address));
    int kind=wild;
    if(first<page_count) {
        const std::size_t index=(page-start)/guard_page_bytes;
        if(index>=first+pages_for(meta[first].size)) kind=overflow;
        else if(meta[first].state.load(std::memory_order_acquire)==freed) kind=after_free;
    }
    Step* step=step_of(GetCurrentThreadId(),true);
    if(!step) return EXCEPTION_CONTINUE_SEARCH;
    // The access goes through into a scratch page (zeroed: a read of a freed block sees zeros), one instruction.
    if(!VirtualAlloc(reinterpret_cast<void*>(page),guard_page_bytes,MEM_COMMIT,PAGE_READWRITE)) {
        step->thread.store(0,std::memory_order_release);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    trips.fetch_add(1,std::memory_order_relaxed);
    step->address=address;
    step->instruction=reinterpret_cast<std::uintptr_t>(record.ExceptionAddress);
    step->page=page;
    step->first=first;
    step->kind=kind;
    step->access=static_cast<int>(record.ExceptionInformation[0]);
    context.EFlags|=0x100u;
    return EXCEPTION_CONTINUE_EXECUTION;
}
}

bool start_block_guard(const void* image, const wchar_t* log_path) noexcept {
    if(block_guard_active) return true;
    HMODULE self=nullptr;
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&start_block_guard),&self))
        return false;
    if(!module_spans(image,game_base,game_end,game_code_begin,game_code_end) ||
       !module_spans(self,dll_base,dll_end,dll_code_begin,dll_code_end))
        return false;
    region=static_cast<unsigned char*>(VirtualAlloc(nullptr,guard_reserve_bytes,MEM_RESERVE,PAGE_NOACCESS));
    meta=static_cast<Meta*>(VirtualAlloc(nullptr,page_count*sizeof(Meta),MEM_RESERVE,PAGE_NOACCESS));
    log_file=CreateFileW(log_path,FILE_APPEND_DATA,FILE_SHARE_READ,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(!region || !meta || log_file==INVALID_HANDLE_VALUE || !AddVectoredExceptionHandler(1,&on_exception)) {
        if(region) VirtualFree(region,0,MEM_RELEASE);
        if(meta) VirtualFree(meta,0,MEM_RELEASE);
        if(log_file!=INVALID_HANDLE_VALUE) CloseHandle(log_file);
        region=nullptr; meta=nullptr; log_file=INVALID_HANDLE_VALUE;
        return false;
    }
    char line[400];
    const int n=std::snprintf(line,sizeof line,
        "{\"start\":\"freed_block_guard\",\"sizes\":[[%zu,%zu],[%zu,%zu]],\"region\":\"0x%llx\",\"reserve\":%zu,"
        "\"budget\":%zu,\"game\":\"0x%llx\",\"smt\":\"0x%llx\",\"process\":%lu}\r\n",
        guard_min_bytes,guard_max_bytes,guard_medium_min_bytes,guard_medium_max_bytes,
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(region)),guard_reserve_bytes,guard_commit_budget,
        static_cast<unsigned long long>(game_base),static_cast<unsigned long long>(dll_base),GetCurrentProcessId());
    if(n>0 && n<static_cast<int>(sizeof line)) write_line(line,n);
    block_guard_active=true;
    return true;
}

bool guard_owns(const void* block) noexcept {
    return region && reinterpret_cast<std::uintptr_t>(block)-reinterpret_cast<std::uintptr_t>(region)<guard_reserve_bytes;
}

void* guard_allocate(std::size_t size, const std::uintptr_t* slot) noexcept {
    if(!block_guard_wants(size)) return nullptr;
    const std::size_t pages=pages_for(size);
    if(live_pages.fetch_add(pages,std::memory_order_relaxed)+pages>guard_commit_budget/guard_page_bytes) {
        live_pages.fetch_sub(pages,std::memory_order_relaxed);
        declined.fetch_add(1,std::memory_order_relaxed);
        return nullptr;
    }
    // The block's pages, then its guard page: page numbers are handed out once, in order, and never again.
    const std::size_t first=next_page.fetch_add(pages+1,std::memory_order_relaxed);
    if(first+pages+1>page_count || !ensure_meta(first+pages) ||
       !VirtualAlloc(page_of(first),pages*guard_page_bytes,MEM_COMMIT,PAGE_READWRITE)) {
        live_pages.fetch_sub(pages,std::memory_order_relaxed);
        declined.fetch_add(1,std::memory_order_relaxed);
        return nullptr;
    }
    for(std::size_t page=first;page<=first+pages;++page) meta[page].owner=static_cast<std::uint32_t>(first+1);
    Meta& m=meta[first];
    game_sites(slot,m.alloc_site,2);
    m.size=static_cast<std::uint32_t>(size);
    m.state.store(live,std::memory_order_release);
    if(!(allocations.fetch_add(1,std::memory_order_relaxed)+1&0xffff)) write_totals();
    return block_of(first,size);
}

void guard_free(void* block, const std::uintptr_t* slot) noexcept {
    const std::size_t first=first_page(block);
    std::uint32_t expected=live;
    if(first>=page_count || block!=block_of(first,meta[first].size) ||
       !meta[first].state.compare_exchange_strong(expected,freed,std::memory_order_acq_rel)) {
        double_frees.fetch_add(1,std::memory_order_relaxed);
        std::uint32_t site[2];
        game_sites(slot,site,2);
        char line[320];
        int n=std::snprintf(line,sizeof line,"{\"double_free\":\"0x%llx\",\"thread\":%lu,\"sites\":",
                            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(block)),GetCurrentThreadId());
        n+=sites_text(line+n,sizeof line-n,site,2);
        if(n>0 && n<static_cast<int>(sizeof line)-4) n+=std::snprintf(line+n,sizeof line-n,"}\r\n");
        if(n>0 && n<static_cast<int>(sizeof line)) write_line(line,n);
        return;
    }
    Meta& m=meta[first];
    game_sites(slot,m.free_site,2);
    m.free_thread=GetCurrentThreadId();
    const std::size_t pages=pages_for(m.size);
    VirtualFree(page_of(first),pages*guard_page_bytes,MEM_DECOMMIT);
    live_pages.fetch_sub(pages,std::memory_order_relaxed);
    frees.fetch_add(1,std::memory_order_relaxed);
}

std::size_t guard_size(const void* block) noexcept {
    const std::size_t first=first_page(block);
    return first<page_count?meta[first].size:0;
}

void* guard_reallocate(void* block, std::size_t size, const std::uintptr_t* slot, void* (*fallback)(std::size_t)) noexcept {
    if(!size) { guard_free(block,slot); return nullptr; }
    const std::size_t old_size=guard_size(block);
    void* moved=guard_allocate(size,slot);
    if(!moved) moved=fallback(size);
    if(!moved) return nullptr;                          // as the C runtime: the old block stays
    std::memcpy(moved,block,old_size<size?old_size:size);
    guard_free(block,slot);
    return moved;
}

GuardCounts block_guard_counts() noexcept {
    GuardCounts c;
    c.allocations=allocations.load(); c.frees=frees.load(); c.live=live_pages.load(); c.declined=declined.load();
    c.double_frees=double_frees.load(); c.trips=trips.load(); c.distinct=distinct.load();
    return c;
}

void flush_block_guard() noexcept { write_totals(); }
}
