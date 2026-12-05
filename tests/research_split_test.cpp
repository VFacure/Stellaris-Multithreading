// Research split (Feature2::research_split): the day's research modifiers computed ahead on the safety net, over a
// model galaxy with the reviewed 4.6.0 layout.
//
//   research_split_test <build-id>
//
// A fake image places the game-state, multiplayer and country-registry globals and the watched globals at their
// reviewed RVAs. Countries are objects of the reviewed size side by side, registered under ids whose low 24 bits are
// their registry index, with the reviewed id, human, war and vtable fields and an embedded research status pointing
// back at its country. Behind the hooks stand two models of the engine, both in this test's `.engine` section so that
// the net treats them as engine code: the modifier routine (it stores the status's "true" value for the category,
// which the test changes every day) and the research daily update (it asks the modifier hook for the three categories,
// as the engine's does, and only on the reviewed research day: day `research_day` of every `month_days`-day month).
// Some AI countries are "lazy": their modifier writes a cache field into their own country, which the fence forbids.
// research_cadence is on, as in a release install. The test fails unless, over two months of days:
//   - a day the engine computes no research runs no pass and asks the modifier nothing;
//   - the first daily update of the research day runs one pass, and later ones that day run none;
//   - every value the daily update gets equals the engine's for that day;
//   - every AI country is computed ahead on a worker, once per category, whether research_cadence's weekday gate holds
//     it or not (what it kept is a month old by then), and its daily update then asks the engine nothing;
//   - a lazy country is discarded, computed once on the calling thread after the pass, and its cache write lands once;
//   - human countries are never computed ahead: the engine is asked from their own daily update;
//   - a value of yesterday is never served today, a tooltip always reaches the engine, and a multiplayer session runs
//     no pass at all.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "game_epoch.hpp"
#include "country_safety_net.hpp"
#include "parallel_guard.hpp"
#include "parallel_pool.hpp"
#include "research_cadence.hpp"
#include "research_split.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
constexpr std::size_t page=0x1000, truth_offset=0x100, lazy_offset=0x3000, cache_offset=0x3008, countries=24;
constexpr std::uint32_t categories=3;
#define ENGINE __attribute__((section(".engine"),noinline))

const smt::BuildAdapter* build=nullptr;
unsigned char* image=nullptr;
unsigned char* array=nullptr;              // the countries
std::size_t stride=0;
// Bookkeeping the models write: pages of their own, never fenced.
struct Calls { std::uint32_t engine[countries][categories]; std::uint32_t on_main[countries][categories]; std::int64_t got[countries][categories]; };
Calls* calls=nullptr;
DWORD main_thread=0;

unsigned char* country(std::size_t i) { return array+i*stride; }
unsigned char* status(std::size_t i) { return country(i)+build->research_cadence.status_offset; }
template<class T> volatile T& field(std::size_t i,std::size_t offset) { return *reinterpret_cast<volatile T*>(country(i)+offset); }
std::size_t index_of(const void* s) { return (static_cast<const unsigned char*>(s)-build->research_cadence.status_offset-array)/stride; }

ENGINE std::int64_t* model_modifier(void* s,std::int64_t* out,std::uint8_t category,void*) {
    const std::size_t i=index_of(s);
    if(category<categories) {
        auto& engine_count=*reinterpret_cast<volatile std::uint32_t*>(&calls->engine[i][category]);
        engine_count=engine_count+1;
        if(GetCurrentThreadId()==main_thread) {
            auto& main_count=*reinterpret_cast<volatile std::uint32_t*>(&calls->on_main[i][category]);
            main_count=main_count+1;
        }
    }
    // A lazy country keeps a cache in its own object: a write the fence forbids.
    if(*reinterpret_cast<volatile std::uint32_t*>(country(i)+lazy_offset)) {
        auto& cache=*reinterpret_cast<volatile std::uint64_t*>(country(i)+cache_offset);
        cache=cache+1;
    }
    *out=category<categories?*reinterpret_cast<volatile std::int64_t*>(static_cast<unsigned char*>(s)+truth_offset+8*category):0;
    return out;
}
// The engine's research day (ResearchCadenceLayout::month_days and research_day), and the model's date.
std::uint32_t month_days=0, research_day=0;
std::int32_t model_today=-1;
ENGINE std::uintptr_t model_daily(void* s,void*,void*,void*) {
    // Like the engine, the update computes research on the research day only.
    if(model_today<0 || static_cast<std::uint32_t>(model_today)%month_days!=research_day) return 0;
    const std::size_t i=index_of(s);
    for(std::uint8_t c=0;c<categories;++c) {
        std::int64_t out=-1;
        smt::research_modifier_entry(s,&out,c,nullptr);
        calls->got[i][c]=out;
    }
    return 0;
}

std::int64_t truth(std::size_t i,std::uint32_t c,std::int32_t day) { return 100000+static_cast<std::int64_t>(i)*1000+c*100+day; }
void commit(std::uintptr_t rva,std::size_t bytes) {
    const std::uintptr_t low=rva&~(page-1);
    check(VirtualAlloc(image+low,((rva+bytes-low)+page-1)&~(page-1),MEM_COMMIT,PAGE_READWRITE)!=nullptr,"commit a global's page");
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
    check(argc==2,"usage: research_split_test <build-id>");
    build=smt::find_build_id(argv[1]);
    check(build && (build->features2&smt::bit(smt::Feature2::research_split)) && (build->features&smt::research_cadence),
          "the build offers the research split and research cadence");
    const auto& w=build->weekly_ai; const auto& r=build->research_cadence; const auto& watch=build->country_write_watch;
    stride=watch.country_size;
    check(r.status_offset+truth_offset+8*categories<stride && cache_offset+8<=stride && w.at_war_offset+4<=stride,
          "the reviewed layout fits the model country");
    main_thread=GetCurrentThreadId();

    image=static_cast<unsigned char*>(VirtualAlloc(nullptr,build->image_size,MEM_RESERVE,PAGE_NOACCESS));
    check(image!=nullptr,"reserve the fake image");
    commit(w.game_state_global_rva,8);
    commit(build->multiplayer.global_rva,8);
    commit(w.country_registry_global_rva,8);
    for(std::size_t g=0;g<watch.global_count;++g) commit(watch.globals[g].rva,watch.globals[g].pointer?8:watch.globals[g].size);
    std::vector<unsigned char> state(w.date_offset+0x100,0);
    *reinterpret_cast<unsigned char**>(image+w.game_state_global_rva)=state.data();
    array=static_cast<unsigned char*>(VirtualAlloc(nullptr,countries*stride,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    calls=static_cast<Calls*>(VirtualAlloc(nullptr,sizeof(Calls),MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
    check(array && calls,"allocate the model galaxy");
    // The registry: entries whose index is the low 24 bits of the id.
    std::vector<unsigned char> registry(0x100,0), entries(countries*w.registry_entry_stride+0x40,0);
    *reinterpret_cast<unsigned char**>(registry.data()+w.registry_entries_offset)=entries.data();
    *reinterpret_cast<std::uint32_t*>(registry.data()+w.registry_count_offset)=countries;
    *reinterpret_cast<unsigned char**>(image+w.country_registry_global_rva)=registry.data();
    // Countries: 0 and 1 human, 2 and 3 at war, 5 and 9 lazy, the rest AI at peace.
    for(std::size_t i=0;i<countries;++i) {
        *reinterpret_cast<const unsigned char**>(country(i))=image+watch.country_vtable_rva;
        field<std::uint32_t>(i,w.country_id_offset)=0x02000000u|static_cast<std::uint32_t>(i);
        field<std::int32_t>(i,w.human_players_offset)=i<2?1:0;
        field<std::int32_t>(i,w.at_war_offset)=(i==2 || i==3)?1:0;
        field<std::uint32_t>(i,lazy_offset)=(i==5 || i==9)?1:0;
        *reinterpret_cast<unsigned char**>(status(i)+r.owner_offset)=country(i);
        *reinterpret_cast<unsigned char**>(entries.data()+i*w.registry_entry_stride+w.registry_entry_object_offset)=country(i);
    }
    month_days=r.month_days;
    research_day=r.research_day;
    check(month_days==30 && research_day==1,"the reviewed research day: day 1 of every 30-day month");
    const auto set_day=[&](std::int32_t day) {
        *reinterpret_cast<std::int32_t*>(state.data()+w.date_offset)=w.date_epoch+day*w.hours_per_day;
        model_today=day;
        for(std::size_t i=0;i<countries;++i) for(std::uint32_t c=0;c<categories;++c)
            *reinterpret_cast<std::int64_t*>(status(i)+truth_offset+8*c)=truth(i,c,day);
    };

    const IMAGE_SECTION_HEADER* engine=section(".engine");
    check(engine!=nullptr,"the model engine has its own section");
    check(smt::configure_safety_net(reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr))+engine->VirtualAddress,engine->Misc.VirtualSize),
          "the net installs its handler");
    smt::arm_multiplayer_guard(image,build->multiplayer);
    smt::start_parallel_pool(5);
    smt::configure_weekly_ai(image,w);
    smt::original_research_modifier=&model_modifier;
    smt::original_research_daily=&model_daily;
    smt::configure_research_cadence(image,w,r,true,&smt::research_split_value);
    smt::configure_research_split(image,w,r,watch);

    std::uint64_t ahead_total=0, research_days=0;
    std::int32_t last_research_day=-1;
    // Days 100 to 151, research days 121 and 151. The loop ends on a research day: asking afterwards for an earlier day's
    // values would read as a loaded save (game_epoch.hpp), and nothing would be served, rightly.
    for(std::int32_t day=100;day<=151;++day) {
        set_day(day);
        std::memset(calls,0,sizeof(Calls));
        const bool researching=static_cast<std::uint32_t>(day)%month_days==research_day;
        const std::uint64_t cache_before[2]={field<std::uint64_t>(5,cache_offset),field<std::uint64_t>(9,cache_offset)};
        // The countries research_cadence's weekday gate holds today: no longer left out of the pass.
        bool held[countries];
        for(std::size_t i=0;i<countries;++i) held[i]=smt::ai_cadence_skip(country(i));
        const smt::SafetyNetStats before=smt::research_split_counts();
        const std::uint64_t served_before=smt::research_split_served();
        // The engine's country loop: each country's daily update, in order.
        for(std::size_t i=0;i<countries;++i) smt::research_daily_entry(status(i),nullptr,nullptr,nullptr);
        const smt::SafetyNetStats after=smt::research_split_counts();
        if(!researching) {
            check(after.passes==before.passes,"no pass on a day the engine computes no research");
            for(std::size_t i=0;i<countries;++i) for(std::uint32_t c=0;c<categories;++c)
                check(calls->engine[i][c]==0,"a day without research asks the modifier nothing");
            continue;
        }
        ++research_days;
        last_research_day=day;
        check(after.passes==before.passes+1,"the first daily update of the research day runs one pass, and later ones none");
        std::size_t held_ahead=0;
        for(std::size_t i=0;i<countries;++i) {
            const bool ahead=i>=2;   // every AI empire: at war or at peace, on its weekday or not
            const bool lazy=i==5 || i==9;
            for(std::uint32_t c=0;c<categories;++c) {
                check(calls->got[i][c]==truth(i,c,day),"every empire gets the research day's value");
                if(ahead && !lazy) check(calls->engine[i][c]==1 && calls->on_main[i][c]<=1,"an AI country is computed ahead once");
                if(ahead && lazy) check(calls->engine[i][c]>=1 && calls->on_main[i][c]>=1,"a lazy country is computed again on the calling thread");
                if(i<2) check(calls->engine[i][c]==1 && calls->on_main[i][c]==1,"a human country asks the engine from its own daily update");
            }
            ahead_total+=ahead && !lazy;
            held_ahead+=ahead && held[i];
        }
        check(held_ahead>0,"AI empires research_cadence's weekday gate holds are computed ahead too");
        check(smt::research_split_served()-served_before==(countries-2)*categories,
              "every AI empire's three values are handed back, the lazy ones' from their serial run");
        // A lazy country's run tried one write per category and was discarded; its serial run wrote once per category.
        for(int k=0;k<2;++k) {
            const std::size_t i=k?9:5;
            check(field<std::uint64_t>(i,cache_offset)==cache_before[k]+categories,"a lazy country's write lands once, from the serial run");
        }
        check(after.violations-before.violations==2,"each lazy run is discarded as a violation");
        check(after.fallbacks-before.fallbacks==2,"only the lazy countries fall back");
        // The same day again: no pass, and the values are still today's.
        smt::research_daily_entry(status(4),nullptr,nullptr,nullptr);
        check(smt::research_split_counts().passes==after.passes,"no second pass on the same day");
        // A tooltip always reaches the engine.
        const std::uint32_t engine_before=calls->engine[4][0];
        int breakdown=0;
        std::int64_t out=0;
        smt::research_modifier_entry(status(4),&out,0,&breakdown);
        check(calls->engine[4][0]==engine_before+1 && out==truth(4,0,day),"a tooltip reaches the engine");
    }
    check(research_days==2 && ahead_total>0 && smt::research_split_served()>0,"two research days, and values were handed back");
    // The day after the research day: its values are never served.
    set_day(last_research_day+1);
    {
        std::int64_t out=0;
        check(smt::research_split_value(status(2),field<std::uint32_t>(2,w.country_id_offset),last_research_day,0,&out) &&
              out==truth(2,0,last_research_day),"an empire at war was computed ahead on the research day");
        check(!smt::research_split_value(status(2),field<std::uint32_t>(2,w.country_id_offset),last_research_day+1,0,&out),
              "the research day's values are not the next day's");
    }
    // Another save loads on the research day's count, its research status objects at the same addresses and its empires
    // under the same ids. The values computed ahead for the old game are never served once the game epoch has moved.
    {
        std::int64_t out=0;
        smt::note_game_replaced();
        check(!smt::research_split_value(status(2),field<std::uint32_t>(2,w.country_id_offset),last_research_day,0,&out),
              "after a load, the old game's values are not served");
    }
    // Multiplayer, on a research day: no pass at all.
    set_day(last_research_day+static_cast<std::int32_t>(month_days));
    std::vector<unsigned char> session(build->multiplayer.flag_offset+0x10,0);
    session[build->multiplayer.flag_offset]=1;
    *reinterpret_cast<unsigned char**>(image+build->multiplayer.global_rva)=session.data();
    const std::uint64_t passes=smt::research_split_counts().passes;
    std::memset(calls,0,sizeof(Calls));
    for(std::size_t i=0;i<countries;++i) smt::research_daily_entry(status(i),nullptr,nullptr,nullptr);
    check(smt::research_split_counts().passes==passes,"a multiplayer session runs no pass");
    for(std::size_t i=0;i<countries;++i) for(std::uint32_t c=0;c<categories;++c)
        check(calls->on_main[i][c]==calls->engine[i][c],"in multiplayer every value is computed on the calling thread");
    std::printf("research split: %llu passes, %llu values handed back\n",static_cast<unsigned long long>(passes),
                static_cast<unsigned long long>(smt::research_split_served()));
    return 0;
}
