#include "mega_afford_cache.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <atomic>

namespace smt {
MegaCanAfford original_mega_can_afford = nullptr;
MegaFindBest original_mega_find_best = nullptr;

namespace {
// Per thread, plain data only (the DLL is loaded into a running process). A search asks about a handful of
// megastructure types for one country; a full cache simply stops caching, and every further call asks the engine.
constexpr int capacity = 32;
struct Answer { const void* type; const void* country; bool result; };
thread_local int search_depth = 0;
thread_local int used = 0;
thread_local Answer answers[capacity];
std::atomic<std::uint64_t> cached{0}, computed{0};

struct SearchScope {
    SearchScope() noexcept { ++search_depth; }
    ~SearchScope() { if (--search_depth == 0) used = 0; }
    SearchScope(const SearchScope&) = delete;
    SearchScope& operator=(const SearchScope&) = delete;
};
}

bool mega_afford_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& l = build.mega_afford_cache;
    return l.can_afford.size && l.find_best.size && l.can_afford.rva != l.find_best.rva &&
           expected_code(base + l.can_afford.rva, l.can_afford.size, l.can_afford.sha256) &&
           expected_code(base + l.find_best.rva, l.find_best.size, l.find_best.sha256);
}

void configure_mega_afford_cache() noexcept {
    cached = 0;
    computed = 0;
}

namespace {
// The activity summary (feature_activity.hpp): answers reused inside a placement search, answers computed there, and
// the calls outside a search (or asking why) left to the engine. Slots 0 and 1 are read from the counts below.
void read_mega_activity(std::uint64_t (&t)[activity_slots]) noexcept;
ActivityCounter mega_activity{"mega_afford_cache", mega_afford_cache,
                              {{activity_work, "affordability answers reused"},
                               {activity_other, "computed in a search"},
                               {activity_declined, "left to the engine (outside a search, or a reason asked)"}},
                              &read_mega_activity};
}

bool mega_can_afford_entry(const void* type, const void* country, void* why) {
    // search_depth is the calling thread's. The worker pool's threads that score a search's systems for mega_scores are
    // inside no search of their own, so their calls always ask the engine.
    if (search_depth == 0 || why) {
        mega_activity.add(2);
        return original_mega_can_afford(type, country, why);
    }
    for (int i = 0; i < used; ++i)
        if (answers[i].type == type && answers[i].country == country) {
            cached.fetch_add(1, std::memory_order_relaxed);
            return answers[i].result;
        }
    const bool result = original_mega_can_afford(type, country, why);
    computed.fetch_add(1, std::memory_order_relaxed);
    if (used < capacity) answers[used++] = {type, country, result};
    return result;
}

void* mega_find_best_entry(void* a, void* b, void* c, void* d, void* e, void* f, void* g) {
    SearchScope scope;
    return original_mega_find_best(a, b, c, d, e, f, g);
}

std::uint64_t mega_afford_cached() noexcept { return cached.load(std::memory_order_relaxed); }
std::uint64_t mega_afford_computed() noexcept { return computed.load(std::memory_order_relaxed); }
}

namespace smt {
namespace {
void read_mega_activity(std::uint64_t (&t)[activity_slots]) noexcept {
    t[0] = mega_afford_cached();
    t[1] = mega_afford_computed();
}
}
}
