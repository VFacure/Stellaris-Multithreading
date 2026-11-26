// Weekly jobs (feature weekly_jobs): the filter in front of the engine's daily job pass.
//
//   weekly_jobs_test <build-id> <weekly_jobs.bin>
//
// The fixture is the engine's daily job pass followed by its host resolver. A fake image places them at their own
// RVAs, so their RIP-relative globals land on the fake image's globals, next to the game-state, country, colony, host
// and multiplayer globals at their reviewed RVAs. The job driver the pass calls is a recording stub.
// 1. Host resolver: colony_host() against the engine's resolver, run unmodified, for every live handle of the fake
//    galaxy and for stale, out-of-range and odd-typed handles. Where colony_host() resolves, both agree; where it does
//    not, the engine returns its placeholder.
// 2. Behaviour over three weeks: daily_jobs_entry() is called as the engine's daily tick calls the pass, with the
//    engine's own pass behind it. Each day the driver must receive exactly the colonies whose owner is human, at war,
//    on its weekday, or unresolvable, in the manager's order; on a day nothing is held it receives the manager's own
//    list. The run flag reaches the pass whole.
// 3. Refusals: unarmed, multiplayer, an empty list and a mismatched run flag all leave the pass as the engine had it.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "parallel_guard.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include "weekly_jobs.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
constexpr std::size_t page=0x1000;
unsigned char* base=nullptr;
void commit(std::uintptr_t rva,std::size_t bytes,DWORD protect=PAGE_READWRITE) {
    const std::uintptr_t low=rva&~(page-1);
    check(VirtualAlloc(base+low,((rva+bytes-low)+page-1)&~(page-1),MEM_COMMIT,protect)!=nullptr,"commit a fake-image page");
}
template<class T> void put(unsigned char* at,T value) { std::memcpy(at,&value,sizeof value); }
template<class T> T get(const unsigned char* at) { T value; std::memcpy(&value,at,sizeof value); return value; }

// One engine registry: a header with the entry array and count, entries of `stride` bytes holding the object.
struct Registry {
    std::vector<unsigned char> header=std::vector<unsigned char>(0x40);
    std::vector<unsigned char> entries;
    void build(const smt::WeeklyAiLayout& w,std::uint32_t count,std::uint32_t spare) {
        entries.assign((count+spare)*w.registry_entry_stride,0);
        put(header.data()+w.registry_entries_offset,entries.data());
        put(header.data()+w.registry_count_offset,count);
    }
    void place(const smt::WeeklyAiLayout& w,std::uint32_t index,unsigned char* object) {
        put(entries.data()+index*w.registry_entry_stride+w.registry_entry_object_offset,object);
    }
};

// Owner getters behind the host interfaces' owner slot: one returns its own field, the other fills the scratch id.
const std::uint32_t* owner_from_field(const unsigned char* self,std::uint32_t*) {
    return reinterpret_cast<const std::uint32_t*>(self+8);
}
const std::uint32_t* owner_into_scratch(const unsigned char* self,std::uint32_t* scratch) {
    *scratch=get<std::uint32_t>(self+8);
    return scratch;
}
const std::uint32_t* owner_none(const unsigned char*,std::uint32_t*) { return nullptr; }

// The recording job driver: what the engine's pass handed it, and how often.
struct Call { const void* date; const std::uint32_t* begin; std::vector<std::uint32_t> ids; };
std::vector<Call> calls;
void recording_driver(const void* date,const std::uint32_t* const* range) {
    calls.push_back({date,range[0],std::vector<std::uint32_t>(range[0],range[1])});
}

std::uint32_t generation(std::uint32_t index,std::uint32_t salt) { return index|(((index*5u+salt)&0x7fu)<<24); }
}

int main(int argc,char** argv) {
    check(argc==3,"usage: weekly_jobs_test <build-id> <weekly_jobs.bin>");
    const smt::BuildAdapter* build=smt::find_build_id(argv[1]);
    check(build!=nullptr,"known build id");
    const auto& w=build->weekly_ai;
    const auto& j=build->weekly_jobs;
    check((build->features&smt::weekly_jobs)!=0 && j.daily_jobs.size && j.host_resolver.size,"build offers weekly_jobs");
    std::ifstream file(argv[2],std::ios::binary);
    std::vector<unsigned char> code((std::istreambuf_iterator<char>(file)),std::istreambuf_iterator<char>());
    check(code.size()==j.daily_jobs.size+j.host_resolver.size &&
          smt::routine_matches(j.daily_jobs,code.data(),j.daily_jobs.size) &&
          smt::routine_matches(j.host_resolver,code.data()+j.daily_jobs.size,j.host_resolver.size),
          "fixture is this build's reviewed daily job pass and host resolver");

    // The fake image: globals and the two engine routines at their own RVAs, the driver stub at the driver's RVA.
    std::uintptr_t top=0;
    for(std::uintptr_t r:{w.game_state_global_rva,w.country_registry_global_rva,j.colony_registry_global_rva,
                          j.hosts[0].registry_global_rva,j.hosts[1].registry_global_rva,build->multiplayer.global_rva})
        top=r>top?r:top;
    base=static_cast<unsigned char*>(VirtualAlloc(nullptr,top+2*page,MEM_RESERVE,PAGE_NOACCESS));
    check(base!=nullptr,"reserve the fake image");
    for(std::uintptr_t r:{w.game_state_global_rva,w.country_registry_global_rva,j.colony_registry_global_rva,
                          j.hosts[0].registry_global_rva,j.hosts[1].registry_global_rva,build->multiplayer.global_rva})
        commit(r,8);
    commit(j.daily_jobs.rva,j.daily_jobs.size,PAGE_EXECUTE_READWRITE);
    commit(j.host_resolver.rva,j.host_resolver.size,PAGE_EXECUTE_READWRITE);
    commit(j.job_driver.rva,16,PAGE_EXECUTE_READWRITE);
    std::memcpy(base+j.daily_jobs.rva,code.data(),j.daily_jobs.size);
    std::memcpy(base+j.host_resolver.rva,code.data()+j.daily_jobs.size,j.host_resolver.size);
    {
        // mov rax, imm64; jmp rax -> recording_driver
        unsigned char* stub=base+j.job_driver.rva;
        stub[0]=0x48; stub[1]=0xb8; put(stub+2,reinterpret_cast<const void*>(&recording_driver)); stub[10]=0xff; stub[11]=0xe0;
    }
    FlushInstructionCache(GetCurrentProcess(),base,top+2*page);
    using Resolver=const unsigned char*(*)(std::uint64_t handle);
    const auto engine_resolver=reinterpret_cast<Resolver>(base+j.host_resolver.rva);
    smt::original_daily_jobs=reinterpret_cast<smt::DailyJobs>(base+j.daily_jobs.rva);

    // The pass's run flag and the resolver's placeholder globals, decoded from the routines' own displacements (the
    // instruction offsets are this build's, held by the fixture hash; the opcode check guards them).
    auto rip_target=[&](const smt::Routine& r,std::size_t instruction,std::size_t displacement,std::size_t length) {
        return r.rva+instruction+length+static_cast<std::int64_t>(get<std::int32_t>(base+r.rva+instruction+displacement));
    };
    const auto rip_load=[&](std::size_t offset){ return (get<std::uint32_t>(base+j.host_resolver.rva+offset)&0xffffffu)==0x058b48u; };
    check(base[j.daily_jobs.rva+0x0f]==0x3a && base[j.daily_jobs.rva+0x10]==0x15 && rip_load(0x4e) && rip_load(0x99),
          "the run-flag compare and the placeholder loads are where this build has them");
    const std::uintptr_t run_flag=rip_target(j.daily_jobs,0x0f,2,6);                   // cmp dl, byte ptr [rip+...]
    const std::uintptr_t placeholder_other=rip_target(j.host_resolver,0x4e,3,7);       // mov rax, qword ptr [rip+...]
    const std::uintptr_t placeholder_zero=rip_target(j.host_resolver,0x99,3,7);
    commit(run_flag,1);
    commit(placeholder_other,8);
    commit(placeholder_zero,8);
    base[run_flag]=1;
    std::vector<unsigned char> placeholder(0x200);
    put(base+placeholder_other,placeholder.data());
    put(base+placeholder_zero,placeholder.data());
    put<const void*>(base+build->multiplayer.global_rva,nullptr);   // single-player

    // Game state and countries: 12 countries, 0 and 5 human, 3 AI at war.
    std::vector<unsigned char> state(w.date_offset+8);
    put(base+w.game_state_global_rva,state.data());
    auto set_day=[&](std::int32_t day){ put(state.data()+w.date_offset,static_cast<std::int32_t>(w.date_epoch+day*w.hours_per_day)); };
    constexpr std::uint32_t country_count=12;
    std::vector<std::vector<unsigned char>> countries(country_count,std::vector<unsigned char>(0x3800));
    Registry country_registry;
    country_registry.build(w,country_count,4);
    for(std::uint32_t i=0;i<country_count;++i) {
        put(countries[i].data()+w.country_id_offset,generation(i,3));
        country_registry.place(w,i,countries[i].data());
    }
    put<std::int32_t>(countries[0].data()+w.human_players_offset,1);
    put<std::int32_t>(countries[5].data()+w.human_players_offset,1);
    put<std::int32_t>(countries[3].data()+w.at_war_offset,2);
    put(base+w.country_registry_global_rva,country_registry.header.data());

    // Hosts: type 0 objects in hosts[0], every other type in hosts[1]. Each interface's vtable has the owner slot.
    const void* vtable_field[32]{}; const void* vtable_scratch[32]{}; const void* vtable_none[32]{};
    const std::size_t slot=j.owner_slot_offset/8;
    vtable_field[slot]=reinterpret_cast<const void*>(&owner_from_field);
    vtable_scratch[slot]=reinterpret_cast<const void*>(&owner_into_scratch);
    vtable_none[slot]=reinterpret_cast<const void*>(&owner_none);
    constexpr std::uint32_t host_count=40;
    std::vector<std::vector<unsigned char>> host_objects[2];
    Registry host_registry[2];
    for(int t=0;t<2;++t) {
        host_objects[t].assign(host_count,std::vector<unsigned char>(0x100));
        host_registry[t].build(w,host_count,4);
        put(base+j.hosts[t].registry_global_rva,host_registry[t].header.data());
    }
    // A host of type t, index i, owned by `owner` (a country id), with one of the three getters.
    auto make_host=[&](int t,std::uint32_t i,std::uint32_t owner,const void* const* vtable) {
        auto* object=host_objects[t][i].data();
        const std::uint32_t id=generation(i,static_cast<std::uint32_t>(t)*11+1);
        put(object+j.hosts[t].id_offset,id);
        put(object+j.hosts[t].interface_offset,vtable);
        put(object+j.hosts[t].interface_offset+8,owner);
        put<std::uint32_t>(object+8,0xdeadbeefu);            // not the owner: a getter given the object reads this
        host_registry[t].place(w,i,object);
        return id;
    };

    // Colonies: id at colony_id_offset, host handle at colony_host_offset (id | signed type byte << 32).
    constexpr std::uint32_t colony_count=36;
    std::vector<std::vector<unsigned char>> colonies(colony_count+1,std::vector<unsigned char>(j.colony_host_offset+16));
    Registry colony_registry;
    colony_registry.build(w,colony_count,4);
    put(base+j.colony_registry_global_rva,colony_registry.header.data());
    std::vector<std::uint32_t> list;                         // the manager's colony list, in its order
    std::vector<int> owner_of;                               // country index, or -1 when the owner cannot be resolved
    auto handle=[](std::uint32_t id,std::int8_t type){ return static_cast<std::uint64_t>(id)|(static_cast<std::uint64_t>(static_cast<std::uint8_t>(type))<<32); };
    for(std::uint32_t i=0;i<colony_count;++i) {
        const std::uint32_t id=generation(i,7);
        put(colonies[i].data()+j.colony_id_offset,id);
        colony_registry.place(w,i,colonies[i].data());
        const std::uint32_t country=i%country_count;
        const std::uint32_t owner=generation(country,3);
        const std::int8_t types[]={0,1,2,0x7f,-2};
        const std::int8_t type=types[i%5];
        const int table=type==0?0:1;
        const std::uint32_t host=make_host(table,i,owner,i%2?vtable_scratch:vtable_field);
        put(colonies[i].data()+j.colony_host_offset,handle(host,type));
        list.push_back(id);
        owner_of.push_back(static_cast<int>(country));
    }
    // Colonies whose owner cannot be resolved, each by a different broken link. All must always reach the driver.
    auto broken=[&](std::uint32_t i,std::uint64_t host_handle){ put(colonies[i].data()+j.colony_host_offset,host_handle); owner_of[i]=-1; };
    // Type -1 with an id that hosts[1] would resolve to an AI owner: the engine stops here, so must the gate.
    broken(1,handle(get<std::uint32_t>(host_objects[1][1].data()+j.hosts[1].id_offset),-1));
    broken(2,handle(generation(2,1)^0x01000000u,0));                                // stale host id
    broken(4,handle(host_count+1,1));                                               // host index past the count
    put<const void*>(host_objects[1][7].data()+j.hosts[1].interface_offset,vtable_none); owner_of[7]=-1;  // getter gives nothing
    put<std::uint32_t>(host_objects[0][10].data()+j.hosts[0].interface_offset+8,generation(country_count+2,3)); owner_of[10]=-1; // unknown owner
    list.push_back(generation(colony_count+40,7)); owner_of.push_back(-1);           // colony id the registry does not hold
    // A live AI colony in a spare entry past the colony registry's count: only the bound keeps the gate from it.
    {
        const std::uint32_t index=colony_count+2, id=index;
        auto* spare=colonies[colony_count].data();
        put(spare+j.colony_id_offset,id);
        colony_registry.place(w,index,spare);
        put(spare+j.colony_host_offset,get<std::uint64_t>(colonies[9].data()+j.colony_host_offset));
        list.push_back(id); owner_of.push_back(-1);
    }
    std::vector<unsigned char> manager(0x40);
    put(manager.data()+j.manager_ids_offset,list.data());
    put(manager.data()+j.manager_count_offset,static_cast<std::int32_t>(list.size()));
    const std::int32_t date_token=0;

    // 1. Host resolver, ours against the engine's.
    int resolved=0, placeholders=0;
    std::vector<std::uint64_t> handles;
    for(std::uint32_t i=0;i<colony_count;++i) if(i!=1) handles.push_back(get<std::uint64_t>(colonies[i].data()+j.colony_host_offset));
    for(int t=0;t<2;++t) for(std::uint32_t i=0;i<host_count;i+=3) {
        const std::uint32_t id=get<std::uint32_t>(host_objects[t][i].data()+j.hosts[t].id_offset);
        for(std::int8_t type:{0,1,5,-2,0x40}) handles.push_back(handle(id,type));
        handles.push_back(handle(id^0x02000000u,t==0?0:1));
        handles.push_back(handle(i+host_count+3,t==0?0:1));
    }
    for(std::uint64_t h:handles) {
        const unsigned char* mine=smt::colony_host(base,w,j,h);
        const unsigned char* engine=engine_resolver(h);
        const int table=static_cast<std::int8_t>(h>>32)==0?0:1;
        if(mine) { check(engine==mine,"colony_host agrees with the engine's resolver"); ++resolved; }
        else { check(engine==placeholder.data()+j.hosts[table].interface_offset,"where colony_host declines, the engine falls back to its placeholder"); ++placeholders; }
    }
    check(smt::colony_host(base,w,j,handle(1,-1))==nullptr,"an invalid handle (type -1) is never resolved");

    // 3a. Unarmed: the pass gets the manager as the engine gave it.
    auto run=[&](std::uintptr_t flag){ calls.clear(); smt::daily_jobs_entry(manager.data(),flag,const_cast<std::int32_t*>(&date_token)); };
    set_day(2300*360+3);
    run(1);
    check(calls.size()==1 && calls[0].begin==list.data() && calls[0].ids==list && calls[0].date==&date_token,"unarmed: the manager's own list");

    smt::arm_multiplayer_guard(base,build->multiplayer);
    smt::configure_weekly_ai(base,w);
    smt::configure_weekly_jobs(base,w,j);
    check(smt::parallel_work_allowed(),"guard reads single-player");

    // 2. Three weeks.
    const std::int32_t first_day=2300*360+3;
    std::uint64_t expected_held=0;
    int ai_runs[country_count]{}, human_or_war_runs=0, unresolved_runs=0, own_list_days=0;
    for(int d=0;d<21;++d) {
        const std::int32_t day=first_day+d;
        set_day(day);
        std::vector<std::uint32_t> expected;
        for(std::size_t i=0;i<list.size();++i) {
            const int c=owner_of[i];
            const bool keep=c<0 || c==0 || c==5 || c==3 || (generation(static_cast<std::uint32_t>(c),3)&0xffffffu)%7==static_cast<std::uint32_t>(day)%7;
            if(keep) expected.push_back(list[i]); else ++expected_held;
            if(keep && c<0) ++unresolved_runs;
            else if(keep && (c==0 || c==5 || c==3)) ++human_or_war_runs;
            else if(keep) ++ai_runs[c];
        }
        run(1);
        check(calls.size()==1,"the engine's pass called the driver once");
        check(calls[0].ids==expected,"the driver got exactly the human, at-war, on-weekday and unresolvable colonies, in order");
        check(calls[0].date==&date_token,"the date reaches the driver");
        if(expected.size()==list.size()) { check(calls[0].begin==list.data(),"nothing held: the manager's own list"); ++own_list_days; }
        else check(calls[0].begin!=list.data(),"something held: a filtered list");
    }
    for(std::uint32_t c=0;c<country_count;++c) if(c!=0 && c!=5 && c!=3) {
        const int colonies_of=static_cast<int>(std::count(owner_of.begin(),owner_of.end(),static_cast<int>(c)));
        check(ai_runs[c]==3*colonies_of,"each AI colony reassigned once a week, three weeks");
    }
    const auto daily_owners=std::count_if(owner_of.begin(),owner_of.end(),[](int c){ return c==0 || c==5 || c==3; });
    check(human_or_war_runs==21*static_cast<int>(daily_owners),"every human and at-war colony reassigned every day");
    check(smt::weekly_jobs_held()==expected_held && expected_held>0,"held counter matches");

    // 3b. Refusals and pass-through.
    const std::int32_t held_day=[&]{ for(std::int32_t d=first_day;;++d) if((generation(1,3)&0xffffffu)%7!=static_cast<std::uint32_t>(d)%7) return d; }();
    set_day(held_day);
    run(1);
    check(calls.size()==1 && calls[0].ids.size()<list.size(),"single-player: something is held today");
    std::vector<unsigned char> session(0x200);
    session[build->multiplayer.flag_offset]=1;
    put<const void*>(base+build->multiplayer.global_rva,session.data());
    run(1);
    check(calls.size()==1 && calls[0].begin==list.data() && calls[0].ids==list,"multiplayer: the manager's own list");
    put<const void*>(base+build->multiplayer.global_rva,nullptr);
    run(0);
    check(calls.empty(),"a run flag the pass does not accept still stops it");
    run(0x1234500000001ull);
    check(calls.size()==1 && calls[0].ids.size()<list.size(),"the flag register reaches the pass whole");
    const std::int32_t none=0;
    put(manager.data()+j.manager_count_offset,none);
    run(1);
    check(calls.size()==1 && calls[0].ids.empty(),"an empty list goes through unchanged");

    std::printf("weekly_jobs: %d host handles agree with the engine's resolver (%d resolved, %d placeholders); 21 days x %zu colonies "
                "(%d unresolvable kept every day): human and at-war colonies daily, AI colonies weekly, %llu held, %d days on the "
                "manager's own list; unarmed, multiplayer, run flag and empty list pass through\n",
                resolved+placeholders,resolved,placeholders,list.size(),unresolved_runs/21,
                static_cast<unsigned long long>(expected_held),own_list_days);
    return 0;
}
