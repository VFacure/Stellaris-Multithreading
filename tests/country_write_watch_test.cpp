// Country write watch (Feature2::country_write_watch): the production hooks and exception handler over model
// countries, with the reviewed layout.
//
//   country_write_watch_test <build-id> [reads]
//
// Without `reads` it runs the write-only mode, then itself again with `reads` (a process binds the watch once).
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
//   - the injector's words for a choice give the build's candidate bits, and a wrong word gives nothing.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "country_write_watch.hpp"
#include "smt_api.hpp"
#include "watch_choice.hpp"
#include "weekly_ai.hpp"
#include <intrin.h>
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
    enum Kind { write32, write64, read32, copy, nested, bystander, foreign_fault } kind;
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

int main(int argc,char** argv) {
    check(argc==2 || (argc==3 && !std::strcmp(argv[2],"reads")),"usage: country_write_watch_test <build-id> [reads]");
    const bool reads=argc==3;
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
            {names[0]+L" ,"+names[1],false,0,"a space"}};
        for(const auto& word:words) {
            std::uint32_t parsed=0xdeadu;
            const bool valid=smt::parse_watch_choice(word.text,layout,parsed);
            check(valid==word.valid && parsed==word.choice,std::string("the injector's watch words: ")+word.why);
        }
    }

    // A choice that names no candidate, one beyond the build's list, or an unknown bit binds nothing.
    for(const std::uint32_t bad:{0u,smt::watch_reads,1u<<layout.candidate_count,1u|0x200u})
        check(!smt::configure_country_write_watch(world.image,world.build->image_size,w,layout,bad,log_path.c_str()),"a bad choice is refused");
    check(GetFileAttributesW(log_path.c_str())==INVALID_FILE_ATTRIBUTES,"a refused choice opens no log");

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
    check(trip_lines==now.distinct,"the log holds one trip line per distinct key");

    MH_DisableHook(MH_ALL_HOOKS);
    DeleteFileW(log_path.c_str());
    std::printf("country write watch (%s): %llu calls, %llu windows, %llu trips under %llu keys, %llu by another thread, %llu beside a watched object; "
                "every store landed and every page got its protection back\n",reads?"writes and reads":"writes",static_cast<unsigned long long>(now.calls),
                static_cast<unsigned long long>(now.windows),static_cast<unsigned long long>(now.trips),static_cast<unsigned long long>(now.distinct),
                static_cast<unsigned long long>(now.bystander_trips),static_cast<unsigned long long>(now.neighbour_trips));
    std::fflush(stdout);
    if(reads) return 0;
    // The mode with reads, in a process of its own: the watch is bound once per process.
    char self[MAX_PATH];
    check(GetModuleFileNameA(nullptr,self,MAX_PATH)<MAX_PATH,"find the test's own path");
    std::string command="\""+std::string(self)+"\" "+argv[1]+" reads";
    STARTUPINFOA startup{}; startup.cb=sizeof(startup);
    PROCESS_INFORMATION child{};
    check(CreateProcessA(self,command.data(),nullptr,nullptr,TRUE,0,nullptr,nullptr,&startup,&child),"start the run with reads");
    WaitForSingleObject(child.hProcess,INFINITE);
    DWORD exit_code=1;
    GetExitCodeProcess(child.hProcess,&exit_code);
    CloseHandle(child.hThread); CloseHandle(child.hProcess);
    check(exit_code==0,"the run with reads passes");
    return 0;
}
