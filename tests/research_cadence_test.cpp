// Research cadence (feature research_cadence): the modifier hook over a model galaxy, with the reviewed layout.
//
//   research_cadence_test <build-id>
//
// A fake image places the game-state and multiplayer globals at their reviewed RVAs. Countries carry the reviewed
// fields (id, human players, war count) and embed a research status at the reviewed offset, pointing back at its
// country. Behind the hook stands a recording model of the engine routine: it returns `out` after storing the
// status's current "true" modifier for the category, which the test changes every day. The engine routine itself is
// checked from its instructions by tools/verify_research_cadence.py; this test checks what the hook does with it:
//
//   - before the feature is bound, every request reaches the engine;
//   - a human empire and an AI empire at war get today's value every day;
//   - an AI empire at peace gets a fresh value on its first day and on its own weekday, and the value kept from
//     that day on the days between, for ten weeks, for every category;
//   - a tooltip (breakdown) request, an out-of-range category and a status that is not embedded in its country
//     always reach the engine, and a tooltip request does not replace the kept value;
//   - a recycled status (same address, another country id), a date that went backwards, a value a week old and a
//     multiplayer session all compute again;
//   - the hook returns `out`, writes nothing else, and stays consistent from several threads;
//   - asked as the reviewed builds' engine asks, once a month on its research day, the hook reuses nothing: what it
//     kept is always a month old (the reason this feature has no work on 4.6.0 and 4.6.1).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "game_epoch.hpp"
#include "parallel_guard.hpp"
#include "research_cadence.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

namespace {
constexpr std::size_t page=0x1000, country_size=0x4000, truth_offset=0x40;
constexpr std::uint32_t categories=3;

struct FakeImage {
    unsigned char* base=nullptr;
    void commit(std::uintptr_t rva,std::size_t bytes) {
        const std::uintptr_t low=rva&~(page-1);
        check(VirtualAlloc(base+low,((rva+bytes-low)+page-1)&~(page-1),MEM_COMMIT,PAGE_READWRITE)!=nullptr,"commit a global's page");
    }
    template<class T> T& at(std::uintptr_t rva) { return *reinterpret_cast<T*>(base+rva); }
};

// The model of the engine routine: a getter that stores the status's current modifier and returns `out`.
std::atomic<std::uint64_t> engine_calls{0};
std::int64_t* model_modifier(void* status,std::int64_t* out,std::uint8_t category,void*) {
    engine_calls.fetch_add(1,std::memory_order_relaxed);
    if(category>=categories) { *out=0; return out; }
    std::memcpy(out,static_cast<unsigned char*>(status)+truth_offset+8*category,8);
    return out;
}

struct World {
    const smt::BuildAdapter* build;
    FakeImage image;
    std::vector<unsigned char> state;
    std::vector<std::vector<unsigned char>> countries;
    template<class T> T& field(std::size_t country,std::size_t offset) { return *reinterpret_cast<T*>(countries[country].data()+offset); }
    unsigned char* status(std::size_t country) { return countries[country].data()+build->research_cadence.status_offset; }
    void set_day(std::int32_t day) {
        const auto& w=build->weekly_ai;
        *reinterpret_cast<std::int32_t*>(state.data()+w.date_offset)=w.date_epoch+day*w.hours_per_day;
    }
    void set_truth(std::size_t country,std::uint32_t category,std::int64_t value) {
        std::memcpy(status(country)+truth_offset+8*category,&value,8);
    }
    std::size_t add_country(std::uint32_t id,bool human) {
        const auto& w=build->weekly_ai; const auto& r=build->research_cadence;
        countries.emplace_back(country_size);
        const std::size_t index=countries.size()-1;
        field<std::uint32_t>(index,w.country_id_offset)=id;
        field<std::int32_t>(index,w.human_players_offset)=human?1:0;
        // The status's owner pointer leads back to the country that embeds it.
        *reinterpret_cast<unsigned char**>(status(index)+r.owner_offset)=countries[index].data();
        return index;
    }
};

struct Answer { std::int64_t value; bool from_engine; };
Answer ask(World& world,std::size_t country,std::uint8_t category,void* breakdown=nullptr) {
    std::int64_t out=-1;
    const std::uint64_t before=engine_calls.load();
    std::int64_t* returned=smt::research_modifier_entry(world.status(country),&out,category,breakdown);
    check(returned==&out,"the hook returns the caller's out pointer");
    return {out,engine_calls.load()!=before};
}
std::int64_t truth_for(std::size_t country,std::uint32_t category,std::int32_t day) {
    return 100000+static_cast<std::int64_t>(country)*1000+category*100+day;
}
bool weekday(std::uint32_t id,std::int32_t day,std::uint32_t cadence) { return (id&0xffffffu)%cadence==static_cast<std::uint32_t>(day)%cadence; }
}

int main(int argc,char** argv) {
    check(argc==2,"usage: research_cadence_test <build-id>");
    World world{smt::find_build_id(argv[1]),{},{},{}};
    check(world.build && (world.build->features&smt::research_cadence),"the build offers research cadence");
    const auto& w=world.build->weekly_ai; const auto& r=world.build->research_cadence;
    check(r.categories==categories && r.status_offset+truth_offset+8*categories<country_size &&
          w.human_players_offset+4<=country_size && w.at_war_offset+4<=country_size,"the reviewed layout fits the model country");
    const std::uint32_t cadence=w.cadence_days;
    check(cadence==7,"the reviewed cadence is one week");

    world.image.base=static_cast<unsigned char*>(VirtualAlloc(nullptr,world.build->image_size,MEM_RESERVE,PAGE_NOACCESS));
    check(world.image.base!=nullptr,"reserve the fake image");
    world.image.commit(w.game_state_global_rva,8);
    world.image.commit(world.build->multiplayer.global_rva,8);
    world.state.assign(w.date_offset+0x100,0);
    world.image.at<unsigned char*>(w.game_state_global_rva)=world.state.data();
    smt::arm_multiplayer_guard(world.image.base,world.build->multiplayer);
    smt::original_research_modifier=&model_modifier;

    // Ids with a generation in the high byte; the cadence uses the low 24 bits.
    const std::size_t human=world.add_country(0x05000002u,true);
    const std::size_t at_war=world.add_country(0x07000004u,false);
    world.field<std::int32_t>(at_war,w.at_war_offset)=1;
    std::vector<std::size_t> ai;
    for(std::uint32_t i=0;i<16;++i) ai.push_back(world.add_country(0x03000010u+i,false));
    const std::size_t everyone=world.countries.size();
    auto set_truths=[&](std::int32_t day){ for(std::size_t c=0;c<everyone;++c) for(std::uint32_t k=0;k<categories;++k) world.set_truth(c,k,truth_for(c,k,day)); };

    // 1. Not bound yet: the predicate and the hook both leave everything to the engine.
    world.set_day(3); set_truths(3);
    smt::configure_weekly_ai(world.image.base,w);
    for(int repeat=0;repeat<3;++repeat) {
        const Answer a=ask(world,ai[0],0);
        check(a.from_engine && a.value==truth_for(ai[0],0,3),"an unbound hook asks the engine every time");
    }
    smt::configure_research_cadence(world.image.base,w,r);

    // 2. Ten weeks. Humans and empires at war: today's value. AI at peace: its first day, then its weekday.
    std::vector<std::int32_t> kept_day(everyone*categories,-1);
    std::uint64_t reused_requests=0;
    for(std::int32_t day=10;day<10+70;++day) {
        world.set_day(day); set_truths(day);
        std::uint64_t ai_engine_today=0;
        for(std::size_t c=0;c<everyone;++c) for(std::uint32_t k=0;k<categories;++k) {
            const Answer a=ask(world,c,static_cast<std::uint8_t>(k));
            if(c==human || c==at_war) {
                check(a.from_engine && a.value==truth_for(c,k,day),"a human empire and an empire at war get today's value");
                continue;
            }
            const std::uint32_t id=world.field<std::uint32_t>(c,w.country_id_offset);
            std::int32_t& kept=kept_day[c*categories+k];
            const bool fresh=kept<0 || weekday(id,day,cadence);
            check(a.from_engine==fresh,"an AI empire at peace asks the engine on its first day and on its weekday only");
            if(fresh) kept=day; else ++reused_requests;
            check(a.value==truth_for(c,k,kept),"between weekdays the kept value is returned, unchanged");
            check(day-kept<static_cast<std::int32_t>(cadence),"a kept value is never a week old");
            ai_engine_today+=a.from_engine;
            // Asking again the same day gives the same answer: fresh again on a weekday, kept otherwise.
            const Answer again=ask(world,c,static_cast<std::uint8_t>(k));
            check(again.value==a.value && again.from_engine==weekday(id,day,cadence),"a second request the same day agrees");
            if(!again.from_engine) ++reused_requests;
        }
        if(day>=10+static_cast<std::int32_t>(cadence))
            check(ai_engine_today<=((ai.size()+cadence-1)/cadence)*categories,"after the first week at most a seventh of the AI empires compute on a day");
    }
    check(smt::research_cadence_reused()==reused_requests && reused_requests>0,"the reuse counter matches the requests answered from kept values");

    // 3. Requests that always reach the engine.
    std::int32_t day=80;
    world.set_day(day); set_truths(day);
    // An AI empire whose weekday is not today, with a value kept from an earlier day.
    std::size_t held=ai[0];
    for(std::size_t c:ai) if(!weekday(world.field<std::uint32_t>(c,w.country_id_offset),day,cadence) && kept_day[c*categories]!=day) { held=c; break; }
    const std::int64_t kept_value=truth_for(held,0,kept_day[held*categories]);
    check(!ask(world,held,0).from_engine && ask(world,held,0).value==kept_value,"the held empire answers from its kept value");
    int breakdown=0;
    Answer tooltip=ask(world,held,0,&breakdown);
    check(tooltip.from_engine && tooltip.value==truth_for(held,0,day),"a tooltip request gets today's value from the engine");
    check(!ask(world,held,0).from_engine && ask(world,held,0).value==kept_value,"a tooltip request leaves the kept value alone");
    for(std::uint8_t category:{std::uint8_t{3},std::uint8_t{4},std::uint8_t{255}}) {
        const Answer a=ask(world,held,category);
        check(a.from_engine && a.value==0,"an out-of-range category reaches the engine");
    }
    {   // A status that is not the one embedded in its owner (a copy elsewhere): never cached.
        std::vector<unsigned char> loose(0x100);
        std::memcpy(loose.data(),world.status(held),loose.size());
        std::int64_t out=-1;
        for(int repeat=0;repeat<2;++repeat) {
            const std::uint64_t before=engine_calls.load();
            check(smt::research_modifier_entry(loose.data(),&out,0,nullptr)==&out && engine_calls.load()==before+1 &&
                  out==truth_for(held,0,day),"a status outside its country reaches the engine every time");
        }
    }

    // 4. A recycled status: the same address now belongs to another country id.
    const std::uint32_t old_id=world.field<std::uint32_t>(held,w.country_id_offset);
    world.field<std::uint32_t>(held,w.country_id_offset)=old_id+0x01000000u;   // next generation, same weekday
    check(ask(world,held,0).from_engine,"a kept value of another country id is not reused");
    check(!ask(world,held,0).from_engine,"the new country then keeps its own value");

    // 5. The date went backwards by one day (a save was loaded): the values kept earlier this week would still look
    //    current, but they describe another game, so nothing kept is used.
    day=79; world.set_day(day); set_truths(day);
    for(std::size_t c:ai) {
        const Answer a=ask(world,c,1);
        check(a.from_engine && a.value==truth_for(c,1,day),"after the date goes backwards every empire computes again");
    }

    // 6. A value a week old or older is not reused, even on a held day (the date jumped past the weekday).
    world.set_day(day); set_truths(day);
    held=ai[1];
    const std::uint32_t held_id=world.field<std::uint32_t>(held,w.country_id_offset);
    while(weekday(held_id,day,cadence)) { ++day; world.set_day(day); set_truths(day); }
    ask(world,held,2);                                            // kept on `day`, a held day
    check(!ask(world,held,2).from_engine,"kept on a held day");
    std::int32_t later=day+static_cast<std::int32_t>(cadence);     // the same weekday position, one week on: still held
    world.set_day(later); set_truths(later);
    const Answer old=ask(world,held,2);
    check(old.from_engine && old.value==truth_for(held,2,later),"a value exactly a week old is computed again");
    world.set_day(later+1); set_truths(later+1);
    if(!weekday(held_id,later+1,cadence))
        check(!ask(world,held,2).from_engine,"and the new value is reused the next held day");

    // 6b. A load on the same day count: the same status object and country id, another game. The kept value is
    //     the old game's: once the game epoch has moved (the load's key handler ran), the held empire computes.
    {
        std::int32_t at=later+1;
        while(weekday(held_id,at,cadence)) ++at;
        world.set_day(at); set_truths(at);
        ask(world,held,2);
        check(!ask(world,held,2).from_engine,"held before the load");
        smt::note_game_replaced();
        check(ask(world,held,2).from_engine,"after a load on the same day the held empire computes");
        check(!ask(world,held,2).from_engine,"and then keeps the new game's value");
    }

    // 7. Multiplayer: the predicate holds nobody, so every request computes.
    std::vector<unsigned char> session(world.build->multiplayer.flag_offset+8,0);
    session[world.build->multiplayer.flag_offset]=1;
    world.image.at<unsigned char*>(world.build->multiplayer.global_rva)=session.data();
    for(int repeat=0;repeat<2;++repeat) for(std::size_t c:ai) check(ask(world,c,0).from_engine,"a multiplayer session computes every time");
    world.image.at<unsigned char*>(world.build->multiplayer.global_rva)=nullptr;

    // 8. No game state (before a game is loaded): the day is unknown, so the engine answers.
    world.image.at<unsigned char*>(w.game_state_global_rva)=nullptr;
    check(ask(world,ai[2],0).from_engine && ask(world,ai[2],0).from_engine,"without a game state every request computes");
    world.image.at<unsigned char*>(w.game_state_global_rva)=world.state.data();

    // 9. The hook writes only `out`: the status and its country are untouched by a kept answer and by a fresh one.
    day=later+2; world.set_day(day); set_truths(day);
    for(std::size_t c:ai) {
        const std::vector<unsigned char> before=world.countries[c];
        ask(world,c,0); ask(world,c,0);
        check(before==world.countries[c],"a request leaves the country and its status as they were");
    }

    // 10. Several threads at once, each on its own empires: every answer is today's value or that empire's kept one.
    day+=1; world.set_day(day); set_truths(day);
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for(std::size_t t=0;t<4;++t) threads.emplace_back([&,t]{
        for(int round=0;round<2000;++round) for(std::size_t n=t;n<ai.size();n+=4) for(std::uint8_t k=0;k<categories;++k) {
            std::int64_t out=-1;
            std::int64_t* returned=smt::research_modifier_entry(world.status(ai[n]),&out,k,nullptr);
            const std::int64_t today=truth_for(ai[n],k,day);
            // Kept values are from at most six days back: same country and category, an earlier day.
            if(returned!=&out || out>today || out<today-static_cast<std::int64_t>(cadence)+1) wrong.fetch_add(1);
        }
    });
    for(auto& thread:threads) thread.join();
    check(wrong.load()==0,"concurrent requests stay consistent");

    // 11. The engine as the reviewed builds run it: the research daily update asks only on its research day, once a
    //     month for every empire (ResearchCadenceLayout::month_days and research_day). Each value kept on one research day
    //     is a month old on the next, past the week this feature may hold it, so nothing is ever reused: on these
    //     builds research_cadence has no work (research/Research Monthly and Fleet Intel.md).
    check(r.month_days==30 && r.research_day==1,"the reviewed research day: day 1 of every 30-day month");
    {
        const std::uint64_t reused_before=smt::research_cadence_reused();
        std::uint64_t asked=0;
        std::int32_t first=day+static_cast<std::int32_t>(cadence);   // past every value section 10 kept
        while(static_cast<std::uint32_t>(first)%r.month_days!=r.research_day) ++first;
        for(std::int32_t at=first;at<first+12*static_cast<std::int32_t>(r.month_days);++at) {
            if(static_cast<std::uint32_t>(at)%r.month_days!=r.research_day) continue;   // the engine asks nothing today
            world.set_day(at); set_truths(at);
            for(std::size_t c=0;c<everyone;++c) for(std::uint8_t k=0;k<categories;++k) {
                const Answer a=ask(world,c,k);
                check(a.from_engine && a.value==truth_for(c,k,at),"on the monthly research day every empire computes");
                ++asked;
            }
        }
        check(asked==12*everyone*categories && smt::research_cadence_reused()==reused_before,
              "a year of monthly research days reuses nothing");
    }

    std::printf("research cadence: %llu requests reused a kept value, %llu computed\n",
                static_cast<unsigned long long>(smt::research_cadence_reused()),static_cast<unsigned long long>(smt::research_cadence_computed()));
    return 0;
}
