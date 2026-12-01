// Ships monthly (Feature2::ships_monthly; ships_monthly.hpp): CGameState::MonthlyUpdate's per-fleet work on the safety
// net, over model fleets and countries with the reviewed 4.6.0 layout.
//
//   ships_monthly_test <build-id>
//
// A fake image places the game-state, multiplayer, country-registry, fleet-registry, null-country and watched globals at
// their reviewed RVAs. Fleets are objects of the reviewed size side by side, so neighbours share their boundary pages,
// with the reviewed vtable, id and owner fields; countries have the reviewed size, vtable and id, and an owner type with
// or without the pair's flag. One fleet has another class, and one id of the array resolves to nothing. Behind the hooks
// stand three models of the engine's routines, in this test's `.engine` section: the update writes two fields of its own
// fleet on different pages; the navy call writes its own fleet, and for some fleets the next fleet too; the growth call
// draws a random number through the hooked generator, writes it into its fleet, and for some fleets writes a country.
// The test model of the loop calls them as the engine's loop does. The test fails unless, over many months:
//   - the first fleet update of a month runs one pass over every CFleet of the array, and none later that month;
//   - every fleet gets each of its calls exactly once a month (the pair only when its owner's type has the flag);
//   - a fleet that writes another fleet or a country is discarded and run serially, its writes land once, and its own
//     fleet holds exactly one month's work (the net put the discarded run's own writes back);
//   - the other class and the unresolved id stay on the engine's path;
//   - the main generator moves by one seed per fleet of the pass plus the draws made on the main thread; every page has
//     its protection back; a multiplayer session runs no pass.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "game_epoch.hpp"
#include "country_safety_net.hpp"
#include "country_rng.hpp"
#include "parallel_guard.hpp"
#include "parallel_pool.hpp"
#include "ships_monthly.hpp"
#include "smt_api.hpp"
#include "split_enablers.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
#define ENGINE __attribute__((section(".engine"),noinline))
constexpr std::size_t page=0x1000, fleets=60, countries=6, odd_fleet=17;
constexpr std::size_t f_update=0x100, f_far=0x1300, f_navy=0x108, f_growth=0x110, f_growth_count=0x118, f_poke=0x120;
constexpr std::size_t c_field=0x2400;

const smt::BuildAdapter* build=nullptr;
unsigned char* image=nullptr;
unsigned char* fleet_block=nullptr;
unsigned char* country_block=nullptr;
std::size_t fleet_size=0, country_size=0;
std::atomic<long> main_draws{0};
std::vector<unsigned char> type_on(0x100,0), type_off(0x100,0);

unsigned char* fleet(std::size_t i) { return fleet_block+i*fleet_size; }
unsigned char* country(std::size_t i) { return country_block+i*country_size; }
template<class T> volatile T& at(unsigned char* p,std::size_t offset) { return *reinterpret_cast<volatile T*>(p+offset); }
std::size_t fleet_index(const void* f) { return (static_cast<const unsigned char*>(f)-fleet_block)/fleet_size; }
bool flagged(std::size_t i) { return i%countries<4; }
bool writes_next(std::size_t i) { return i%7==3; }
bool writes_country(std::size_t i) { return i%11==5; }

ENGINE void model_update(void* f) {
    auto* p=static_cast<unsigned char*>(f);
    at<std::uint64_t>(p,f_update)=at<std::uint64_t>(p,f_update)+1;
    at<std::uint64_t>(p,f_far)=at<std::uint64_t>(p,f_far)+1;
}
ENGINE void model_navy(void* f) {
    auto* p=static_cast<unsigned char*>(f);
    at<std::uint64_t>(p,f_navy)=at<std::uint64_t>(p,f_navy)+1;
    const std::size_t i=fleet_index(f);
    if(i<fleets && writes_next(i)) at<std::uint64_t>(fleet((i+1)%fleets),f_poke)=at<std::uint64_t>(fleet((i+1)%fleets),f_poke)+1;
}
ENGINE void model_growth(void* f) {
    auto* p=static_cast<unsigned char*>(f);
    // A draw with no stream bound is the main generator's: the main thread's, outside the pass's runs.
    if(!smt::bound_random_stream()) main_draws.fetch_add(1);
    const std::uint32_t r=smt::random_generator_entry(nullptr,0);
    at<std::uint64_t>(p,f_growth)=at<std::uint64_t>(p,f_growth)^r;
    at<std::uint64_t>(p,f_growth_count)=at<std::uint64_t>(p,f_growth_count)+1;
    const std::size_t i=fleet_index(f);
    if(i<fleets && writes_country(i)) at<std::uint64_t>(country(i%countries),c_field)=at<std::uint64_t>(country(i%countries),c_field)+1;
}
std::uint32_t model_generator(const void*,std::uint32_t) {
    auto& counter=*reinterpret_cast<std::uint32_t*>(image+0x334de08);
    const std::uint32_t v=smt::random_value(*reinterpret_cast<std::uint32_t*>(image+0x334de0c),counter);
    ++counter;
    return v;
}

void commit(std::uintptr_t rva,std::size_t bytes) {
    const std::uintptr_t low=rva&~(page-1);
    check(VirtualAlloc(image+low,((rva+bytes-low)+page-1)&~(page-1),MEM_COMMIT,PAGE_READWRITE)!=nullptr,"commit a page of the fake image");
}
const IMAGE_SECTION_HEADER* section(const char* name) {
    auto* base=reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(base+reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_SECTION_HEADER* s=IMAGE_FIRST_SECTION(nt);
    for(unsigned i=0;i<nt->FileHeader.NumberOfSections;++i) if(!std::strncmp(reinterpret_cast<const char*>(s[i].Name),name,8)) return &s[i];
    return nullptr;
}
}

int main(int argc,char** argv) {
    check(argc==2,"usage: ships_monthly_test <build-id>");
    build=smt::find_build_id(argv[1]);
    check(build && (build->features2&smt::bit(smt::Feature2::ships_monthly)),"the build offers ships monthly");
    const auto& w=build->weekly_ai; const auto& watch=build->country_write_watch; const auto& s=build->ships_monthly;
    fleet_size=s.fleet_size; country_size=watch.country_size;
    check(f_far+8<=fleet_size && c_field+8<=country_size && s.country_type_offset+8<=country_size,"the reviewed layout fits the models");

    image=static_cast<unsigned char*>(VirtualAlloc(nullptr,build->image_size,MEM_RESERVE,PAGE_NOACCESS));
    check(image!=nullptr,"reserve the fake image");
    for(std::uintptr_t rva:{w.game_state_global_rva,build->multiplayer.global_rva,w.country_registry_global_rva,
                            s.fleet_registry_global_rva,s.null_country_global_rva}) commit(rva,8);
    for(std::size_t g=0;g<watch.global_count;++g) commit(watch.globals[g].rva,watch.globals[g].pointer?8:watch.globals[g].size);
    commit(0x334de08,8);
    *reinterpret_cast<std::uint32_t*>(image+0x334de0c)=0x2468aceu;
    std::vector<unsigned char> state(0x400+w.date_offset,0);
    *reinterpret_cast<unsigned char**>(image+w.game_state_global_rva)=state.data();
    fleet_block=static_cast<unsigned char*>(VirtualAlloc(nullptr,fleets*fleet_size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    country_block=static_cast<unsigned char*>(VirtualAlloc(nullptr,countries*country_size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    check(fleet_block && country_block,"allocate the fleets and countries");
    type_on[s.type_flag_offset]=s.type_flag_mask;
    // Countries and their registry.
    std::vector<unsigned char> country_registry(0x100,0), country_entries(countries*w.registry_entry_stride+0x40,0);
    *reinterpret_cast<unsigned char**>(country_registry.data()+w.registry_entries_offset)=country_entries.data();
    *reinterpret_cast<std::uint32_t*>(country_registry.data()+w.registry_count_offset)=countries;
    *reinterpret_cast<unsigned char**>(image+w.country_registry_global_rva)=country_registry.data();
    for(std::size_t i=0;i<countries;++i) {
        *reinterpret_cast<const unsigned char**>(country(i))=image+watch.country_vtable_rva;
        at<std::uint32_t>(country(i),w.country_id_offset)=0x03000000u|static_cast<std::uint32_t>(i);
        *reinterpret_cast<unsigned char**>(country(i)+s.country_type_offset)=(i<4?type_on:type_off).data();
        *reinterpret_cast<unsigned char**>(country_entries.data()+i*w.registry_entry_stride+w.registry_entry_object_offset)=country(i);
    }
    // Fleets, their registry and the game state's id array (with one id that resolves to nothing).
    std::vector<unsigned char> fleet_registry(0x100,0), fleet_entries((fleets+1)*w.registry_entry_stride+0x40,0);
    *reinterpret_cast<unsigned char**>(fleet_registry.data()+w.registry_entries_offset)=fleet_entries.data();
    *reinterpret_cast<std::uint32_t*>(fleet_registry.data()+w.registry_count_offset)=fleets;
    *reinterpret_cast<unsigned char**>(image+s.fleet_registry_global_rva)=fleet_registry.data();
    static unsigned char other_class[64];
    std::vector<std::uint32_t> ids;
    for(std::size_t i=0;i<fleets;++i) {
        *reinterpret_cast<const unsigned char**>(fleet(i))=i==odd_fleet?other_class:image+s.fleet_vtable_rva;
        at<std::uint32_t>(fleet(i),s.fleet_id_offset)=0x01000000u|static_cast<std::uint32_t>(i);
        at<std::uint32_t>(fleet(i),s.owner_offset)=0x03000000u|static_cast<std::uint32_t>(i%countries);
        *reinterpret_cast<unsigned char**>(fleet_entries.data()+i*w.registry_entry_stride+w.registry_entry_object_offset)=fleet(i);
        ids.push_back(0x01000000u|static_cast<std::uint32_t>(i));
        if(i==30) ids.push_back(0x01000000u|static_cast<std::uint32_t>(fleets+5));
    }
    *reinterpret_cast<const std::uint32_t**>(state.data()+s.fleet_ids_offset)=ids.data();
    *reinterpret_cast<std::int32_t*>(state.data()+s.fleet_count_offset)=static_cast<std::int32_t>(ids.size());

    const IMAGE_SECTION_HEADER* engine=section(".engine");
    check(engine!=nullptr,"the model engine has its own section");
    check(smt::configure_safety_net(reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr))+engine->VirtualAddress,engine->Misc.VirtualSize),
          "the net installs its handler");
    smt::arm_multiplayer_guard(image,build->multiplayer);
    smt::start_parallel_pool(5);
    smt::configure_weekly_ai(image,w);
    smt::original_random_generator=&model_generator;
    smt::original_fleet_update=&model_update;
    smt::original_fleet_navy=&model_navy;
    smt::original_fleet_growth=&model_growth;
    smt::configure_ships_monthly(image,w,watch,s);

    // The engine's loop, as MonthlyUpdate runs it: every id that resolves, its update, then the pair for a flagged owner.
    const auto loop=[&] {
        for(std::uint32_t id:ids) {
            const std::size_t i=id&0xffffffu;
            if(i>=fleets) continue;
            smt::fleet_update_entry(fleet(i));
            if(flagged(i)) { smt::fleet_navy_entry(fleet(i)); smt::fleet_growth_entry(fleet(i)); }
        }
    };
    std::size_t pass_fleets=fleets-1;
    std::uint64_t own_steps=0;
    for(std::int32_t month=1;month<=24;++month) {
        *reinterpret_cast<std::int32_t*>(state.data()+w.date_offset)=w.date_epoch+month*30*w.hours_per_day;
        const std::uint32_t counter_before=*reinterpret_cast<std::uint32_t*>(image+0x334de08);
        main_draws.store(0);
        const smt::ShipsMonthlyCounts before=smt::ships_monthly_counts();
        loop();
        const smt::ShipsMonthlyCounts after=smt::ships_monthly_counts();
        check(after.net.passes==before.net.passes+1 && after.fleets-before.fleets==pass_fleets,"one pass over every CFleet of the array");
        std::size_t violators=0;
        for(std::size_t i=0;i<fleets;++i) {
            if(i==odd_fleet) continue;
            violators+=flagged(i) && (writes_next(i) || writes_country(i));
        }
        check(after.net.violations-before.net.violations==violators,"exactly the fleets that write another fleet or a country are discarded");
        check(after.net.own_steps>before.net.own_steps,"own writes are stepped");
        own_steps=after.net.own_steps;
        for(std::size_t i=0;i<fleets;++i) {
            check(at<std::uint64_t>(fleet(i),f_update)==static_cast<std::uint64_t>(month) &&
                  at<std::uint64_t>(fleet(i),f_far)==static_cast<std::uint64_t>(month),"each fleet is updated once a month");
            const std::uint64_t pair=flagged(i)?static_cast<std::uint64_t>(month):0;
            check(at<std::uint64_t>(fleet(i),f_navy)==pair && at<std::uint64_t>(fleet(i),f_growth_count)==pair,
                  "the pair runs once a month for a flagged owner, never otherwise");
            const std::size_t previous=(i+fleets-1)%fleets;
            const std::uint64_t pokes=flagged(previous) && writes_next(previous)?static_cast<std::uint64_t>(month):0;
            check(at<std::uint64_t>(fleet(i),f_poke)==pokes,"a write into another fleet lands once, from the serial run");
        }
        for(std::size_t c=0;c<countries;++c) {
            std::uint64_t writes=0;
            for(std::size_t i=0;i<fleets;++i) writes+=flagged(i) && writes_country(i) && i%countries==c;
            check(at<std::uint64_t>(country(c),c_field)==writes*static_cast<std::uint64_t>(month),"a write into a country lands once");
        }
        check(*reinterpret_cast<std::uint32_t*>(image+0x334de08)==counter_before+pass_fleets+static_cast<std::uint32_t>(main_draws.load()),
              "the main generator moves by one seed per fleet of the pass and the main thread's own draws");
        MEMORY_BASIC_INFORMATION info{};
        for(std::size_t b=0;b<fleets*fleet_size;b+=page)
            check(VirtualQuery(fleet_block+b,&info,sizeof(info)) && (info.Protect&0xff)==PAGE_READWRITE,"every fleet page has its protection back");
        // Later in the month: no second pass.
        smt::fleet_update_entry(fleet(0));
        check(smt::ships_monthly_counts().net.passes==after.net.passes,"no second pass on the same day");
        at<std::uint64_t>(fleet(0),f_update)=at<std::uint64_t>(fleet(0),f_update)-1;
        at<std::uint64_t>(fleet(0),f_far)=at<std::uint64_t>(fleet(0),f_far)-1;
    }
    // an earlier change: a load in the middle of a month's day. The old game's pass ran every fleet ahead, but only three called in
    // before the load. The new game, on the same day count with its fleets at the same addresses, must update each fleet
    // once, and not take the old game's pass as its own.
    {
        *reinterpret_cast<std::int32_t*>(state.data()+w.date_offset)=w.date_epoch+25*30*w.hours_per_day;
        // The case leaves the month counts as it found them, for the checks after it.
        std::vector<std::uint64_t> pre_update(fleets), pre_far(fleets);
        for(std::size_t i=0;i<fleets;++i) { pre_update[i]=at<std::uint64_t>(fleet(i),f_update); pre_far[i]=at<std::uint64_t>(fleet(i),f_far); }
        for(std::size_t i=0;i<3;++i) smt::fleet_update_entry(fleet(i));
        smt::note_game_replaced();
        std::vector<std::uint64_t> was(fleets);
        for(std::size_t i=0;i<fleets;++i) was[i]=at<std::uint64_t>(fleet(i),f_update);
        const std::uint64_t passes_before=smt::ships_monthly_counts().net.passes;
        loop();
        check(smt::ships_monthly_counts().net.passes==passes_before+1,"after a load the same day runs a new pass");
        for(std::size_t i=0;i<fleets;++i)
            check(at<std::uint64_t>(fleet(i),f_update)==was[i]+1,"after a load each fleet is updated once in the new game");
        for(std::size_t i=0;i<fleets;++i) { at<std::uint64_t>(fleet(i),f_update)=pre_update[i]; at<std::uint64_t>(fleet(i),f_far)=pre_far[i]; }
    }
    // Multiplayer: no pass.
    std::vector<unsigned char> session(build->multiplayer.flag_offset+0x10,0);
    session[build->multiplayer.flag_offset]=1;
    *reinterpret_cast<unsigned char**>(image+build->multiplayer.global_rva)=session.data();
    *reinterpret_cast<std::int32_t*>(state.data()+w.date_offset)=w.date_epoch+900*w.hours_per_day;
    const std::uint64_t passes=smt::ships_monthly_counts().net.passes;
    loop();
    check(smt::ships_monthly_counts().net.passes==passes,"a multiplayer session runs no pass");
    check(at<std::uint64_t>(fleet(1),f_update)==25,"in multiplayer every fleet is updated on the engine's path");
    std::printf("ships monthly: %llu passes, %llu fleets, %llu own steps, %llu discarded\n",static_cast<unsigned long long>(passes),
                static_cast<unsigned long long>(smt::ships_monthly_counts().fleets),static_cast<unsigned long long>(own_steps),
                static_cast<unsigned long long>(smt::ships_monthly_counts().net.violations));
    return 0;
}
