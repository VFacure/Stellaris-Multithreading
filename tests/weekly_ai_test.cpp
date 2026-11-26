// Weekly AI (feature weekly_ai): the gate against the engine's own date helpers, then its behaviour over ten weeks.
//
//   weekly_ai_test <build-id> <weekly_ai_dates.bin> <weekly_ai_at_war.bin>
//
// 1. The date helpers run unmodified (they have no external reference). For every date in the range, the engine's
//    absolute day and day of week must equal engine_day() and engine_day() mod 7 read through a fake game state.
// 2. A fake image places the game-state, registry and multiplayer globals at their reviewed RVAs. Countries, their
//    registry entries and their CCountryAI objects are built with the reviewed field offsets. ai_planner_entry() is
//    then driven for every AI object every day, for ten weeks, with a recording planner behind it:
//    - a human country plans every day; an AI country plans exactly once a week, on its own weekday;
//    - no weekday carries more than its share of AI empires (C5);
//    - ai_cadence_skip() gives the same answer from eight threads at once, and all day long;
//    - multiplayer, a foreign AI class, a stale or unknown country, no game state and a pre-epoch date all plan.
// 3. The engine's is_at_war evaluator runs from its extracted bytes (its one call, scope to country, bound to an
//    identity stub). For every war count it must agree with country_at_war(); an AI at war plans every day, and the
//    weekly cadence returns once its wars end.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "parallel_guard.hpp"
#include "weekly_ai.hpp"
#include "relocated_routine.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
using DateHelper=std::int32_t(*)(const std::int32_t* date);
constexpr std::size_t page=0x1000;

struct FakeImage {
    unsigned char* base=nullptr;
    void commit(std::uintptr_t rva,std::size_t bytes) {
        const std::uintptr_t low=rva&~(page-1);
        check(VirtualAlloc(base+low,((rva+bytes-low)+page-1)&~(page-1),MEM_COMMIT,PAGE_READWRITE)!=nullptr,"commit a global's page");
    }
    template<class T> T& at(std::uintptr_t rva) { return *reinterpret_cast<T*>(base+rva); }
};

constexpr std::size_t country_size=0x3800, ai_size=0x400;
struct Galaxy {
    std::vector<std::vector<unsigned char>> countries;
    std::vector<std::vector<unsigned char>> ais;
    std::vector<unsigned char> entries;        // registry entries, 16 bytes each
    std::vector<unsigned char> registry;
    std::vector<bool> human;
};

std::uint32_t country_id(std::uint32_t index) { return index|((index*7u+3u)<<24); }  // a generation in the high byte

Galaxy make_galaxy(FakeImage& image,const smt::WeeklyAiLayout& w,std::uint32_t count,const std::vector<std::uint32_t>& humans) {
    Galaxy g;
    g.countries.assign(count,std::vector<unsigned char>(country_size));
    g.ais.assign(count,std::vector<unsigned char>(ai_size));
    g.human.assign(count,false);
    // Spare entries past the registry's count: a lookup must never reach them (see the bound check below).
    g.entries.assign((count+8)*w.registry_entry_stride,0);
    g.registry.assign(0x40,0);
    for(std::uint32_t i=0;i<count;++i) {
        const std::uint32_t id=country_id(i);
        std::memcpy(g.countries[i].data()+w.country_id_offset,&id,4);
        auto* object=g.countries[i].data();
        std::memcpy(g.entries.data()+i*w.registry_entry_stride+w.registry_entry_object_offset,&object,8);
        auto* vtable=image.base+w.country_ai_vtable_rva;
        std::memcpy(g.ais[i].data(),&vtable,8);
        std::memcpy(g.ais[i].data()+w.ai_country_offset,&id,4);
        // The planner's week, month and year counters, far from running out: this test is about the planner's days,
        // and tests/ai_cadence_test.cpp runs the counters through the engine's own planner.
        for(const auto& counter:w.counters) { const std::int32_t distant=100000; std::memcpy(g.ais[i].data()+counter.offset,&distant,4); }
    }
    for(auto h:humans) { const std::int32_t players=1; std::memcpy(g.countries[h].data()+w.human_players_offset,&players,4); g.human[h]=true; }
    auto* entries=g.entries.data();
    std::memcpy(g.registry.data()+w.registry_entries_offset,&entries,8);
    std::memcpy(g.registry.data()+w.registry_count_offset,&count,4);
    image.at<unsigned char*>(w.country_registry_global_rva)=g.registry.data();
    return g;
}

// The recording planner behind the hook: which AI planned, how often.
std::atomic<int> planned[64];
std::uintptr_t recording_planner(void* ai) {
    const auto index=*static_cast<std::uint32_t*>(static_cast<void*>(static_cast<unsigned char*>(ai)+0x3f0));
    planned[index].fetch_add(1);
    return 0x5a;
}
}

int main(int argc,char** argv) {
    check(argc==4,"usage: weekly_ai_test <build-id> <weekly_ai_dates.bin> <weekly_ai_at_war.bin>");
    const smt::BuildAdapter* build=smt::find_build_id(argv[1]);
    check(build!=nullptr,"known build id");
    const auto& w=build->weekly_ai;
    check(w.planner.size && w.country_update.size && w.date_helpers.size,"build offers weekly_ai");
    check((build->features&65536u)!=0,"weekly_ai bit is available on this build");
    std::ifstream file(argv[2],std::ios::binary);
    std::vector<unsigned char> code((std::istreambuf_iterator<char>(file)),std::istreambuf_iterator<char>());
    check(code.size()==w.date_helpers.size && smt::routine_matches(w.date_helpers,code.data(),code.size()),
          "fixture is this build's reviewed date helpers");

    // 1. Engine date helpers, unmodified, against the gate's day.
    auto* exec=static_cast<unsigned char*>(VirtualAlloc(nullptr,code.size(),MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE));
    check(exec!=nullptr,"allocate the helpers");
    std::memcpy(exec,code.data(),code.size());
    DWORD old=0;
    check(VirtualProtect(exec,code.size(),PAGE_EXECUTE_READ,&old)!=0,"make the helpers executable");
    FlushInstructionCache(GetCurrentProcess(),exec,code.size());
    const auto day_of_week=reinterpret_cast<DateHelper>(exec+(w.day_of_week_rva-w.date_helpers.rva));
    const auto absolute_day=reinterpret_cast<DateHelper>(exec+(w.absolute_day_rva-w.date_helpers.rva));

    FakeImage image;
    const std::uintptr_t span=(w.game_state_global_rva>build->multiplayer.global_rva?w.game_state_global_rva:build->multiplayer.global_rva)+page;
    image.base=static_cast<unsigned char*>(VirtualAlloc(nullptr,span+page,MEM_RESERVE,PAGE_NOACCESS));
    check(image.base!=nullptr,"reserve the fake image");
    image.commit(w.game_state_global_rva,8);
    image.commit(w.country_registry_global_rva,8);
    image.commit(build->multiplayer.global_rva,8);
    std::vector<unsigned char> state(w.date_offset+8);
    image.at<unsigned char*>(w.game_state_global_rva)=state.data();
    auto set_date=[&](std::int32_t date){ std::memcpy(state.data()+w.date_offset,&date,4); };

    std::size_t dates=0;
    // 400 years of days at the epoch, plus the hours inside each day, and the far end of the int32 range.
    for(std::int64_t day=0;day<400*360;++day) for(std::int32_t hour:{0,1,11,23}) {
        const std::int32_t date=static_cast<std::int32_t>(w.date_epoch+day*w.hours_per_day+hour);
        set_date(date);
        const std::int32_t mine=smt::engine_day(image.base,w);
        check(mine==absolute_day(&date),"engine_day equals the engine's absolute day");
        check(mine%7==day_of_week(&date),"engine_day mod 7 equals the engine's day of week");
        ++dates;
    }
    for(std::int64_t date=0x7fffffffLL-24*800;date<=0x7fffffffLL;date+=7) {
        const std::int32_t d=static_cast<std::int32_t>(date);
        set_date(d);
        check(smt::engine_day(image.base,w)==absolute_day(&d),"engine_day at the far end of the date range");
        ++dates;
    }
    set_date(w.date_epoch-1);
    check(smt::engine_day(image.base,w)==-1,"a pre-epoch date is no day");
    image.at<unsigned char*>(w.game_state_global_rva)=nullptr;
    check(smt::engine_day(image.base,w)==-1,"no game state is no day");
    image.at<unsigned char*>(w.game_state_global_rva)=state.data();

    // 2. Behaviour over ten weeks.
    constexpr std::uint32_t count=23;
    const std::vector<std::uint32_t> humans{0,5,17};
    Galaxy g=make_galaxy(image,w,count,humans);
    for(std::uint32_t i=0;i<count;++i) std::memcpy(g.ais[i].data()+0x3f0,&i,4);
    image.at<unsigned char*>(build->multiplayer.global_rva)=nullptr;           // single-player
    smt::original_ai_planner=&recording_planner;
    check(!smt::ai_cadence_skip(g.countries[1].data()),"unarmed: nothing is skipped");
    check(smt::ai_planner_entry(g.ais[1].data())==0x5a && planned[1].load()==1,"unarmed: the planner runs");
    planned[1]=0;
    smt::arm_multiplayer_guard(image.base,build->multiplayer);
    smt::configure_weekly_ai(image.base,w);
    check(smt::parallel_work_allowed(),"guard reads single-player");

    const std::int32_t first_day=2200*360+17;
    constexpr int days=70;
    const std::uint32_t ai_count=count-static_cast<std::uint32_t>(humans.size());
    // Weekdays come from the country index, so with contiguous indices each weekday holds at most ceil(count/7)
    // countries, AI or human; a human on a weekday only lowers that day's AI load.
    const unsigned share=(count+6)/7;
    for(int d=0;d<days;++d) {
        const std::int32_t day=first_day+d;
        int before[count];
        for(std::uint32_t i=0;i<count;++i) before[i]=planned[i].load();
        // Morning and evening of the same day give the same decision.
        bool morning[count];
        set_date(w.date_epoch+day*w.hours_per_day);
        for(std::uint32_t i=0;i<count;++i) morning[i]=smt::ai_cadence_skip(g.countries[i].data());
        set_date(w.date_epoch+day*w.hours_per_day+23);
        for(std::uint32_t i=0;i<count;++i) check(smt::ai_cadence_skip(g.countries[i].data())==morning[i],"decision fixed all day");
        // Eight threads at once agree with the serial answer.
        std::atomic<int> disagreements{0};
        std::vector<std::thread> threads;
        for(int t=0;t<8;++t) threads.emplace_back([&]{ for(int r=0;r<200;++r) for(std::uint32_t i=0;i<count;++i)
            if(smt::ai_cadence_skip(g.countries[i].data())!=morning[i]) disagreements.fetch_add(1); });
        for(auto& t:threads) t.join();
        check(disagreements.load()==0,"concurrent callers agree");
        // The engine's day: every AI object's update reaches the planner (worst case, humans included).
        unsigned ai_today=0;
        for(std::uint32_t i=0;i<count;++i) {
            check(smt::ai_planner_entry(g.ais[i].data())==(morning[i]?1u:0x5au),"skip returns 1, a run returns the planner's value");
            const bool ran=planned[i].load()==before[i]+1;
            check(ran!=morning[i],"the planner ran exactly when the gate did not skip");
            if(g.human[i]) check(ran,"a human country plans every day");
            else {
                check(ran==((country_id(i)&0xffffffu)%7==static_cast<std::uint32_t>(day)%7),"an AI country plans on its own weekday only");
                ai_today+=ran;
            }
        }
        check(ai_today<=share,"no weekday carries more than its share of AI empires");
    }
    for(std::uint32_t i=0;i<count;++i)
        check(planned[i].load()==(g.human[i]?days:days/7),"ten weeks: humans 70 runs, AI empires 10 runs");
    const std::uint64_t skipped=smt::weekly_ai_skipped();
    check(skipped==static_cast<std::uint64_t>(ai_count)*(days-days/7),"skip counter matches");

    // Every refusal path plans normally.
    const std::int32_t off_day=[&]{ for(std::int32_t d=first_day;;++d) if((country_id(1)&0xffffffu)%7!=static_cast<std::uint32_t>(d)%7) return d; }();
    set_date(w.date_epoch+off_day*w.hours_per_day);
    check(smt::ai_cadence_skip(g.countries[1].data()),"country 1 is held on this day");
    auto runs=[&](std::uint32_t i){ const int before=planned[i].load(); smt::ai_planner_entry(g.ais[i].data()); return planned[i].load()==before+1; };
    std::vector<unsigned char> session(0x200);
    session[0x180]=1;
    image.at<unsigned char*>(build->multiplayer.global_rva)=session.data();
    check(!smt::ai_cadence_skip(g.countries[1].data()) && runs(1),"multiplayer: nothing is skipped");
    image.at<unsigned char*>(build->multiplayer.global_rva)=nullptr;
    check(!runs(1),"single-player again: held");
    auto* foreign=image.base+w.country_ai_vtable_rva+8;
    unsigned char* saved=nullptr;
    std::memcpy(&saved,g.ais[1].data(),8);
    std::memcpy(g.ais[1].data(),&foreign,8);
    check(runs(1),"another AI class is never gated");
    std::memcpy(g.ais[1].data(),&saved,8);
    const std::uint32_t stale=country_id(1)^0x01000000u;
    std::memcpy(g.ais[1].data()+w.ai_country_offset,&stale,4);
    check(runs(1),"a stale country id plans");
    // A live AI country sits in a spare entry past the registry's count, on the same weekday as country 1: only the
    // registry's bound keeps the lookup from finding it and holding the planner.
    const std::uint32_t unknown=count+6;
    check(unknown%7==(country_id(1)&0xffffffu)%7,"spare country shares country 1's weekday");
    std::vector<unsigned char> spare(country_size);
    std::memcpy(spare.data()+w.country_id_offset,&unknown,4);
    auto* spare_object=spare.data();
    std::memcpy(g.entries.data()+unknown*w.registry_entry_stride+w.registry_entry_object_offset,&spare_object,8);
    std::memcpy(g.ais[1].data()+w.ai_country_offset,&unknown,4);
    check(runs(1),"an id past the registry's count plans");
    const std::uint32_t id1=country_id(1);
    std::memcpy(g.ais[1].data()+w.ai_country_offset,&id1,4);
    check(!runs(1),"restored: held");
    image.at<unsigned char*>(w.country_registry_global_rva)=nullptr;
    check(runs(1),"no registry: plans");
    image.at<unsigned char*>(w.country_registry_global_rva)=g.registry.data();
    image.at<unsigned char*>(w.game_state_global_rva)=nullptr;
    check(runs(1),"no game state: plans");
    image.at<unsigned char*>(w.game_state_global_rva)=state.data();
    set_date(w.date_epoch-24);
    check(runs(1),"pre-epoch date: plans");
    check(!smt::ai_cadence_skip(nullptr),"a null country is not skipped");

    // 3. War: the engine's own is_at_war evaluator against country_at_war(), then the gate.
    std::ifstream war_file(argv[3],std::ios::binary);
    std::vector<unsigned char> war((std::istreambuf_iterator<char>(war_file)),std::istreambuf_iterator<char>());
    check(w.at_war_offset && war.size()==w.at_war_evaluator.size && smt::routine_matches(w.at_war_evaluator,war.data(),war.size()),
          "fixture is this build's reviewed is_at_war evaluator");
    // Its one external is the scope-to-country call at offset 10 (the extractor checked the shape): bind it to
    // `mov rax, rcx; ret`, written as bytes so the evaluator's r8 survives the call as it does in the engine.
    check(war[10]==0xe8,"the evaluator's scope call is where the reviewed shape puts it");
    std::int32_t rel=0;
    std::memcpy(&rel,war.data()+11,4);
    const std::uint64_t scope_call=w.at_war_evaluator.rva+15+static_cast<std::int64_t>(rel);
    auto* identity=static_cast<unsigned char*>(VirtualAlloc(nullptr,page,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE));
    check(identity!=nullptr,"allocate the identity stub");
    const unsigned char identity_code[]={0x48,0x89,0xc8,0xc3};
    std::memcpy(identity,identity_code,sizeof identity_code);
    FlushInstructionCache(GetCurrentProcess(),identity,sizeof identity_code);
    relocated::Routine evaluator_space;
    evaluator_space.bind(scope_call,identity);
    using Evaluator=bool(*)(const void* trigger,const void* scope);
    const auto evaluate=reinterpret_cast<Evaluator>(evaluator_space.load(war.data(),war.size(),w.at_war_evaluator.rva,{{0,10,11,scope_call}}));
    std::vector<unsigned char> trigger(0x240);
    std::vector<unsigned char> probe(country_size);
    int war_values=0;
    for(std::int32_t wars:{0,1,2,7,-1,0x10000,0x7fffffff}) {
        std::memcpy(probe.data()+w.at_war_offset,&wars,4);
        for(unsigned char yes:{1,0}) {
            trigger[0x220]=yes;
            check(evaluate(trigger.data(),probe.data())==(smt::country_at_war(probe.data(),w)==(yes!=0)),
                  "country_at_war agrees with the engine's is_at_war for every war count");
        }
        ++war_values;
    }
    // An AI country at war plans every day; when its wars end, it is back on its weekday.
    image.at<unsigned char*>(w.game_state_global_rva)=state.data();
    const std::int32_t at_war=1, at_peace=0;
    std::memcpy(g.countries[1].data()+w.at_war_offset,&at_war,4);
    for(int d=0;d<14;++d) {
        set_date(w.date_epoch+(first_day+d)*w.hours_per_day);
        check(!smt::ai_cadence_skip(g.countries[1].data()) && runs(1),"an AI at war plans every day");
    }
    std::memcpy(g.countries[1].data()+w.at_war_offset,&at_peace,4);
    set_date(w.date_epoch+off_day*w.hours_per_day);
    check(smt::ai_cadence_skip(g.countries[1].data()) && !runs(1),"at peace again: held off its weekday");
    check(!smt::ai_cadence_skip(g.countries[0].data()),"a human at peace is never held");

    std::printf("weekly_ai: %zu dates agree with the engine helpers; %d days x %u countries (%zu human): humans every day, "
                "AI on their weekday (<= %u per day), %llu runs held; concurrency, all-day stability and 9 refusal paths pass; "
                "is_at_war agrees with the engine for %d war counts, an AI at war plans daily\n",
                dates,days,count,humans.size(),share,static_cast<unsigned long long>(skipped),war_values);
    return 0;
}
