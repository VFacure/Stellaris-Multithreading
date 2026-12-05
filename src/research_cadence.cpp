#include "research_cadence.hpp"
#include "feature_activity.hpp"
#include "game_epoch.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <limits>
#include <mutex>
#include <unordered_map>

namespace smt {
namespace {
// The activity summary (feature_activity.hpp): values kept from an earlier day of the week, values computed, and the
// calls left to the engine before the cache was asked. Slots 0 and 1 are read from the counts below.
void read_research_activity(std::uint64_t (&t)[activity_slots]) noexcept;
ActivityCounter research_activity{"research_cadence", research_cadence,
                                  {{activity_work, "values reused from earlier in the week"},
                                   {activity_other, "computed by the engine (nothing kept from this week)"},
                                   {activity_declined, "left to the engine (a breakdown asked, or an unknown category)"},
                                   {activity_declined, "left to the engine (not its country's own status)"}},
                                  &read_research_activity};
}
ResearchModifier original_research_modifier=nullptr;
namespace {
constexpr std::size_t maximum_categories=3;
// More statuses than any galaxy has countries; reaching it means stale keys from earlier saves, so start again.
constexpr std::size_t maximum_entries=8192;
constexpr std::int32_t never=std::numeric_limits<std::int32_t>::min();

// Written once by configure_research_cadence before the hook is enabled, then only read.
const unsigned char* image=nullptr;
WeeklyAiLayout weekly{};
ResearchCadenceLayout bound{};
bool hold_off_days=true;     // research_cadence itself; off when only research_split uses the hook
ResearchValueLookup split=nullptr;   // research_split hands back the values its pass computed

struct Kept {
    std::uint32_t country_id=0;
    std::int32_t day[maximum_categories]={never,never,never};
    std::int64_t value[maximum_categories]={};
};
// The daily tick asks from the main thread; the lock covers a tooltip or another thread asking at the same time.
std::mutex guard;
std::unordered_map<const void*,Kept> kept;
std::int32_t latest_day=never;
std::atomic<std::uint64_t> reused{0},computed{0};

template<class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }

// A date before the latest one seen means another save was loaded: nothing kept describes it. Neither does anything
// kept in another game epoch (game_epoch.hpp): a load or a new game may reuse a status object's address.
std::uint64_t kept_epoch=0;
void forget_if_rewound(std::int32_t today) {
    game_day_key_of(today);
    const std::uint64_t epoch=game_epoch();
    if(today<latest_day || kept.size()>=maximum_entries || epoch!=kept_epoch) kept.clear();
    latest_day=today;
    kept_epoch=epoch;
}
}

void configure_research_cadence(const unsigned char* base,const WeeklyAiLayout& weekly_layout,const ResearchCadenceLayout& layout,
                                bool cadence,ResearchValueLookup ahead) noexcept {
    weekly=weekly_layout;
    bound=layout;
    hold_off_days=cadence;
    split=ahead;
    image=base;
}
std::uint64_t research_cadence_reused() noexcept { return reused.load(std::memory_order_relaxed); }
std::uint64_t research_cadence_computed() noexcept { return computed.load(std::memory_order_relaxed); }

std::int64_t* research_modifier_entry(void* status,std::int64_t* out,std::uint8_t category,void* breakdown) {
    const auto* object=static_cast<const unsigned char*>(status);
    if(!image || !object || !out || breakdown || category>=bound.categories || category>=maximum_categories) {
        research_activity.add(2);
        return original_research_modifier(status,out,category,breakdown);
    }
    // Only the status embedded in its own country is cached: its owner pointer must lead back to it.
    const auto* country=load<const unsigned char*>(object+bound.owner_offset);
    const std::int32_t today=engine_day(image,weekly);
    if(!country || country+bound.status_offset!=object || today<0) {
        research_activity.add(3);
        return original_research_modifier(status,out,category,breakdown);
    }
    const std::uint32_t id=load<std::uint32_t>(country+weekly.country_id_offset);
    if(hold_off_days && ai_cadence_skip(country)) {
        std::lock_guard<std::mutex> lock(guard);
        forget_if_rewound(today);
        const auto found=kept.find(status);
        if(found!=kept.end() && found->second.country_id==id) {
            const std::int32_t day=found->second.day[category];
            // Kept on an earlier day of this week. A value a week old or older is past the empire's own weekday.
            if(day!=never && day<=today && today-day<static_cast<std::int32_t>(weekly.cadence_days)) {
                *out=found->second.value[category];
                reused.fetch_add(1,std::memory_order_relaxed);
                return out;
            }
        }
    }
    std::int64_t* result=out;
    if(!split || !split(status,id,today,category,out)) {
        result=original_research_modifier(status,out,category,breakdown);
        computed.fetch_add(1,std::memory_order_relaxed);
    }
    std::lock_guard<std::mutex> lock(guard);
    forget_if_rewound(today);
    Kept& entry=kept[status];
    if(entry.country_id!=id) entry=Kept{id};
    entry.day[category]=today;
    entry.value[category]=*result;
    return result;
}
}

namespace smt {
namespace {
void read_research_activity(std::uint64_t (&t)[activity_slots]) noexcept {
    t[0] = research_cadence_reused();
    t[1] = research_cadence_computed();
}
}
}
