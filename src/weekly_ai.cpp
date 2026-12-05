#include "weekly_ai.hpp"
#include "feature_activity.hpp"
#include "parallel_guard.hpp"
#include <atomic>
#include <mutex>
#include <vector>

namespace smt {
AiPlanner original_ai_planner=nullptr;
namespace {
// Written once by configure_weekly_ai (and enable_unmet_cadence) before the hook is enabled, then only read.
const unsigned char* image=nullptr;
WeeklyAiLayout bound{};
bool unmet_enabled=false;
WarDailyTest war_daily_test=nullptr;
std::atomic<std::uint64_t> skipped{0},passed{0};

template<class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

// C6: whether each country index had met a human that day. Two tables, one per day parity, so a table is never rebuilt
// while the day it serves can still be read. The first thread that asks on a new day rebuilds that day's table.
struct ContactDay { std::atomic<std::int32_t> day{-1}; std::vector<std::uint8_t> met; };
ContactDay contact_days[2];
std::mutex contact_lock;

bool communicates(const unsigned char* from,const unsigned char* to) noexcept {
    std::uint32_t flags=0;
    const auto relation=reinterpret_cast<RelationFlags>(reinterpret_cast<std::uintptr_t>(image+bound.relation_flags.rva));
    return ((*relation(from,&flags,to)>>bound.communications_bit)&1u)!=0;
}

void build_contacts(ContactDay& table) {
    const auto* registry=load<const unsigned char*>(image+bound.country_registry_global_rva);
    const std::uint32_t count=registry?load<std::uint32_t>(registry+bound.registry_count_offset):0;
    const auto* entries=registry?load<const unsigned char*>(registry+bound.registry_entries_offset):nullptr;
    const auto object=[&](std::uint32_t i) {
        return load<const unsigned char*>(entries+i*bound.registry_entry_stride+bound.registry_entry_object_offset);
    };
    std::vector<const unsigned char*> humans;
    for(std::uint32_t i=0;i<count;++i) if(const auto* c=object(i); c && !country_is_ai(c,bound)) humans.push_back(c);
    // Observer play (no country a human controls): there is nobody to meet, so every AI counts as unmet.
    table.met.assign(count,humans.empty()?0:1);
    if(humans.empty()) return;
    for(std::uint32_t i=0;i<count;++i) {
        const auto* c=object(i);
        if(!c || !country_is_ai(c,bound)) continue;
        bool met=false;
        for(const auto* human:humans) if(communicates(c,human) || communicates(human,c)) { met=true; break; }
        table.met[i]=met;
    }
}

// The day's answer for the country's index; true (met) for anything the table does not cover.
bool met_on(const unsigned char* country,std::int32_t today) {
    if(today<0) return true;
    ContactDay& table=contact_days[today&1];
    if(table.day.load(std::memory_order_acquire)!=today) {
        std::lock_guard<std::mutex> lock(contact_lock);
        if(table.day.load(std::memory_order_relaxed)!=today) {
            build_contacts(table);
            table.day.store(today,std::memory_order_release);
        }
    }
    const std::uint32_t index=load<std::uint32_t>(country+bound.country_id_offset)&0xffffffu;
    return index>=table.met.size() || table.met[index]!=0;
}
}

std::uint32_t ai_cadence_days(const void* country) noexcept {
    if(!unmet_enabled || !image || !country) return bound.cadence_days;
    const auto* c=static_cast<const unsigned char*>(country);
    if(!country_is_ai(c,bound)) return bound.cadence_days;
    try { return met_on(c,engine_day(image,bound))?bound.cadence_days:bound.unmet_cadence_days; }
    catch(...) { return bound.cadence_days; }  // no memory for the day's table: keep the weekly cadence
}

bool met_a_human(const void* country) noexcept {
    if(!image || !country) return true;
    try { return met_on(static_cast<const unsigned char*>(country),engine_day(image,bound)); }
    catch(...) { return true; }
}

bool ai_planning_off_day(const void* country) noexcept {
    if(!image || !country || !parallel_work_allowed()) return false;
    const auto* c=static_cast<const unsigned char*>(country);
    if(!country_is_ai(c,bound)) return false;
    return !cadence_day(load<std::uint32_t>(c+bound.country_id_offset),engine_day(image,bound),ai_cadence_days(c));
}

void enable_unmet_cadence(bool enabled) noexcept {
    unmet_enabled=enabled && bound.relation_flags.size && bound.unmet_cadence_days>bound.cadence_days;
}

std::int32_t engine_day(const unsigned char* base,const WeeklyAiLayout& layout) noexcept {
    const auto* state=load<const unsigned char*>(base+layout.game_state_global_rva);
    if(!state || layout.hours_per_day<=0) return -1;
    // The engine's CDate: hours since its epoch. Its own absolute-day helper is (date-epoch)/24 split into
    // year*360+day; for dates at or after the epoch that is the plain quotient (checked against it by the test).
    const std::int64_t hours=static_cast<std::int64_t>(load<std::int32_t>(state+layout.date_offset))-layout.date_epoch;
    if(hours<0) return -1;
    return static_cast<std::int32_t>(hours/layout.hours_per_day);
}

const unsigned char* country_by_id(const unsigned char* base,const WeeklyAiLayout& layout,std::uint32_t id) noexcept {
    // Same lookup the engine inlines in the country update (0xc7986f on 4.6.0): index = low 24 bits, then the
    // entry's object must carry the full id, so a recycled slot does not match.
    const auto* registry=load<const unsigned char*>(base+layout.country_registry_global_rva);
    if(!registry) return nullptr;
    const std::uint32_t index=id&0xffffffu;
    if(index>=load<std::uint32_t>(registry+layout.registry_count_offset)) return nullptr;
    const auto* entries=load<const unsigned char*>(registry+layout.registry_entries_offset);
    const auto* object=load<const unsigned char*>(entries+index*layout.registry_entry_stride+layout.registry_entry_object_offset);
    if(!object || load<std::uint32_t>(object+layout.country_id_offset)!=id) return nullptr;
    return object;
}

bool war_keeps_daily(const void* country) noexcept {
    const auto* c=static_cast<const unsigned char*>(country);
    return country_at_war(c,bound) && (!war_daily_test || war_daily_test(c));
}

void set_war_daily_test(WarDailyTest test) noexcept { war_daily_test=test; }

bool ai_cadence_skip(const void* country) noexcept {
    if(!image || !country || !parallel_work_allowed()) return false;
    const auto* c=static_cast<const unsigned char*>(country);
    if(!country_is_ai(c,bound) || war_keeps_daily(c)) return false;
    return !cadence_day(load<std::uint32_t>(c+bound.country_id_offset),engine_day(image,bound),ai_cadence_days(c));
}

bool ai_week_off_day(const void* country,bool allow_war) noexcept {
    if(!image || !country || !parallel_work_allowed()) return false;
    const auto* c=static_cast<const unsigned char*>(country);
    if(!country_is_ai(c,bound) || (!allow_war && war_keeps_daily(c))) return false;
    // Always the weekly cadence: ai_unmet_monthly's month is for planning, not for a ship's own daily state.
    return !cadence_day(load<std::uint32_t>(c+bound.country_id_offset),engine_day(image,bound),bound.cadence_days);
}

void configure_weekly_ai(const unsigned char* base,const WeeklyAiLayout& layout) noexcept {
    bound=layout;
    image=base;
}
std::uint64_t weekly_ai_skipped() noexcept { return skipped.load(std::memory_order_relaxed); }
std::uint64_t weekly_ai_passed() noexcept { return passed.load(std::memory_order_relaxed); }

namespace {
// The activity summary (feature_activity.hpp). weekly_ai: planning days skipped, and why a country AI planned. The
// reasons are worked out only on a day it plans, which runs the engine's whole planner anyway.
ActivityCounter weekly_activity{"weekly_ai", weekly_ai,
                                {{activity_work, "planning days skipped"},
                                 {activity_declined, "planned: its own day"},
                                 {activity_declined, "planned: a human's"},
                                 {activity_declined, "planned: at war, kept daily"},
                                 {activity_declined, "planned: no country or multiplayer"}}};
// ai_unmet_monthly: the skips the monthly cadence added on a day the weekly one would have planned, and the AI planning
// days kept weekly because the empire has met a human (in observer play nobody has).
ActivityCounter unmet_activity{"ai_unmet_monthly", ai_unmet_monthly,
                               {{activity_work, "planning days skipped beyond the week (unmet)"},
                                {activity_declined, "planned weekly: met a human"}}};

void count_planned(const unsigned char* country) noexcept {
    if(!country || !parallel_work_allowed()) { weekly_activity.add(4); return; }
    if(!country_is_ai(country,bound)) { weekly_activity.add(2); return; }
    if(war_keeps_daily(country)) { weekly_activity.add(3); return; }
    weekly_activity.add(1);
    if(unmet_enabled && ai_cadence_days(country)==bound.cadence_days) unmet_activity.add(1);
}
}

std::uintptr_t ai_planner_entry(void* ai) {
    const auto* object=static_cast<const unsigned char*>(ai);
    // Only a country AI is gated; the base planner may serve other AI classes, which run as before.
    if(image && object && load<const unsigned char*>(object)==image+bound.country_ai_vtable_rva) {
        const auto* country=country_by_id(image,bound,load<std::uint32_t>(object+bound.ai_country_offset));
        if(ai_cadence_skip(country)) {
            skipped.fetch_add(1,std::memory_order_relaxed);
            weekly_activity.add(0);
            if(unmet_enabled && cadence_day(load<std::uint32_t>(country+bound.country_id_offset),engine_day(image,bound),
                                            bound.cadence_days))
                unmet_activity.add(0);
            // The planner's last work, which the engine does every day: its week, month and year counters.
            auto* core=static_cast<unsigned char*>(ai);
            for(const auto& counter:bound.counters) {
                auto* days=reinterpret_cast<volatile std::int32_t*>(core+counter.offset);
                *days=*days-1;
                if(*days>0) continue;
                using Update=void(*)(void*);
                (*reinterpret_cast<const Update*>(load<const unsigned char*>(core)+counter.slot))(ai);
                *days=counter.reset;
            }
            // The value the country update returns when it does not plan today; every caller ignores it.
            return 1;
        }
        count_planned(country);
    }
    passed.fetch_add(1,std::memory_order_relaxed);
    return original_ai_planner(ai);
}
}
