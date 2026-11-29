#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "block_guard.hpp"
#include "mimalloc.h"
#include <atomic>
#include <cstdio>
#include <cstring>

// Feature2::freed_block_guard (Balthazar, B-38, B-39). See block_guard.hpp for what it watches and what it cannot see.
namespace smt {
bool block_guard_active=false;
bool block_guard_quarantines=false;

namespace {
// ---- Pages ----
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
static_assert(page_count<=0xffffffffu,"Meta::owner holds a page number");
constexpr std::size_t meta_chunk_bytes=std::size_t{1}<<20;
constexpr std::size_t meta_chunk_entries=meta_chunk_bytes/sizeof(Meta);

unsigned char* region=nullptr;
Meta* meta=nullptr;
std::atomic<std::size_t> meta_committed{0};   // entries
SRWLOCK meta_lock=SRWLOCK_INIT;
std::atomic<std::size_t> next_page{0};
std::atomic<std::size_t> live_pages{0};
std::atomic<std::uint64_t> allocations{0}, frees{0}, declined{0}, double_frees{0}, trips{0}, distinct{0}, events{0};

// ---- Quarantine ----
// A ring of held blocks, oldest at `tail`. Only the ring's indices and counts are under the lock; a block is zeroed
// before it is pushed and checked after it is popped, both outside it, by the thread that owns it at that moment.
struct Held {
    void* block;
    std::uint64_t first;           // the block's first word at its free
    std::uint64_t serial;          // the quarantine's free count when it was held
    std::uint32_t size;            // mimalloc's usable size: every byte of it was zeroed
    std::uint32_t free_thread;
    std::uint32_t free_site[2];
};
Held* held=nullptr;
SRWLOCK held_lock=SRWLOCK_INIT;
std::uint64_t held_head=0, held_tail=0;   // under held_lock
std::size_t held_bytes=0;                 // under held_lock
std::atomic<std::uint64_t> quarantined{0}, released{0}, stale_writes{0};
constexpr int release_batch=8;            // the most blocks one free pops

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
    AcquireSRWLockShared(&held_lock);
    const std::uint64_t held_now=held_head-held_tail, bytes_now=held_bytes;
    ReleaseSRWLockShared(&held_lock);
    char line[512];
    const std::uint64_t a=allocations.load(), f=frees.load();
    const int n=std::snprintf(line,sizeof line,
        "{\"totals\":{\"allocations\":%llu,\"frees\":%llu,\"live\":%llu,\"live_pages\":%llu,\"declined\":%llu,"
        "\"double_frees\":%llu,\"trips\":%llu,\"distinct\":%llu,\"quarantined\":%llu,\"released\":%llu,\"held\":%llu,"
        "\"held_bytes\":%llu,\"stale_writes\":%llu}}\r\n",
        static_cast<unsigned long long>(a),static_cast<unsigned long long>(f),static_cast<unsigned long long>(a-f),
        static_cast<unsigned long long>(live_pages.load()),static_cast<unsigned long long>(declined.load()),
        static_cast<unsigned long long>(double_frees.load()),static_cast<unsigned long long>(trips.load()),
        static_cast<unsigned long long>(distinct.load()),static_cast<unsigned long long>(quarantined.load()),
        static_cast<unsigned long long>(released.load()),static_cast<unsigned long long>(held_now),
        static_cast<unsigned long long>(bytes_now),static_cast<unsigned long long>(stale_writes.load()));
    if(n>0 && n<static_cast<int>(sizeof line)) write_line(line,n);
}

// Every guarded event (a page allocation, a quarantined free) counts toward the periodic totals, so the log keeps going
// whichever of the two is serving.
void count_event() noexcept {
    if(!(events.fetch_add(1,std::memory_order_relaxed)+1&0xffff)) write_totals();
}

enum Decline : int { by_budget=0, by_region=1, by_commit=2 };
const char* const decline_names[]={"budget","region","commit"};
std::atomic<bool> decline_said[3];
void decline(int reason, std::size_t size) noexcept {
    declined.fetch_add(1,std::memory_order_relaxed);
    if(decline_said[reason].exchange(true,std::memory_order_relaxed)) return;
    char line[256];
    const int n=std::snprintf(line,sizeof line,
        "{\"declined\":\"%s\",\"size\":%zu,\"live_pages\":%llu,\"allocations\":%llu,\"next_page\":%llu}\r\n",
        decline_names[reason],size,static_cast<unsigned long long>(live_pages.load()),
        static_cast<unsigned long long>(allocations.load()),static_cast<unsigned long long>(next_page.load()));
    if(n>0 && n<static_cast<int>(sizeof line)) write_line(line,n);
}

// ---- Keys ----
// A trip's key is (instruction, kind); a stale write's is (free site, size, offset). The first sighting is logged in
// full; a repeat bumps the count, logged at powers of two.
constexpr std::size_t key_capacity=4096;
struct Key { std::atomic<std::uint64_t> key; std::atomic<std::uint64_t> count; };
Key keys[key_capacity];
enum Kind : int { after_free=0, overflow=1, wild=2, quarantine_kind=3 };
const char* const kind_names[]={"after_free","overflow","wild"};

// Returns the key's count after this sighting; 0 when the table is full.
std::uint64_t sight(std::uint64_t key, std::uint64_t& number) noexcept {
    key|=std::uint64_t{1}<<63;     // never 0, the empty slot
    std::size_t at=static_cast<std::size_t>((key*0x9e3779b97f4a7c15ull)>>52)&(key_capacity-1);
    for(std::size_t probe=0;probe<key_capacity;++probe,at=(at+1)&(key_capacity-1)) {
        std::uint64_t seen=keys[at].key.load(std::memory_order_acquire);
        if(!seen && keys[at].key.compare_exchange_strong(seen,key,std::memory_order_acq_rel)) seen=key;
        if(seen==key) { number=at; return keys[at].count.fetch_add(1,std::memory_order_relaxed)+1; }
    }
    return 0;
}
std::uint64_t trip_key(std::uintptr_t instruction, int kind) noexcept {
    return static_cast<std::uint64_t>(instruction)<<2|static_cast<std::uint64_t>(kind);
}
std::uint64_t stale_key(std::uint32_t site, std::uint32_t size, std::size_t offset) noexcept {
    return (static_cast<std::uint64_t>(site)<<32^static_cast<std::uint64_t>(size)<<12^offset)<<2|quarantine_kind;
}
// A repeat of a logged key, at powers of two.
void log_repeat(std::uint64_t count, std::uint64_t number) noexcept {
    if(!count || count==1 || count&(count-1)) return;
    char line[160];
    const int n=std::snprintf(line,sizeof line,"{\"count\":{\"key\":%llu,\"seen\":%llu}}\r\n",
                              static_cast<unsigned long long>(number),static_cast<unsigned long long>(count));
    if(n>0 && n<static_cast<int>(sizeof line)) write_line(line,n);
}

// ---- Trips ----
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
        const std::uint64_t count=sight(trip_key(step->instruction,step->kind),number);
        if(count==1) {
            distinct.fetch_add(1,std::memory_order_relaxed);
            log_trip(*step,context,number);
        } else {
            log_repeat(count,number);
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

// ---- Quarantine: the check at release ----
void log_stale(const Held& h, std::size_t offset, std::size_t changed, std::uint64_t key_number) noexcept {
    const auto* bytes=static_cast<const unsigned char*>(h.block);
    std::uint32_t value32=0;
    std::uint64_t value64=0;
    const std::size_t at32=offset&~std::size_t{3}, at64=offset&~std::size_t{7};
    std::memcpy(&value32,bytes+at32,h.size-at32<4?h.size-at32:4);
    std::memcpy(&value64,bytes+at64,h.size-at64<8?h.size-at64:8);
    std::uint64_t now;
    AcquireSRWLockShared(&held_lock);
    now=held_head;
    ReleaseSRWLockShared(&held_lock);
    char line[1024];
    int n=std::snprintf(line,sizeof line,
        "{\"stale_write\":\"0x%llx\",\"key\":%llu,\"size\":%u,\"offset\":\"0x%zx\",\"value32\":\"0x%x\",\"value64\":\"0x%llx\","
        "\"changed_bytes\":%zu,\"first_word\":",
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(h.block)),static_cast<unsigned long long>(key_number),
        h.size,offset,value32,static_cast<unsigned long long>(value64),changed);
    n+=describe(line+n,sizeof line-n,static_cast<std::uintptr_t>(h.first));
    n+=std::snprintf(line+n,sizeof line-n,",\"free_sites\":");
    n+=sites_text(line+n,sizeof line-n,h.free_site,2);
    if(n>0 && n<static_cast<int>(sizeof line))
        n+=std::snprintf(line+n,sizeof line-n,",\"free_thread\":%u,\"age_frees\":%llu,\"reader\":%lu}\r\n",h.free_thread,
                         static_cast<unsigned long long>(now-h.serial),GetCurrentThreadId());
    if(n>0 && n<static_cast<int>(sizeof line)) write_line(line,n);
}

// Reads a held block that has left the quarantine, reports a stale write, and gives the block back to mimalloc.
void release(const Held& h) noexcept {
    const auto* bytes=static_cast<const unsigned char*>(h.block);
    std::size_t offset=h.size, changed=0;
    const std::size_t words=h.size/8;
    const auto* word=static_cast<const std::uint64_t*>(h.block);
    for(std::size_t i=0;i<words;++i) {
        if(!word[i]) continue;
        for(int b=0;b<8;++b) if(bytes[i*8+b]) { if(offset==h.size) offset=i*8+b; ++changed; }
    }
    for(std::size_t i=words*8;i<h.size;++i) if(bytes[i]) { if(offset==h.size) offset=i; ++changed; }
    if(changed) {
        stale_writes.fetch_add(1,std::memory_order_relaxed);
        std::uint64_t number=0;
        const std::uint64_t count=sight(stale_key(h.free_site[0],h.size,offset&~std::size_t{3}),number);
        if(count==1) {
            distinct.fetch_add(1,std::memory_order_relaxed);
            log_stale(h,offset,changed,number);
        } else {
            log_repeat(count,number);
        }
    }
    mi_free(h.block);
    released.fetch_add(1,std::memory_order_relaxed);
}

// Pops up to `room` of the oldest held blocks into `out` while the quarantine is over either bound, or every one of
// them when `all`. Under held_lock.
int pop_locked(Held* out, int room, std::size_t incoming, bool all) noexcept {
    int popped=0;
    while(popped<room && held_tail<held_head &&
          (all || held_head-held_tail>=quarantine_slots || held_bytes+incoming>quarantine_bytes)) {
        out[popped]=held[held_tail%quarantine_slots];
        held_bytes-=out[popped].size;
        ++held_tail;
        ++popped;
    }
    return popped;
}
}

bool start_block_guard(const void* image, const wchar_t* log_path, GuardMode mode) noexcept {
    if(block_guard_active) return true;
    const bool diagnostic=mode==GuardMode::diagnostic;
    HMODULE self=nullptr;
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&start_block_guard),&self))
        return false;
    if(!module_spans(image,game_base,game_end,game_code_begin,game_code_end) ||
       !module_spans(self,dll_base,dll_end,dll_code_begin,dll_code_end))
        return false;
    region=static_cast<unsigned char*>(VirtualAlloc(nullptr,guard_reserve_bytes,MEM_RESERVE,PAGE_NOACCESS));
    meta=static_cast<Meta*>(VirtualAlloc(nullptr,page_count*sizeof(Meta),MEM_RESERVE,PAGE_NOACCESS));
    // Committed whole: its pages are the system's zero pages until a slot is first written. The shield holds nothing.
    if(diagnostic)
        held=static_cast<Held*>(VirtualAlloc(nullptr,quarantine_slots*sizeof(Held),MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    log_file=CreateFileW(log_path,FILE_APPEND_DATA,FILE_SHARE_READ,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(!region || !meta || (diagnostic && !held) || log_file==INVALID_HANDLE_VALUE ||
       !AddVectoredExceptionHandler(1,&on_exception)) {
        if(region) VirtualFree(region,0,MEM_RELEASE);
        if(meta) VirtualFree(meta,0,MEM_RELEASE);
        if(held) VirtualFree(held,0,MEM_RELEASE);
        if(log_file!=INVALID_HANDLE_VALUE) CloseHandle(log_file);
        region=nullptr; meta=nullptr; held=nullptr; log_file=INVALID_HANDLE_VALUE;
        return false;
    }
    char line[512];
    int n=std::snprintf(line,sizeof line,"{\"start\":\"freed_block_guard\",\"mode\":\"%s\",\"pages\":[[%zu,%zu]",
                        diagnostic?"diagnostic":"shield",shield_min_bytes,shield_max_bytes);
    if(diagnostic && n>0 && n<static_cast<int>(sizeof line))
        n+=std::snprintf(line+n,sizeof line-n,",[%zu,%zu]",guard_page_min_bytes,guard_page_max_bytes);
    if(n>0 && n<static_cast<int>(sizeof line))
        n+=std::snprintf(line+n,sizeof line-n,"],\"region\":\"0x%llx\",\"reserve\":%zu,\"budget\":%zu,",
                         static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(region)),guard_reserve_bytes,
                         guard_commit_budget);
    if(diagnostic && n>0 && n<static_cast<int>(sizeof line))
        n+=std::snprintf(line+n,sizeof line-n,"\"quarantine\":{\"slots\":%zu,\"bytes\":%zu,\"block_max\":%zu},",
                         quarantine_slots,quarantine_bytes,quarantine_block_max_bytes);
    if(n>0 && n<static_cast<int>(sizeof line))
        n+=std::snprintf(line+n,sizeof line-n,"\"game\":\"0x%llx\",\"smt\":\"0x%llx\",\"process\":%lu}\r\n",
                         static_cast<unsigned long long>(game_base),static_cast<unsigned long long>(dll_base),
                         GetCurrentProcessId());
    if(n>0 && n<static_cast<int>(sizeof line)) write_line(line,n);
    block_guard_quarantines=diagnostic;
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
        decline(by_budget,size);
        return nullptr;
    }
    // The block's pages, then its guard page: page numbers are handed out once, in order, and never again.
    const std::size_t first=next_page.fetch_add(pages+1,std::memory_order_relaxed);
    if(first+pages+1>page_count) {
        live_pages.fetch_sub(pages,std::memory_order_relaxed);
        decline(by_region,size);
        return nullptr;
    }
    if(!ensure_meta(first+pages) || !VirtualAlloc(page_of(first),pages*guard_page_bytes,MEM_COMMIT,PAGE_READWRITE)) {
        live_pages.fetch_sub(pages,std::memory_order_relaxed);
        decline(by_commit,size);
        return nullptr;
    }
    for(std::size_t page=first;page<=first+pages;++page) meta[page].owner=static_cast<std::uint32_t>(first+1);
    Meta& m=meta[first];
    game_sites(slot,m.alloc_site,2);
    m.size=static_cast<std::uint32_t>(size);
    m.state.store(live,std::memory_order_release);
    allocations.fetch_add(1,std::memory_order_relaxed);
    count_event();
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

bool quarantine_free(void* block, const std::uintptr_t* slot) noexcept {
    if(!block_guard_quarantines || !held) return false;
    const std::size_t size=mi_usable_size(block);
    if(!size || size>quarantine_block_max_bytes) return false;
    Held h{};
    h.block=block;
    std::memcpy(&h.first,block,size<8?size:8);
    h.size=static_cast<std::uint32_t>(size);
    h.free_thread=GetCurrentThreadId();
    game_sites(slot,h.free_site,2);
    std::memset(block,0,size);
    Held out[release_batch];
    AcquireSRWLockExclusive(&held_lock);
    const int popped=pop_locked(out,release_batch,size,false);
    h.serial=held_head;
    held[held_head%quarantine_slots]=h;
    ++held_head;
    held_bytes+=size;
    ReleaseSRWLockExclusive(&held_lock);
    quarantined.fetch_add(1,std::memory_order_relaxed);
    for(int i=0;i<popped;++i) release(out[i]);
    count_event();
    return true;
}

void drain_quarantine() noexcept {
    if(!held) return;
    for(;;) {
        Held out[release_batch];
        AcquireSRWLockExclusive(&held_lock);
        const int popped=pop_locked(out,release_batch,0,true);
        ReleaseSRWLockExclusive(&held_lock);
        if(!popped) return;
        for(int i=0;i<popped;++i) release(out[i]);
    }
}

GuardCounts block_guard_counts() noexcept {
    GuardCounts c;
    c.allocations=allocations.load(); c.frees=frees.load(); c.live=c.allocations-c.frees; c.live_pages=live_pages.load();
    c.declined=declined.load(); c.double_frees=double_frees.load(); c.trips=trips.load(); c.distinct=distinct.load();
    c.quarantined=quarantined.load(); c.released=released.load(); c.stale_writes=stale_writes.load();
    AcquireSRWLockShared(&held_lock);
    c.held_bytes=held_bytes;
    ReleaseSRWLockShared(&held_lock);
    return c;
}

void flush_block_guard() noexcept { write_totals(); }
}
