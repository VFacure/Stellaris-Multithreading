// Country write watch (Feature2::country_write_watch): the production hooks and exception handler over model
// countries, with the reviewed layout.
//
//   country_write_watch_test <build-id> [reads|heap]
//
// Without a mode it runs the write-only mode, then itself again with `reads` and with `heap` (a process binds the watch
// once).
//
// A fake image holds the country registry global and the watched globals at their reviewed RVAs. The countries are
// one array with the reviewed stride, as in the engine, each with the reviewed vtable and id fields. The candidates
// are stand-ins behind the production hooks: each runs a script of stores and loads and so plays "a subtree that
// touches memory". The engine's own candidates are checked from their instructions by tools/country_write_watch.py;
// this test checks what the watch does around a call:
//
//   - a store into another country, a watched global or the shared scratch message is logged once per store, with the
//     candidate, both country ids, the offset, the storing instruction and its call chain, and the value lands;
//   - a store into the watched country itself, into a byte of a protected page that belongs to nothing watched, and
//     into a registry entry that is not a country object is let through and not logged;
//   - a page opened for one instruction is protected again: the next store trips again;
//   - every page has its own protection back when the call returns, a read-only page included;
//   - a store that straddles two pages, and a block copy over several, arrive whole; the copy trips once per page;
//   - with `reads`, a load from another country is logged too, and returns the right value;
//   - a call whose argument is not a registered country, and a call inside an open window, run unwatched;
//   - a store by another thread during a window is logged as that;
//   - a country added to or removed from the registry is watched or not from the next window on;
//   - a fault that is not the watch's reaches the next handler, inside a window and outside one;
//   - the log's start, trip, count and totals lines say the same as the counters;
//   - the injector's words for a choice give the build's candidate bits, and a wrong word gives nothing;
//   - with `heap` (A7): a store into a heap block the run did not allocate is logged as `heap`, into the model image's
//     own data as `image` with its RVA, and into a block the run allocated through the hooked allocation routines
//     (malloc, calloc, realloc) as `own`; the run's own stack stays open; another thread's heap store is counted; every
//     value lands, and every fenced region has its protection back after the call;
//   - a block a run allocated is its own in that window only: written in a later window, it is heap;
// - with `heap`: a store into an object the subject's lists name, or into the watching thread's scratch pool
//     (found through slot 0 of the thread's TLS array), is `owned`; an object another country's list names too is heap
//     and counted as contested;
//   - a region whose protection the system refuses is logged once as `unfenced`, not tried again, and is no protection
//     failure; a watched country's page that refuses still is one.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "country_write_watch.hpp"
#include "smt_api.hpp"
#include "watch_choice.hpp"
#include "weekly_ai.hpp"
#include <intrin.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static void check(bool ok,const std::string& why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why.c_str());std::exit(1);}}

namespace {
constexpr std::size_t page=0x1000;
constexpr std::uint32_t countries=6;

// The stores and loads a script makes. Each is its own routine, so the log's code address can be told apart.
__attribute__((noinline)) void store32(volatile std::uint32_t* at,std::uint32_t value) { *at=value; }
__attribute__((noinline)) void store64(volatile std::uint64_t* at,std::uint64_t value) { *at=value; }
__attribute__((noinline)) std::uint32_t load32(const volatile std::uint32_t* at) { return *at; }
// The end of the store routines, for the range check below; never called for its result.
__attribute__((noinline)) void after_stores() {}

struct Op {
    enum Kind { write32, write64, read32, copy, nested, bystander, foreign_fault, own_malloc, own_calloc_realloc, stack_write,
                bystander_alloc, write_bystander_block } kind;
    unsigned char* at=nullptr; std::uint64_t value=0; std::size_t size=0; std::size_t candidate=0; void* argument=nullptr;
};
std::vector<Op> scripts[smt::watch_candidate_capacity];
std::uint64_t ran[smt::watch_candidate_capacity];
std::uint32_t last_read=0;
void* last_arguments[4];
unsigned char copy_source[3*page];
// A read-only page of the test's own: a store into it is a fault the watch must hand on.
unsigned char* foreign_page=nullptr;
unsigned foreign_faults=0;
// The heap mode's own blocks: allocated inside the window through the watch's entries, written, read back, freed after.
std::vector<void*> own_made;
std::uint32_t own_read_back=0,stack_read_back=0;
unsigned char* bystander_block=nullptr;

std::uintptr_t run_script(std::size_t index);
template<std::size_t Index> __attribute__((noinline)) std::uintptr_t model_candidate(void* a,void* b,void* c,void* d) {
    last_arguments[0]=a; last_arguments[1]=b; last_arguments[2]=c; last_arguments[3]=d;
    return run_script(Index);
}
using Model=std::uintptr_t(*)(void*,void*,void*,void*);
Model models[]={&model_candidate<0>,&model_candidate<1>,&model_candidate<2>,&model_candidate<3>};

__attribute__((noinline)) std::uintptr_t run_script(std::size_t index) {
    ++ran[index];
    // A copy: a nested call may run another script, and must not move this one.
    const std::vector<Op> script=scripts[index];
    for(const Op& op:script) {
        switch(op.kind) {
        case Op::write32: store32(reinterpret_cast<volatile std::uint32_t*>(op.at),static_cast<std::uint32_t>(op.value)); break;
        case Op::write64: store64(reinterpret_cast<volatile std::uint64_t*>(op.at),op.value); break;
        case Op::read32: last_read=load32(reinterpret_cast<const volatile std::uint32_t*>(op.at)); break;
        case Op::copy: __movsb(op.at,copy_source,op.size); break;   // one repeating string instruction, as a large memcpy is
        case Op::nested: models[op.candidate](op.argument,nullptr,nullptr,nullptr); break;
        case Op::bystander: std::thread([&op]{ store32(reinterpret_cast<volatile std::uint32_t*>(op.at),static_cast<std::uint32_t>(op.value)); }).join(); break;
        case Op::foreign_fault: store32(reinterpret_cast<volatile std::uint32_t*>(foreign_page),7); break;
        case Op::own_malloc: {
            auto* block=static_cast<unsigned char*>(smt::watch_malloc_entry(256));
            store32(reinterpret_cast<volatile std::uint32_t*>(block+8),static_cast<std::uint32_t>(op.value));
            own_read_back=load32(reinterpret_cast<const volatile std::uint32_t*>(block+8));
            own_made.push_back(block);
            break;
        }
        case Op::own_calloc_realloc: {
            auto* block=static_cast<unsigned char*>(smt::watch_calloc_entry(4,32));
            block=static_cast<unsigned char*>(smt::watch_realloc_entry(block,4096));
            store32(reinterpret_cast<volatile std::uint32_t*>(block+4000),static_cast<std::uint32_t>(op.value));
            own_made.push_back(block);
            break;
        }
        case Op::bystander_alloc:
            std::thread([]{ bystander_block=static_cast<unsigned char*>(smt::watch_malloc_entry(64)); }).join();
            break;
        case Op::write_bystander_block:
            store32(reinterpret_cast<volatile std::uint32_t*>(bystander_block+4),static_cast<std::uint32_t>(op.value));
            break;
        case Op::stack_write: {
            volatile std::uint32_t local=0;
            store32(&local,static_cast<std::uint32_t>(op.value));
            stack_read_back=local;
            break;
        }
        }
    }
    return 0x1234500+index;
}

// The handler after the watch's: it opens the test's own read-only page, as a game's own handler would handle its fault.
LONG CALLBACK foreign_handler(EXCEPTION_POINTERS* info) {
    const auto* record=info->ExceptionRecord;
    if(record->ExceptionCode!=static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION) ||
       reinterpret_cast<unsigned char*>(record->ExceptionInformation[1])!=foreign_page) return EXCEPTION_CONTINUE_SEARCH;
    ++foreign_faults;
    DWORD old=0;
    VirtualProtect(foreign_page,page,PAGE_READWRITE,&old);
    return EXCEPTION_CONTINUE_EXECUTION;
}

struct World {
    const smt::BuildAdapter* build=nullptr;
    smt::CountryWriteWatchLayout layout{};
    unsigned char* image=nullptr;
    unsigned char* array=nullptr;          // the countries, side by side
    unsigned char* registry=nullptr;
    unsigned char* entries=nullptr;
    unsigned char* scratch=nullptr;        // the shared scratch message
    unsigned char* impostor=nullptr;       // a registry entry that is not a country object
    template<class T> T& at(std::uintptr_t rva) { return *reinterpret_cast<T*>(image+rva); }
    unsigned char* country(std::uint32_t index) { return array+index*layout.country_size; }
    std::uint32_t id(std::uint32_t index) { return 0x5000000u|index; }
    void commit(std::uintptr_t rva,std::size_t bytes) {
        const std::uintptr_t low=rva&~(page-1);
        check(VirtualAlloc(image+low,((rva+bytes-low)+page-1)&~(page-1),MEM_COMMIT,PAGE_READWRITE)!=nullptr,"commit a global's page");
    }
    unsigned char*& entry(std::uint32_t index) {
        const auto& w=build->weekly_ai;
        return *reinterpret_cast<unsigned char**>(entries+index*w.registry_entry_stride+w.registry_entry_object_offset);
    }
    void set_count(std::uint32_t count) { *reinterpret_cast<std::uint32_t*>(registry+build->weekly_ai.registry_count_offset)=count; }
    // What the daily update passes a candidate for this country.
    void* argument(std::size_t candidate,std::uint32_t index) { return country(index)+layout.candidates[candidate].country_offset; }
};
World world;

DWORD protection_of(const unsigned char* at) {
    MEMORY_BASIC_INFORMATION info{};
    check(VirtualQuery(at,&info,sizeof(info))!=0,"query a page");
    return info.Protect;
}
// Every page of the countries and of the watched globals has the protection the test gave it.
void check_restored(const unsigned char* read_only_page,const char* when) {
    const std::size_t bytes=(countries*world.layout.country_size+page-1)&~(page-1);
    for(std::size_t offset=0;offset<bytes;offset+=page) {
        const unsigned char* at=world.array+offset;
        check(protection_of(at)==(at==read_only_page?PAGE_READONLY:PAGE_READWRITE),std::string("a country page has its protection back ")+when);
    }
    for(std::size_t i=0;i<world.layout.global_count;++i)
        check(protection_of(world.image+world.layout.globals[i].rva)==PAGE_READWRITE,std::string("a global's page has its protection back ")+when);
    check(protection_of(world.scratch)==PAGE_READWRITE,std::string("the scratch message's page has its protection back ")+when);
}

std::uintptr_t call(std::size_t candidate,void* argument,const unsigned char* read_only_page=nullptr) {
    void* second=reinterpret_cast<void*>(std::uintptr_t{0xabc0});
    const std::uint64_t before=ran[candidate];
    const std::uintptr_t result=models[candidate](argument,second,nullptr,nullptr);
    check(ran[candidate]==before+1 && result==0x1234500+candidate,"the candidate runs once and its result comes back");
    check_restored(read_only_page,"after the call");
    return result;
}

std::wstring log_path;
std::vector<std::string> log_lines() {
    HANDLE file=CreateFileW(log_path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
    check(file!=INVALID_HANDLE_VALUE,"open the log");
    std::string text; char buffer[4096]; DWORD got=0;
    while(ReadFile(file,buffer,sizeof(buffer),&got,nullptr) && got) text.append(buffer,got);
    CloseHandle(file);
    std::vector<std::string> lines;
    for(std::size_t start=0;start<text.size();) {
        const std::size_t end=text.find('\n',start);
        check(end!=std::string::npos,"every log line ends with a newline");
        lines.push_back(text.substr(start,end-start));
        start=end+1;
    }
    return lines;
}
bool has(const std::string& line,const std::string& part) { return line.find(part)!=std::string::npos; }
std::string field(const std::string& line,const std::string& name) {
    const std::string key="\""+name+"\":";
    const std::size_t at=line.find(key);
    if(at==std::string::npos) return {};
    std::size_t begin=at+key.size();
    const bool quoted=line[begin]=='"';
    if(quoted) ++begin;
    return line.substr(begin,line.find_first_of(quoted?"\"":",}",begin)-begin);
}
// The trip lines that hold every given part.
std::vector<std::string> trips_with(std::initializer_list<std::string> parts) {
    std::vector<std::string> found;
    for(const auto& line:log_lines()) {
        if(!has(line,"\"type\":\"trip\"")) continue;
        bool all=true;
        for(const auto& part:parts) all=all && has(line,part);
        if(all) found.push_back(line);
    }
    return found;
}
std::string hex(std::uint64_t value) { char text[32]; std::snprintf(text,sizeof(text),"0x%llx",static_cast<unsigned long long>(value)); return text; }
std::string country_part(const char* name,std::uint32_t index) { return std::string("\"")+name+"\":"+std::to_string(world.id(index)); }
// The count the log holds for a trip line's key after a flush.
std::uint64_t logged_count(const std::string& trip) {
    const std::string key="\"key\":"+field(trip,"key")+",";
    std::uint64_t count=0;
    for(const auto& line:log_lines()) if(has(line,"\"type\":\"count\"") && has(line,key)) count=std::strtoull(field(line,"count").c_str(),nullptr,10);
    return count;
}
}

int heap_mode();

int main(int argc,char** argv) {
    check(argc==2 || (argc==3 && (!std::strcmp(argv[2],"reads") || !std::strcmp(argv[2],"heap"))),
          "usage: country_write_watch_test <build-id> [reads|heap]");
    const bool reads=argc==3 && !std::strcmp(argv[2],"reads");
    const bool heap=argc==3 && !std::strcmp(argv[2],"heap");
    world.build=smt::find_build_id(argv[1]);
    check(world.build && (world.build->features2&smt::bit(smt::Feature2::country_write_watch)),"the build offers the country write watch");
    world.layout=world.build->country_write_watch;
    const auto& w=world.build->weekly_ai;
    const auto& layout=world.layout;
    check(layout.candidate_count==4 && layout.country_size>3*page && layout.global_count>=3,"the reviewed layout: four candidates, a country of several pages, three globals");

    // The fake image: the registry global and the watched globals at their RVAs.
    world.image=static_cast<unsigned char*>(VirtualAlloc(nullptr,world.build->image_size,MEM_RESERVE,PAGE_NOACCESS));
    check(world.image!=nullptr,"reserve the fake image");
    world.commit(w.country_registry_global_rva,8);
    std::size_t scratch_global=layout.global_count,inline_global=layout.global_count;
    for(std::size_t i=0;i<layout.global_count;++i) {
        world.commit(layout.globals[i].rva,layout.globals[i].pointer?8:layout.globals[i].size);
        if(layout.globals[i].pointer) scratch_global=i; else if(inline_global==layout.global_count) inline_global=i;
    }
    check(scratch_global<layout.global_count && inline_global<layout.global_count,"the layout watches a pointer global and an inline one");
    world.scratch=static_cast<unsigned char*>(VirtualAlloc(nullptr,(layout.globals[scratch_global].size+page-1)&~(page-1),MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
    world.at<unsigned char*>(layout.globals[scratch_global].rva)=world.scratch;

    // The countries, one array with the reviewed stride; one more page after it, so the last country's last page is whole.
    const std::size_t array_bytes=((countries*layout.country_size+page-1)&~(page-1))+page;
    world.array=static_cast<unsigned char*>(VirtualAlloc(nullptr,array_bytes,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
    world.impostor=static_cast<unsigned char*>(VirtualAlloc(nullptr,(layout.country_size+page-1)&~(page-1),MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
    world.registry=static_cast<unsigned char*>(VirtualAlloc(nullptr,page,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
    world.entries=static_cast<unsigned char*>(VirtualAlloc(nullptr,page,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
    foreign_page=static_cast<unsigned char*>(VirtualAlloc(nullptr,page,MEM_COMMIT|MEM_RESERVE,PAGE_READONLY));
    check(world.scratch && world.array && world.impostor && world.registry && world.entries && foreign_page,"allocate the model world");
    *reinterpret_cast<unsigned char**>(world.registry+w.registry_entries_offset)=world.entries;
    world.at<unsigned char*>(w.country_registry_global_rva)=world.registry;
    for(std::uint32_t i=0;i<countries;++i) {
        *reinterpret_cast<unsigned char**>(world.country(i))=world.image+layout.country_vtable_rva;
        *reinterpret_cast<std::uint32_t*>(world.country(i)+w.country_id_offset)=world.id(i);
        world.entry(i)=world.country(i);
    }
    // Slot `countries` holds an object of another class under a matching id: it is not a country and is not watched.
    *reinterpret_cast<std::uint32_t*>(world.impostor+w.country_id_offset)=world.id(countries);
    world.entry(countries)=world.impostor;
    world.set_count(countries+1);
    for(std::size_t i=0;i<sizeof(copy_source);++i) copy_source[i]=static_cast<unsigned char>(i*7+1);

    // The log goes to a file of its own in the temporary folder.
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH,temp);
    log_path=std::wstring(temp)+L"smt_write_watch_"+std::to_wstring(GetCurrentProcessId())+L".jsonl";
    DeleteFileW(log_path.c_str());

    // The injector's words for a choice (watch_choice.hpp): the build's own names and `reads`, each once.
    {
        const std::wstring names[4]={std::wstring(layout.candidates[0].name,layout.candidates[0].name+std::strlen(layout.candidates[0].name)),
                                     std::wstring(layout.candidates[1].name,layout.candidates[1].name+std::strlen(layout.candidates[1].name)),
                                     std::wstring(layout.candidates[2].name,layout.candidates[2].name+std::strlen(layout.candidates[2].name)),
                                     std::wstring(layout.candidates[3].name,layout.candidates[3].name+std::strlen(layout.candidates[3].name))};
        const struct { std::wstring text; bool valid; std::uint32_t choice; const char* why; } words[]={
            {names[0],true,1u,"one candidate"},
            {names[3],true,8u,"the last candidate is its own bit"},
            {names[2]+L","+names[0],true,5u,"two candidates in any order"},
            {names[1]+L",reads",true,2u|smt::watch_reads,"a candidate and reads"},
            {L"reads,"+names[1],true,2u|smt::watch_reads,"reads first"},
            {names[0]+L","+names[1]+L","+names[2]+L","+names[3]+L",reads",true,0xfu|smt::watch_reads,"everything"},
            {L"reads",false,0,"reads alone names no candidate"},
            {L"",false,0,"an empty choice"},
            {names[0]+L",",false,0,"a trailing comma"},
            {L","+names[0],false,0,"a leading comma"},
            {names[0]+L","+names[0],false,0,"a candidate twice"},
            {names[0]+L",reads,reads",false,0,"reads twice"},
            {names[0]+L"x",false,0,"a name with more letters"},
            {names[0].substr(0,names[0].size()-1),false,0,"a name cut short"},
            {L"Reads,"+names[0],false,0,"a word in another case"},
            {names[0]+L",heap",true,1u|smt::watch_heap,"a candidate and heap"},
            {L"heap,reads,"+names[3],true,8u|smt::watch_heap|smt::watch_reads,"heap, reads and a candidate"},
            {L"heap",false,0,"heap alone names no candidate"},
            {names[0]+L",heap,heap",false,0,"heap twice"},
            {names[0]+L" ,"+names[1],false,0,"a space"}};
        for(const auto& word:words) {
            std::uint32_t parsed=0xdeadu;
            const bool valid=smt::parse_watch_choice(word.text,layout,parsed);
            check(valid==word.valid && parsed==word.choice,std::string("the injector's watch words: ")+word.why);
        }
    }

    // A choice that names no candidate, one beyond the build's list, or an unknown bit binds nothing. (0x800: 0x400 is
    // `save`.)
    static_assert(!(0x800u&smt::watch_choice_bits));
    for(const std::uint32_t bad:{0u,smt::watch_reads,smt::watch_heap,1u<<layout.candidate_count,1u|0x800u})
        check(!smt::configure_country_write_watch(world.image,world.build->image_size,w,layout,bad,log_path.c_str()),"a bad choice is refused");
    check(GetFileAttributesW(log_path.c_str())==INVALID_FILE_ATTRIBUTES,"a refused choice opens no log");
    if(heap) return heap_mode();

    // Candidates 0, 1 and 2 are chosen and hooked; candidate 3 is left alone, as the DLL leaves an unchosen one.
    const std::uint32_t choice=0b111u|(reads?smt::watch_reads:0u);
    check(smt::configure_country_write_watch(world.image,world.build->image_size,w,layout,choice,log_path.c_str()),"the watch binds");
    check(AddVectoredExceptionHandler(0,&foreign_handler)!=nullptr,"install the handler after the watch's");
    check(MH_Initialize()==MH_OK,"MinHook starts");
    for(std::size_t i=0;i<3;++i)
        check(MH_CreateHook(reinterpret_cast<void*>(models[i]),reinterpret_cast<void*>(smt::watch_candidate_entries[i]),
                            reinterpret_cast<void**>(&smt::original_watch_candidates[i]))==MH_OK,"hook a candidate");
    check(MH_EnableHook(MH_ALL_HOOKS)==MH_OK,"enable the hooks");

    const auto start=log_lines();
    check(start.size()==1 && has(start[0],"\"type\":\"start\"") && has(start[0],reads?"\"reads\":true":"\"reads\":false") &&
          has(start[0],std::string("\"candidates\":[\"")+layout.candidates[0].name+"\",\""+layout.candidates[1].name+"\",\""+layout.candidates[2].name+"\"]") &&
          has(start[0],"\"country_size\":"+std::to_string(layout.country_size)) && has(start[0],std::string("\"")+layout.globals[0].name+"\""),
          "the start line names the chosen candidates, the mode, the country size and the globals");

    const std::size_t inner=0x2000;     // an offset no page of which is shared with a neighbour's neighbour
    auto totals=smt::country_write_watch_totals();
    check(totals.calls==0 && totals.windows==0,"nothing is counted before the first call");

    // 1. One window: own store open; another country, an inline global and the scratch message logged; values land.
    const std::uint32_t subject=2,other=4;
    unsigned char* own_field=world.country(subject)+0x100;
    unsigned char* other_field=world.country(other)+inner;
    unsigned char* global_field=world.image+layout.globals[inline_global].rva;
    scripts[0]={{Op::write32,own_field,0x11},{Op::write32,other_field,0x22},{Op::write32,global_field,0x33},
                {Op::write32,world.scratch+0x10,0x44},{Op::read32,other_field}};
    call(0,world.argument(0,subject));
    check(last_arguments[0]==world.argument(0,subject) && last_arguments[1]==reinterpret_cast<void*>(std::uintptr_t{0xabc0}),"the candidate gets its own arguments");
    check(*reinterpret_cast<std::uint32_t*>(own_field)==0x11 && *reinterpret_cast<std::uint32_t*>(other_field)==0x22 &&
          *reinterpret_cast<std::uint32_t*>(global_field)==0x33 && *reinterpret_cast<std::uint32_t*>(world.scratch+0x10)==0x44 && last_read==0x22,
          "every store lands and the load reads it back");
    totals=smt::country_write_watch_totals();
    const std::uint64_t expected_first=reads?4:3;
    check(totals.calls==1 && totals.windows==1 && totals.trips==expected_first && totals.distinct==expected_first && totals.bystander_trips==0 &&
          totals.dropped==0 && totals.protect_failures==0,"one window, one trip per watched access, nothing for the country's own field");
    check(totals.unwatched_objects==1,"the registry entry of another class is left out and counted");
    const std::string candidate0=std::string("\"candidate\":\"")+layout.candidates[0].name+"\"";
    const auto country_trip=trips_with({candidate0,"\"access\":\"write\"","\"target\":\"country\"",country_part("target_country",other),
                                        "\"offset\":\""+hex(inner)+"\"",country_part("subject_country",subject),"\"thread\":\"watched\"",
                                        "\"address\":\""+hex(reinterpret_cast<std::uintptr_t>(other_field))+"\""});
    check(country_trip.size()==1,"the store into another country is one trip line with the candidate, both ids, the offset and the address");
    // The code address is the storing instruction, inside store32, spelled module+offset; the chain starts at its caller.
    const std::string code=field(country_trip[0],"code");
    const auto module=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    // This test's own file name, whatever the build called it.
    char own_path[MAX_PATH];
    check(GetModuleFileNameA(nullptr,own_path,MAX_PATH)<MAX_PATH,"find the test's own path");
    const char* own_name=std::strrchr(own_path,'\\');
    const std::string prefix=std::string(own_name?own_name+1:own_path)+"+";
    check(code.rfind(prefix,0)==0,"a code address outside the game image is spelled module+offset ("+code+")");
    const std::uintptr_t code_at=module+std::strtoull(code.c_str()+prefix.size(),nullptr,16);
    check(code_at>=reinterpret_cast<std::uintptr_t>(&store32) && code_at<reinterpret_cast<std::uintptr_t>(&store32)+64,"the code address is the store in store32");
    check(has(country_trip[0],"\"stack\":[\""+prefix),"the trip carries its call chain");
    check(trips_with({candidate0,"\"target\":\"global\"",std::string("\"global\":\"")+layout.globals[inline_global].name+"\"","\"offset\":\"0x0\""}).size()==1,
          "the store into an inline global is one trip line with its name");
    check(trips_with({candidate0,"\"target\":\"global\"",std::string("\"global\":\"")+layout.globals[scratch_global].name+"\"","\"offset\":\"0x10\""}).size()==1,
          "the store into the scratch message is one trip line with its offset");
    check(trips_with({"\"access\":\"read\""}).size()==(reads?1u:0u),reads?"the load from another country is a read trip":"without reads, a load trips nothing");
    check(trips_with({country_part("target_country",subject)}).empty(),"the watched country's own field is never a trip");

    // 2. A page opened for one instruction is protected again: three stores in one window are three trips of one key.
    scripts[0]={{Op::write32,other_field,1},{Op::write32,other_field,2},{Op::write32,other_field,3}};
    call(0,world.argument(0,subject));
    auto now=smt::country_write_watch_totals();
    check(now.trips==totals.trips+3 && now.distinct==totals.distinct && *reinterpret_cast<std::uint32_t*>(other_field)==3,
          "each of three stores in one window trips, under the key already known");
    smt::flush_country_write_watch();
    check(logged_count(country_trip[0])==4,"the count line holds every sighting of the key");
    totals=now;

    // 3. Bytes of a protected page that belong to nothing watched; the registry entry that is not a country.
    unsigned char* beyond=world.country(countries-1)+layout.country_size+8;   // after the last country, on its last page
    check((reinterpret_cast<std::uintptr_t>(beyond)&~(page-1))==((reinterpret_cast<std::uintptr_t>(world.country(countries-1))+layout.country_size-1)&~(page-1)),
          "the model has free bytes on the last country's last page");
    scripts[0]={{Op::write32,beyond,0x55},{Op::write32,world.impostor+inner,0x66}};
    call(0,world.argument(0,subject));
    now=smt::country_write_watch_totals();
    check(now.trips==totals.trips && now.neighbour_trips==totals.neighbour_trips+1 && now.distinct==totals.distinct &&
          *reinterpret_cast<std::uint32_t*>(beyond)==0x55 && *reinterpret_cast<std::uint32_t*>(world.impostor+inner)==0x66,
          "a store beside a watched object is let through uncounted as a trip; an object of another class is not protected");
    totals=now;

    // 4. The watched country's own pages stay open, so a neighbour's bytes on them are not seen; its other bytes are.
    unsigned char* shared=world.country(subject+1)+8;                          // country 3's start, on country 2's last page
    check((reinterpret_cast<std::uintptr_t>(shared)&~(page-1))==((reinterpret_cast<std::uintptr_t>(world.country(subject))+layout.country_size-1)&~(page-1)),
          "the model's neighbour starts on the watched country's last page");
    // (An offset of its own: a key is the offset and the code, whichever other country it was first seen on.)
    scripts[0]={{Op::write32,shared,0x77},{Op::write32,world.country(subject+1)+inner+0x100,0x88}};
    call(0,world.argument(0,subject));
    now=smt::country_write_watch_totals();
    check(now.trips==totals.trips+1 && now.neighbour_trips==totals.neighbour_trips && *reinterpret_cast<std::uint32_t*>(shared)==0x77,
          "a neighbour's bytes on the watched country's own page are open; its bytes on its own pages trip");
    check(trips_with({country_part("target_country",subject+1),"\"offset\":\""+hex(inner+0x100)+"\""}).size()==1,"the neighbour's own page is watched");
    totals=now;

    // 5. A store across two pages and a block copy over three arrive whole; a read-only page stays read-only.
    unsigned char* country0=world.country(0);
    unsigned char* boundary=reinterpret_cast<unsigned char*>((reinterpret_cast<std::uintptr_t>(country0)+2*page-1)&~(page-1));
    check(boundary+0x10+2*page+0x40<=country0+layout.country_size,"the copy stays inside the country it is aimed at");
    unsigned char* read_only=reinterpret_cast<unsigned char*>((reinterpret_cast<std::uintptr_t>(world.country(5))+inner)&~(page-1));
    DWORD old=0;
    check(VirtualProtect(read_only,page,PAGE_READONLY,&old),"make one country page read-only");
    scripts[1]={{Op::write64,boundary-4,0x1122334455667788ull},{Op::copy,boundary+0x10,0,2*page+0x40}};
    call(1,world.argument(1,subject),read_only);
    std::uint64_t straddled=0;
    std::memcpy(&straddled,boundary-4,8);
    check(straddled==0x1122334455667788ull && !std::memcmp(boundary+0x10,copy_source,2*page+0x40),"a store across pages and a copy over pages arrive whole");
    now=smt::country_write_watch_totals();
    check(now.trips>=totals.trips+2 && now.trips<=totals.trips+5 && now.protect_failures==0 && now.dropped==0,
          "a block copy trips once per page it enters, not once per byte (+"+std::to_string(now.trips-totals.trips)+")");
    check(!trips_with({std::string("\"candidate\":\"")+layout.candidates[1].name+"\"",country_part("target_country",0)}).empty(),
          "the second candidate's trips carry its own name");
    check(VirtualProtect(read_only,page,PAGE_READWRITE,&old),"make the page writable again");
    totals=now;

    // 6. With reads: a load from another country trips and still returns the value; a load from a global does not.
    *reinterpret_cast<std::uint32_t*>(world.country(other)+inner+0x40)=0xfeed;
    scripts[0]={{Op::read32,global_field},{Op::read32,world.country(other)+inner+0x40}};
    call(0,world.argument(0,subject));
    now=smt::country_write_watch_totals();
    check(last_read==0xfeed && now.trips==totals.trips+(reads?1:0),reads?"a load from another country trips once and reads the value; a global is only write-watched"
                                                                         :"without reads no load trips");
    check(trips_with({"\"access\":\"read\"","\"target\":\"global\""}).empty(),"a load from a global is never a trip");
    if(reads) {
        const auto read_trip=trips_with({"\"access\":\"read\"","\"offset\":\""+hex(inner+0x40)+"\""});
        check(read_trip.size()==1,"the read trip names its offset");
        const std::string read_code=field(read_trip[0],"code");
        const std::uintptr_t read_at=module+std::strtoull(read_code.c_str()+prefix.size(),nullptr,16);
        check(read_at>=reinterpret_cast<std::uintptr_t>(&load32) && read_at<reinterpret_cast<std::uintptr_t>(&after_stores),"the read's code address is the load in load32");
    }
    totals=now;

    // 7. An argument that is not a registered country: the candidate runs unwatched.
    std::vector<unsigned char> stranger(layout.country_size);
    *reinterpret_cast<unsigned char**>(stranger.data())=world.image+layout.country_vtable_rva;
    *reinterpret_cast<std::uint32_t*>(stranger.data()+w.country_id_offset)=world.id(1);   // a real id, another object
    scripts[0]={{Op::write32,other_field,0x99}};
    call(0,stranger.data()+layout.candidates[0].country_offset);
    now=smt::country_write_watch_totals();
    check(now.calls==totals.calls+1 && now.windows==totals.windows && now.unknown_callers==totals.unknown_callers+1 && now.trips==totals.trips &&
          *reinterpret_cast<std::uint32_t*>(other_field)==0x99,"a call for an object the registry does not hold under its id opens no window");
    totals=now;

    // 8. A call inside an open window runs under that window: no second window, the outer candidate's name.
    scripts[2]={{Op::write32,world.country(0)+inner+0x80,0xaa}};
    scripts[0]={{Op::nested,nullptr,0,0,2,world.argument(2,1)}};
    call(0,world.argument(0,subject));
    now=smt::country_write_watch_totals();
    check(now.calls==totals.calls+2 && now.windows==totals.windows+1 && now.nested==totals.nested+1 && now.trips==totals.trips+1 && ran[2]==1,
          "the inner call is counted as nested and its store trips in the outer window (calls +"+std::to_string(now.calls-totals.calls)+
          ", windows +"+std::to_string(now.windows-totals.windows)+", nested +"+std::to_string(now.nested-totals.nested)+
          ", unknown +"+std::to_string(now.unknown_callers-totals.unknown_callers)+
          ", trips +"+std::to_string(now.trips-totals.trips)+", inner runs "+std::to_string(ran[2])+")");
    check(trips_with({candidate0,country_part("subject_country",subject),"\"offset\":\""+hex(inner+0x80)+"\""}).size()==1,"the inner store is logged under the open window");
    totals=now;

    // 9. Another thread's store during a window.
    scripts[0]={{Op::bystander,world.country(other)+inner+0xc0,0xbb}};
    call(0,world.argument(0,subject));
    now=smt::country_write_watch_totals();
    check(now.bystander_trips==totals.bystander_trips+1 && now.trips==totals.trips && *reinterpret_cast<std::uint32_t*>(world.country(other)+inner+0xc0)==0xbb,
          "another thread's store lands and is counted apart");
    check(trips_with({"\"thread\":\"other\"","\"offset\":\""+hex(inner+0xc0)+"\""}).size()==1,"another thread's store is logged as that");
    totals=now;

    // 10. The registry changes between windows: a removed country is no longer watched, an added one is.
    world.entry(other)=nullptr;
    world.entry(countries)=nullptr;
    scripts[0]={{Op::write32,other_field,0xcc},{Op::write32,world.country(0)+inner,0xdd}};
    call(0,world.argument(0,subject));
    now=smt::country_write_watch_totals();
    check(now.trips==totals.trips+1 && now.unwatched_objects==totals.unwatched_objects,"a country taken out of the registry is not watched; the others still are");
    world.entry(other)=world.country(other);
    scripts[0]={{Op::write32,other_field,0xee}};
    call(0,world.argument(0,subject));
    check(smt::country_write_watch_totals().trips==now.trips+1,"a country put back into the registry is watched again");
    totals=smt::country_write_watch_totals();

    // 11. A fault that is not the watch's goes to the next handler, inside a window and outside one.
    scripts[0]={{Op::foreign_fault}};
    call(0,world.argument(0,subject));
    check(foreign_faults==1 && *reinterpret_cast<std::uint32_t*>(foreign_page)==7,"a foreign fault inside a window reaches the next handler");
    check(VirtualProtect(foreign_page,page,PAGE_READONLY,&old),"protect the foreign page again");
    store32(reinterpret_cast<volatile std::uint32_t*>(foreign_page),7);
    check(foreign_faults==2,"a foreign fault outside a window reaches the next handler");
    now=smt::country_write_watch_totals();
    check(now.trips==totals.trips && now.neighbour_trips==totals.neighbour_trips && now.protect_failures==0,"a foreign fault is not counted");

    // 12. An unchosen candidate runs as the engine's own code: nothing is counted for it.
    scripts[3]={{Op::write32,other_field,0xff}};
    models[3](world.argument(3,subject),nullptr,nullptr,nullptr);
    check(smt::country_write_watch_totals().calls==now.calls && *reinterpret_cast<std::uint32_t*>(other_field)==0xff,"an unchosen candidate is not watched");

    // 13. The totals line says what the counters say.
    smt::flush_country_write_watch();
    now=smt::country_write_watch_totals();
    std::string last_totals;
    std::size_t trip_lines=0;
    for(const auto& line:log_lines()) { if(has(line,"\"type\":\"totals\"")) last_totals=line; trip_lines+=has(line,"\"type\":\"trip\""); }
    check(field(last_totals,"calls")==std::to_string(now.calls) && field(last_totals,"windows")==std::to_string(now.windows) &&
          field(last_totals,"trips")==std::to_string(now.trips) && field(last_totals,"bystander_trips")==std::to_string(now.bystander_trips) &&
          field(last_totals,"neighbour_trips")==std::to_string(now.neighbour_trips) && field(last_totals,"nested")==std::to_string(now.nested) &&
          field(last_totals,"unknown_callers")==std::to_string(now.unknown_callers) && field(last_totals,"distinct")==std::to_string(now.distinct),
          "the totals line matches the counters: "+last_totals);
    // Each candidate's windows, by name (I9, tools/sitting_go.py): they add up to every window; the first two candidates,
    // which the cases above call, have some; the third, chosen but never called, and the unchosen fourth have none.
    std::uint64_t per_candidate=0;
    bool each_counted=has(last_totals,"\"candidate_windows\":{");
    for(std::size_t i=0;i<layout.candidate_count && i<smt::watch_candidate_capacity;++i) {
        each_counted=each_counted && field(last_totals,layout.candidates[i].name)==std::to_string(now.candidate_windows[i]) &&
                     (i<2?now.candidate_windows[i]>0:now.candidate_windows[i]==0);
        per_candidate+=now.candidate_windows[i];
    }
    check(each_counted && per_candidate==now.windows,"the totals line counts each candidate's windows by name: "+last_totals);
    check(trip_lines==now.distinct,"the log holds one trip line per distinct key");

    MH_DisableHook(MH_ALL_HOOKS);
    DeleteFileW(log_path.c_str());
    std::printf("country write watch (%s): %llu calls, %llu windows, %llu trips under %llu keys, %llu by another thread, %llu beside a watched object; "
                "every store landed and every page got its protection back\n",reads?"writes and reads":"writes",static_cast<unsigned long long>(now.calls),
                static_cast<unsigned long long>(now.windows),static_cast<unsigned long long>(now.trips),static_cast<unsigned long long>(now.distinct),
                static_cast<unsigned long long>(now.bystander_trips),static_cast<unsigned long long>(now.neighbour_trips));
    std::fflush(stdout);
    if(reads) return 0;
    // The modes with reads and with the heap fence, each in a process of its own: the watch is bound once per process.
    char self[MAX_PATH];
    check(GetModuleFileNameA(nullptr,self,MAX_PATH)<MAX_PATH,"find the test's own path");
    for(const char* mode:{"reads","heap"}) {
        std::string command="\""+std::string(self)+"\" "+argv[1]+" "+mode;
        STARTUPINFOA startup{}; startup.cb=sizeof(startup);
        PROCESS_INFORMATION child{};
        check(CreateProcessA(self,command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child),std::string("start the run with ")+mode);
        WaitForSingleObject(child.hProcess,INFINITE);
        DWORD exit_code=1;
        GetExitCodeProcess(child.hProcess,&exit_code);
        CloseHandle(child.hThread); CloseHandle(child.hProcess);
        check(exit_code==0,std::string("the run with ")+mode+" passes");
    }
    return 0;
}

// The engine's allocator, for the heap mode: a bump arena committed before any window, so every block it hands out
// lies on a page the fence covers (a real heap may commit a fresh page in the window, and a fresh page is open).
unsigned char* arena=nullptr;
std::size_t arena_used=0;
constexpr std::size_t arena_bytes=1<<20;
void* arena_malloc(std::size_t size) {
    size=(size+15)&~std::size_t{15};
    if(arena_used+size>arena_bytes) return nullptr;
    void* block=arena+arena_used;
    arena_used+=size;
    return block;
}
void* arena_calloc(std::size_t count,std::size_t size) {
    void* block=arena_malloc(count*size);
    if(block) std::memset(block,0,count*size);
    return block;
}
void* arena_realloc(void* block,std::size_t size) {
    void* moved=arena_malloc(size);
    if(moved && block) std::memcpy(moved,block,std::min<std::size_t>(size,128));  // the test only grows a 128-byte block
    return moved;
}
void arena_free(void*) {}

// The system's VirtualProtect, hooked for the refused-region case: it refuses to lower the protection of any page of
// [refuse_begin, refuse_end), as the system does for memory it will not let a process protect.
using ProtectRoutine=BOOL(WINAPI*)(LPVOID,SIZE_T,DWORD,PDWORD);
ProtectRoutine system_protect=nullptr;
std::uintptr_t refuse_begin=0,refuse_end=0;
unsigned refused_attempts=0;
BOOL WINAPI refusing_protect(LPVOID at,SIZE_T size,DWORD protection,PDWORD old) {
    const auto begin=reinterpret_cast<std::uintptr_t>(at);
    if(begin<refuse_end && begin+size>refuse_begin && (protection==PAGE_READONLY || protection==PAGE_NOACCESS)) {
        ++refused_attempts;
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return system_protect(at,size,protection,old);
}

// The heap fence (watch_heap, A7). Candidates 0 and 1 are chosen with `heap`; the watch's allocation entries stand for the
// executable's _malloc_base, _calloc_base, _realloc_base and _free_base, and call the arena above.
int heap_mode() {
    const auto& w=world.build->weekly_ai;
    const auto& layout=world.layout;
    arena=static_cast<unsigned char*>(VirtualAlloc(nullptr,arena_bytes,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
    check(arena!=nullptr,"the model allocator's arena");
    smt::original_watch_malloc=&arena_malloc;
    smt::original_watch_calloc=&arena_calloc;
    smt::original_watch_realloc=&arena_realloc;
    smt::original_watch_free=&arena_free;
    // A page of the model image that holds no watched global: the executable's own data.
    std::uintptr_t data_rva=0x100000;
    for(bool clash=true;clash;) {
        clash=false;
        for(std::size_t i=0;i<layout.global_count;++i)
            if(((layout.globals[i].rva^data_rva)&~(page-1))==0) { data_rva+=page; clash=true; }
        if(((w.country_registry_global_rva^data_rva)&~(page-1))==0) { data_rva+=page; clash=true; }
    }
    world.commit(data_rva,8);
    // A block the run did not make, as a shared container's storage is: plain private memory, on a page of its own,
    // because a process heap page may also hold a vectored handler entry, which the fence leaves open.
    auto* shared=static_cast<unsigned char*>(VirtualAlloc(nullptr,page,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
    check(shared!=nullptr,"a shared heap block");
    const DWORD shared_before=protection_of(shared);
    check(shared_before==PAGE_READWRITE,"the shared block lies on a plain read-write page");

    const std::uint32_t choice=1u|2u|smt::watch_heap;
    check(smt::configure_country_write_watch(world.image,world.build->image_size,w,layout,choice,log_path.c_str()),"the watch binds with heap");
    check(MH_Initialize()==MH_OK,"MinHook starts");
    void* protect_routine=reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"VirtualProtect"));
    check(MH_CreateHook(reinterpret_cast<void*>(models[0]),reinterpret_cast<void*>(smt::watch_candidate_entries[0]),
                        reinterpret_cast<void**>(&smt::original_watch_candidates[0]))==MH_OK &&
          MH_CreateHook(reinterpret_cast<void*>(models[1]),reinterpret_cast<void*>(smt::watch_candidate_entries[1]),
                        reinterpret_cast<void**>(&smt::original_watch_candidates[1]))==MH_OK &&
          MH_CreateHook(protect_routine,reinterpret_cast<void*>(&refusing_protect),reinterpret_cast<void**>(&system_protect))==MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS)==MH_OK,
          "hook candidates 0 and 1, and the system's VirtualProtect");
    check(has(log_lines().front(),"\"heap\":true"),"the start line says the heap is fenced");

    const std::uint32_t subject=1,other=3;
    // The subject's own store comes first: were its pages fenced, it would be the heap key's first sighting.
    scripts[0]={{Op::write32,world.country(subject)+0x100,0xa6},
                {Op::write32,shared+0x10,0xa1},
                {Op::write32,world.image+data_rva+0x20,0xa2},
                {Op::own_malloc,nullptr,0xa3},
                {Op::own_calloc_realloc,nullptr,0xa4},
                {Op::stack_write,nullptr,0xa5},
                {Op::write32,world.country(other)+0x2000,0xa7},
                {Op::bystander,shared+0x40,0xa8},
                // A block another thread allocates in the window is not the run's: the run's store into it is heap.
                {Op::bystander_alloc,nullptr,0},
                {Op::write_bystander_block,nullptr,0xa9}};
    const auto before=smt::country_write_watch_totals();
    models[0](world.argument(0,subject),nullptr,nullptr,nullptr);
    smt::flush_country_write_watch();
    const auto after=smt::country_write_watch_totals();

    check(*reinterpret_cast<std::uint32_t*>(shared+0x10)==0xa1 && *reinterpret_cast<std::uint32_t*>(world.image+data_rva+0x20)==0xa2 &&
          own_read_back==0xa3 && *reinterpret_cast<std::uint32_t*>(static_cast<unsigned char*>(own_made.at(1))+4000)==0xa4 &&
          stack_read_back==0xa5 && *reinterpret_cast<std::uint32_t*>(world.country(subject)+0x100)==0xa6 &&
          *reinterpret_cast<std::uint32_t*>(world.country(other)+0x2000)==0xa7 && *reinterpret_cast<std::uint32_t*>(shared+0x40)==0xa8 &&
          bystander_block && *reinterpret_cast<std::uint32_t*>(bystander_block+4)==0xa9,
          "every store lands under the heap fence");
    check(after.windows==before.windows+1 && after.fenced_regions>before.fenced_regions && after.protect_failures==0,
          "one window fenced regions and restored them all");
    const auto heap_trips=trips_with({"\"target\":\"heap\"","\"thread\":\"watched\"","\"address\":\""+hex(reinterpret_cast<std::uintptr_t>(shared+0x10))+"\""});
    check(heap_trips.size()==1 && has(heap_trips[0],"\"stack\":[\""),"a store into a block the run did not make is a heap trip, with its call chain");
    check(trips_with({"\"target\":\"image\"","\"offset\":\""+hex(data_rva+0x20)+"\""}).size()==1,
          "a store into the image's own data is an image trip at its RVA");
    // The test's own stores into its blocks are one key, seen twice; the C runtime's own writes into them (realloc
    // freeing the block it moved) are the run's own too, under their own keys.
    const auto own=trips_with({"\"target\":\"own\"","\"code\":\"country_write_watch_test"});
    check(own.size()==1 && logged_count(own[0])==2 && after.own_trips>=before.own_trips+2,
          "both stores into the run's own blocks (malloc, and calloc grown by realloc) are own trips under one key");
    check(trips_with({"\"target\":\"heap\"","\"address\":\""+hex(reinterpret_cast<std::uintptr_t>(own_made[0])+8)+"\""}).empty(),
          "the run's own block is not reported as heap");
    check(trips_with({"\"target\":\"country\"",country_part("target_country",other)}).size()==1,
          "the object watch still works beside the heap fence");
    check(after.bystander_trips>before.bystander_trips && !trips_with({"\"target\":\"heap\"","\"thread\":\"other\""}).empty(),
          "another thread's heap store is counted under its own key");
    check(after.own_overflow==0 && after.image_trips==before.image_trips+1,"no own block was lost, one image trip");
    // Every fenced page has its protection back.
    check(protection_of(shared)==shared_before && protection_of(world.image+data_rva)==PAGE_READWRITE &&
          protection_of(world.registry)==PAGE_READWRITE && protection_of(world.entries)==PAGE_READWRITE &&
          protection_of(world.country(other))==PAGE_READWRITE,"every fenced region has its protection back");
    // A block a run allocated is its own in that window only: the next window's run writing it writes heap.
    {
        auto* kept=static_cast<unsigned char*>(own_made.at(0));
        scripts[0]={{Op::write32,kept+16,0xb1}};
        const auto earlier=smt::country_write_watch_totals();
        models[0](world.argument(0,subject),nullptr,nullptr,nullptr);
        const auto now=smt::country_write_watch_totals();
        // (The run's own copy of its script is heap too: the C runtime's heap is not the model arena.)
        check(*reinterpret_cast<std::uint32_t*>(kept+16)==0xb1 && now.own_trips==earlier.own_trips && now.heap_trips>earlier.heap_trips,
              "a block allocated in an earlier window is heap in the next one, not the new run's own ("+
              std::to_string(now.own_trips-earlier.own_trips)+" own, "+std::to_string(now.heap_trips-earlier.heap_trips)+" heap, "+
              std::to_string(now.windows-earlier.windows)+" windows)");
    }

    // an earlier change: memory a window finds owned before the run starts. The projects candidate (1) owns the objects its lists
    // name, unless another country's list names one too; every candidate owns the watching thread's scratch pool.
    {
        check(layout.owned_count==2 && layout.thread_scratch.initializer.size,"the reviewed layout names two owned lists and the scratch pool");
        const smt::WatchOwnedList* pointers=nullptr;
        const smt::WatchOwnedList* ids=nullptr;
        for(std::size_t i=0;i<layout.owned_count;++i) (layout.owned[i].registry_global_rva?ids:pointers)=&layout.owned[i];
        check(pointers && ids && pointers->candidate==1 && ids->candidate==1,"one list of pointers and one of ids, both the projects candidate's");
        const auto& scratch=layout.thread_scratch;
        auto* region=static_cast<unsigned char*>(VirtualAlloc(nullptr,8*page,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
        check(region!=nullptr,"the owned objects' region");
        unsigned char* project=region;              // named by the subject only
        unsigned char* contested=region+0x400;      // named by the subject and by country `other`
        unsigned char* situation=region+page;       // found through the registry under its id
        unsigned char* registry=region+2*page;
        unsigned char* registry_entries=registry+0x100;
        unsigned char* lists=region+3*page;
        unsigned char* tls_block=region+4*page;
        unsigned char* pool=region+5*page;
        unsigned char* pool_data=pool+0x100;
        unsigned char* buffer=pool+0x200;
        unsigned char* elements=pool+0x300;
        unsigned char* nobody=region+6*page;        // heap nobody owns
        const auto put=[](unsigned char* at,const void* value) { *reinterpret_cast<const void**>(at)=value; };
        const auto put32=[](unsigned char* at,std::uint32_t value) { *reinterpret_cast<std::uint32_t*>(at)=value; };
        put(project,world.image+pointers->vtable_rva);
        put(contested,world.image+pointers->vtable_rva);
        const std::uint32_t situation_id=0x2000003;
        put(situation,world.image+ids->vtable_rva);
        put32(situation+ids->object_id_offset,situation_id);
        world.commit(ids->registry_global_rva,8);
        world.at<unsigned char*>(ids->registry_global_rva)=registry;
        put(registry+ids->registry_entries_offset,registry_entries);
        put32(registry+ids->registry_count_offset,8);
        put(registry_entries+(situation_id&ids->index_mask)*ids->registry_entry_stride+ids->registry_entry_object_offset,situation);
        unsigned char* mine=static_cast<unsigned char*>(world.argument(1,subject));
        unsigned char* theirs=static_cast<unsigned char*>(world.argument(1,other));
        put(lists,project); put(lists+8,contested);
        put(lists+0x100,contested);
        put32(lists+0x200,situation_id);
        put(mine+pointers->list_offset,lists); put32(mine+pointers->count_offset,2);
        put(mine+ids->list_offset,lists+0x200); put32(mine+ids->count_offset,1);
        put(theirs+pointers->list_offset,lists+0x100); put32(theirs+pointers->count_offset,1);
        // The scratch pool: the guard set, one buffer in the first vector, an empty second vector.
        tls_block[scratch.tls_guard_offset]=1;
        put(tls_block+scratch.tls_slot_offset,pool);
        put(pool+8,pool_data); put32(pool+0x10,4); put32(pool+0x14,1);
        put(pool+0x18+8,pool_data+0x80); put32(pool+0x18+0x10,2); put32(pool+0x18+0x14,0);
        put(pool_data,buffer);
        put(buffer,world.image+scratch.buffer_vtable_rva); put(buffer+8,elements); put32(buffer+0x10,8);
        // The thread's TLS array (TEB+0x58) with slot 0 on the model block, for this one call; the other slots unchanged.
        auto** array_slot=reinterpret_cast<unsigned char***>(reinterpret_cast<unsigned char*>(NtCurrentTeb())+0x58);
        unsigned char** system_array=*array_slot;
        unsigned char* model_array[16]{};
        for(std::size_t i=1;system_array && i<16;++i) model_array[i]=system_array[i];
        model_array[0]=tls_block;
        scripts[1]={{Op::write32,project+0x20,0xc1},{Op::write32,situation+0x35c,0xc2},{Op::write32,pool+0x14,0xc3},
                    {Op::write32,elements+8,0xc4},{Op::write32,contested+0x20,0xc5},{Op::write32,nobody+0x10,0xc6}};
        const auto earlier=smt::country_write_watch_totals();
        *array_slot=model_array;
        models[1](world.argument(1,subject),nullptr,nullptr,nullptr);
        *array_slot=system_array;
        smt::flush_country_write_watch();
        const auto now=smt::country_write_watch_totals();
        check(*reinterpret_cast<std::uint32_t*>(project+0x20)==0xc1 && *reinterpret_cast<std::uint32_t*>(situation+0x35c)==0xc2 &&
              *reinterpret_cast<std::uint32_t*>(pool+0x14)==0xc3 && *reinterpret_cast<std::uint32_t*>(elements+8)==0xc4 &&
              *reinterpret_cast<std::uint32_t*>(contested+0x20)==0xc5 && *reinterpret_cast<std::uint32_t*>(nobody+0x10)==0xc6,
              "every store into owned memory lands");
        // Found owned: the project and the situation; the pool, its two vectors' arrays, the buffer and its elements.
        check(now.owned_objects==earlier.owned_objects+7 && now.owned_contested==earlier.owned_contested+1,
              "the window finds the subject's two objects and the pool's five blocks owned, and the shared object contested ("+
              std::to_string(now.owned_objects-earlier.owned_objects)+" owned, "+std::to_string(now.owned_contested-earlier.owned_contested)+" contested)");
        // Exactly four owned: the contested object and the heap nobody owns are not. (The heap count also holds the
        // C runtime's own writes for the run's copy of its script.)
        check(now.owned_trips==earlier.owned_trips+4 && now.heap_trips>=earlier.heap_trips+2,
              "stores into the project, the situation and the scratch pool are owned; into the contested object and other heap, heap ("+
              std::to_string(now.owned_trips-earlier.owned_trips)+" owned, "+std::to_string(now.heap_trips-earlier.heap_trips)+" heap)");
        check(trips_with({std::string("\"candidate\":\"")+layout.candidates[1].name+"\"","\"target\":\"owned\""}).size()==1,
              "the owned stores are one trip line under the projects candidate");
        for(std::size_t offset=0;offset<7*page;offset+=page) check(protection_of(region+offset)==PAGE_READWRITE,"the owned region has its protection back");
        put32(mine+pointers->count_offset,0); put32(mine+ids->count_offset,0); put32(theirs+pointers->count_offset,0);
        VirtualFree(region,0,MEM_RELEASE);
    }

    // A region the system will not protect is a hole in the fence: logged once, skipped from then on, and no protection
    // failure. A watched country's page that will not protect is one.
    {
        auto* hole=static_cast<unsigned char*>(VirtualAlloc(nullptr,page,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
        check(hole!=nullptr,"a region to refuse");
        refuse_begin=reinterpret_cast<std::uintptr_t>(hole); refuse_end=refuse_begin+page;
        scripts[0]={{Op::write64,hole+0x10,0xd1}};
        const auto earlier=smt::country_write_watch_totals();
        models[0](world.argument(0,subject),nullptr,nullptr,nullptr);
        const unsigned attempts=refused_attempts;
        models[0](world.argument(0,subject),nullptr,nullptr,nullptr);
        smt::flush_country_write_watch();
        const auto now=smt::country_write_watch_totals();
        std::size_t lines=0;
        for(const auto& line:log_lines()) if(has(line,"\"type\":\"unfenced\"") && has(line,"\"allocation\":\""+hex(refuse_begin)+"\"")) ++lines;
        check(*reinterpret_cast<std::uint64_t*>(hole+0x10)==0xd1 && attempts>=1 && refused_attempts==attempts &&
              now.unfenced_regions==earlier.unfenced_regions+1 && now.unfenced_bytes==earlier.unfenced_bytes+page &&
              now.protect_failures==earlier.protect_failures && lines==1 &&
              trips_with({"\"target\":\"heap\"","\"address\":\""+hex(refuse_begin+0x10)+"\""}).empty(),
              "a refused region is one unfenced line, tried once, no protection failure, its store untrapped ("+
              std::to_string(refused_attempts)+" attempts, "+std::to_string(lines)+" lines, "+
              std::to_string(now.protect_failures-earlier.protect_failures)+" failures)");
        refuse_begin=reinterpret_cast<std::uintptr_t>(world.country(other)); refuse_end=refuse_begin+page;
        scripts[0]={};
        models[0](world.argument(0,subject),nullptr,nullptr,nullptr);
        check(smt::country_write_watch_totals().protect_failures>now.protect_failures,"a watched country's page that will not protect is a protection failure");
        refuse_begin=refuse_end=0;
        VirtualFree(hole,0,MEM_RELEASE);
    }

    // Outside a window nothing trips, and an allocation is nobody's own.
    const auto settled=smt::country_write_watch_totals();
    void* outside=smt::watch_malloc_entry(64);
    store32(reinterpret_cast<volatile std::uint32_t*>(shared+0x80),1);
    store32(reinterpret_cast<volatile std::uint32_t*>(outside),2);
    const auto later=smt::country_write_watch_totals();
    check(later.heap_trips==settled.heap_trips && later.own_trips==settled.own_trips && later.windows==settled.windows,
          "outside a window the heap is open and nothing is counted");
    smt::watch_free_entry(outside);
    for(void* block:own_made) smt::watch_free_entry(block);
    VirtualFree(shared,0,MEM_RELEASE);

    MH_DisableHook(MH_ALL_HOOKS);
    DeleteFileW(log_path.c_str());
    std::printf("country write watch (heap): %llu regions fenced in %llu us, %llu heap, %llu image and %llu own trips by the watched "
                "thread, %llu by others; every store landed and every region got its protection back\n",
                static_cast<unsigned long long>(after.fenced_regions),static_cast<unsigned long long>(after.fence_microseconds),
                static_cast<unsigned long long>(after.heap_trips),static_cast<unsigned long long>(after.image_trips),
                static_cast<unsigned long long>(after.own_trips),static_cast<unsigned long long>(after.bystander_trips));
    return 0;
}
