#include "threat_cache.hpp"
#include "engine_caller.hpp"
#include "build_guard.hpp"
#include "game_epoch.hpp"
#include "parallel_guard.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstring>
#include "feature_activity.hpp"

namespace smt {
ThreatSum original_threat_sum = nullptr;

namespace {
// Written once by configure_threat_cache before the hook is enabled, then only read.
const unsigned char* image = nullptr;
WeeklyAiLayout weekly{};
ThreatCacheLayout bound{};
std::atomic<std::uint64_t> hits{0}, misses{0}, passed{0};

template <class T> T load(const unsigned char* at) noexcept { T v; std::memcpy(&v, at, sizeof v); return v; }

// One thread's table: direct-mapped, every entry stamped with its day key (game_epoch.hpp: the day and the game state),
// so neither a new day nor another game state needs clearing. 0 marks an empty entry.
struct Entry { std::int64_t day; std::uint32_t system, country; std::int32_t mode; std::int64_t value; };
constexpr std::size_t table_size = 8192;  // 192 KB per thread: a day's AI keys (systems x AI empires x modes) mostly fit
thread_local Entry table[table_size]{};

std::size_t slot(std::uint32_t system, std::uint32_t country, std::int32_t mode) noexcept {
    // Every part of the key goes through the multiply, so keys that differ anywhere spread over the whole table.
    std::uint64_t h = (static_cast<std::uint64_t>(system) << 32 | country) ^ (static_cast<std::uint32_t>(mode) * 0xc2b2ae3d27d4eb4full);
    h *= 0x9e3779b97f4a7c15ull;
    h ^= h >> 29;
    h *= 0xbf58476d1ce4e5b9ull;
    return static_cast<std::size_t>(h >> 51) & (table_size - 1);
}

bool reviewed_site(std::uintptr_t caller) noexcept {
    const std::uintptr_t rva = caller - reinterpret_cast<std::uintptr_t>(image);
    for (std::uint32_t i = 0; i < bound.site_count; ++i)
        // A call returns to its site plus the five bytes of its `call rel32`.
        if (rva == bound.sites[i].site + 5) return true;
    return false;
}
}

bool threat_cache_match(const unsigned char* base, const ThreatCacheLayout& l, std::uint64_t features2) noexcept {
    if (!(features2 & bit(Feature2::ai_threat_day_cache))) return true;
    if (!l.threat.size || !l.site_count || l.site_count > threat_site_capacity || !l.system_id_offset ||
        !expected_code(base + l.threat.rva, l.threat.size, l.threat.sha256))
        return false;
    for (std::uint32_t i = 0; i < l.site_count; ++i) {
        const ThreatSite& s = l.sites[i];
        std::int32_t rel; std::memcpy(&rel, s.original + 1, 4);
        if (s.original[0] != 0xe8 || static_cast<std::int64_t>(s.site + 5) + rel != static_cast<std::int64_t>(l.threat.rva) ||
            // No cached site may be the script trigger's call: a script always gets the engine's answer of the moment.
            s.site < s.routine.rva || s.site + 5 > s.routine.rva + s.routine.size || s.site == l.trigger_site ||
            !expected_code(base + s.routine.rva, s.routine.size, s.routine.sha256) ||
            std::memcmp(base + s.site, s.original, 5) != 0)
            return false;
    }
    return true;
}

void configure_threat_cache(const unsigned char* base, const WeeklyAiLayout& w, const ThreatCacheLayout& l) noexcept {
    weekly = w;
    bound = l;
    image = base;
}

std::int64_t* threat_sum(std::int64_t* out, void* system, void* country, std::int32_t mode, std::uintptr_t caller) {
    if (!image || !out || !system || !country || !reviewed_site(caller) || !parallel_work_allowed() ||
        !country_is_ai(static_cast<const unsigned char*>(country), weekly)) {
        passed.fetch_add(1, std::memory_order_relaxed);
        return original_threat_sum(out, system, country, mode);
    }
    const std::int64_t day = game_day_key(image, weekly);
    // A day key of 0 marks an empty entry, and game_day_key gives 0 while no game day is known: nothing is kept then.
    if (!day) return original_threat_sum(out, system, country, mode);
    const auto s = load<std::uint32_t>(static_cast<const unsigned char*>(system) + bound.system_id_offset);
    const auto c = load<std::uint32_t>(static_cast<const unsigned char*>(country) + weekly.country_id_offset);
    Entry& e = table[slot(s, c, mode)];
    if (e.day == day && e.system == s && e.country == c && e.mode == mode) {
        *out = e.value;
        hits.fetch_add(1, std::memory_order_relaxed);
        return out;
    }
    std::int64_t* result = original_threat_sum(out, system, country, mode);
    e = Entry{day, s, c, mode, *result};
    misses.fetch_add(1, std::memory_order_relaxed);
    return result;
}

std::int64_t* threat_sum_entry(std::int64_t* out, void* system, void* country, std::int32_t mode) {
    return threat_sum(out, system, country, mode, reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0))));
}

std::size_t threat_cache_slot(std::uint32_t system_id, std::uint32_t country_id, std::int32_t mode) noexcept {
    return slot(system_id, country_id, mode);
}

std::uint64_t threat_cache_hits() noexcept { return hits.load(std::memory_order_relaxed); }
std::uint64_t threat_cache_misses() noexcept { return misses.load(std::memory_order_relaxed); }
}

// The 30-day activity summary (feature_activity.hpp): the cache's own counts.
namespace smt {
namespace {
void read_threat_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    out[0] = hits.load(std::memory_order_relaxed);
    out[1] = misses.load(std::memory_order_relaxed);
    out[2] = passed.load(std::memory_order_relaxed);
}
ActivityCounter threat_activity{"ai_threat_day_cache", Feature2::ai_threat_day_cache,
                                {{activity_work, "answered from the day's memory"}, {activity_work, "computed and kept"},
                                 {activity_declined, "another call site, a human country or multiplayer"}},
                                &read_threat_activity};
}
}
