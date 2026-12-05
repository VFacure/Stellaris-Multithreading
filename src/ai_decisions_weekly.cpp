#include "ai_decisions_weekly.hpp"
#include "feature_activity.hpp"
#include "parallel_guard.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstring>

namespace smt {
DecisionPlanner original_decision_planner=nullptr;
namespace {
// Written once by configure_ai_decisions_weekly before the hook is enabled, then only read.
const unsigned char* image=nullptr;
WeeklyAiLayout weekly{};
AiDecisionsLayout bound{};
std::atomic<std::uint64_t> held{0},passed{0};

template<class T> T load(const unsigned char* at) noexcept { T value; std::memcpy(&value,at,sizeof value); return value; }

// The activity summary (feature_activity.hpp): weighings held to the planning day, and why one ran. The reasons are
// worked out only when the planner runs anyway.
ActivityCounter decisions_activity{"ai_decisions_weekly", Feature2::ai_decisions_weekly,
                                   {{activity_work, "decision weighings held to the planning day"},
                                    {activity_declined, "weighed: its planning day"},
                                    {activity_declined, "weighed: a human's"},
                                    {activity_declined, "weighed: no country or multiplayer"}}};

void count_weighed(const unsigned char* country) noexcept {
    if(!country || !parallel_work_allowed()) decisions_activity.add(3);
    else if(!country_is_ai(country,weekly)) decisions_activity.add(2);
    else decisions_activity.add(1);
}
}

bool decision_call_matches(const unsigned char* base,const AiDecisionsLayout& layout) noexcept {
    if(!base || !layout.call_site || !layout.planner.size) return false;
    const unsigned char* at=base+layout.call_site;
    const auto displacement=load<std::int32_t>(at+1);
    return at[0]==0xe8 && layout.call_site+5+static_cast<std::intptr_t>(displacement)==static_cast<std::intptr_t>(layout.planner.rva);
}

void configure_ai_decisions_weekly(const unsigned char* base,const WeeklyAiLayout& w,const AiDecisionsLayout& layout) noexcept {
    weekly=w;
    bound=layout;
    image=base;
}

const unsigned char* decision_country(void* minister) noexcept {
    if(!image || !minister) return nullptr;
    using CountryOf=const unsigned char*(*)(void* minister);
    const auto country_of=reinterpret_cast<CountryOf>(reinterpret_cast<std::uintptr_t>(image+bound.country_of.rva));
    const unsigned char* country=country_of(minister);
    if(!country) return nullptr;
    // The getter answers a placeholder object for a stale id; only the registry's own object under its id counts.
    return country_by_id(image,weekly,load<std::uint32_t>(country+weekly.country_id_offset))==country?country:nullptr;
}

std::uint64_t ai_decisions_held() noexcept { return held.load(std::memory_order_relaxed); }
std::uint64_t ai_decisions_passed() noexcept { return passed.load(std::memory_order_relaxed); }

void decision_planner_entry(void* minister) {
    const unsigned char* country=decision_country(minister);
    if(ai_planning_off_day(country)) {
        held.fetch_add(1,std::memory_order_relaxed);
        decisions_activity.add(0);
        return;
    }
    count_weighed(country);
    passed.fetch_add(1,std::memory_order_relaxed);
    original_decision_planner(minister);
}
}
