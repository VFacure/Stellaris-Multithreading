#include "weekly_ai.hpp"
#include "parallel_guard.hpp"
#include <atomic>

namespace smt {
AiPlanner original_ai_planner=nullptr;
namespace {
// Written once by configure_weekly_ai before the hook is enabled, then only read.
const unsigned char* image=nullptr;
WeeklyAiLayout bound{};
std::atomic<std::uint64_t> skipped{0},passed{0};

template<class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }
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

bool ai_cadence_skip(const void* country) noexcept {
    if(!image || !country || !parallel_work_allowed()) return false;
    const auto* c=static_cast<const unsigned char*>(country);
    if(!country_is_ai(c,bound) || country_at_war(c,bound)) return false;
    return !cadence_day(load<std::uint32_t>(c+bound.country_id_offset),engine_day(image,bound),bound.cadence_days);
}

void configure_weekly_ai(const unsigned char* base,const WeeklyAiLayout& layout) noexcept {
    bound=layout;
    image=base;
}
std::uint64_t weekly_ai_skipped() noexcept { return skipped.load(std::memory_order_relaxed); }
std::uint64_t weekly_ai_passed() noexcept { return passed.load(std::memory_order_relaxed); }

std::uintptr_t ai_planner_entry(void* ai) {
    const auto* object=static_cast<const unsigned char*>(ai);
    // Only a country AI is gated; the base planner may serve other AI classes, which run as before.
    if(image && object && load<const unsigned char*>(object)==image+bound.country_ai_vtable_rva) {
        const auto* country=country_by_id(image,bound,load<std::uint32_t>(object+bound.ai_country_offset));
        if(ai_cadence_skip(country)) {
            skipped.fetch_add(1,std::memory_order_relaxed);
            // The value the country update returns when it does not plan today; every caller ignores it.
            return 1;
        }
    }
    passed.fetch_add(1,std::memory_order_relaxed);
    return original_ai_planner(ai);
}
}
