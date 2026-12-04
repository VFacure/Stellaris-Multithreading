#include "modifier_coalesce.hpp"
#include "feature_activity.hpp"
#include "game_epoch.hpp"
#include "modifier_cascade_gate.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace smt {
namespace {
// Written by configure_modifier_coalesce before the gate's hook is enabled; read-only afterwards.
const unsigned char* image = nullptr;
WeeklyAiLayout weekly{};
std::size_t node_offsets[cascade_gate_max_sites] = {};
std::size_t site_count = 0;

struct Settled { std::int32_t day; std::uint64_t content; };
std::mutex lock;
std::unordered_map<const void*, Settled> settled;  // by node address; read only for a node the engine handed over
// The game epoch the settlements belong to (game_epoch.hpp): another game state may reuse a node's address, so the
// map is emptied when the epoch moves.
std::uint64_t settled_epoch = 0;
void forget_other_games(std::uint64_t epoch) {
    if (epoch != settled_epoch) { settled.clear(); settled_epoch = epoch; }
}
constexpr std::size_t prune_above = 4096;
constexpr std::int32_t prune_age_days = 30;

std::atomic<std::uint64_t> deferred_count{0}, settled_count{0}, caught_up_count{0};

template <class Value> Value read(const unsigned char* at) noexcept {
    Value value;
    std::memcpy(&value, at, sizeof value);
    return value;
}

// The AI country the node is embedded in at held site `site`, or nullptr (human, not in the registry, unbound).
const unsigned char* ai_country_of(const void* node, std::size_t site) noexcept {
    if (!image || site >= site_count) return nullptr;
    const auto* country = static_cast<const unsigned char*>(node) - node_offsets[site];
    if (country_by_id(image, weekly, read<std::uint32_t>(country + weekly.country_id_offset)) != country) return nullptr;
    return country_is_ai(country, weekly) ? country : nullptr;
}
}

std::size_t coalesce_node_offset(const unsigned char* code, std::size_t size, std::size_t site) noexcept {
    // ... ; <set rbx> ; [up to 32 bytes] ; mov rcx,rbx (48 8b cb) ; call cascade (e8, at `site`)
    if (!code || site < 3 || site + 5 > size || code[site] != 0xe8 || std::memcmp(code + site - 3, "\x48\x8b\xcb", 3))
        return 0;
    const std::size_t floor = site > 48 ? site - 48 : 0;
    for (std::size_t at = site - 3; at-- > floor;) {
        // lea rbx,[rcx+imm32] = 48 8d 99 imm32 ; add rbx,imm32 = 48 81 c3 imm32
        if (at + 7 > site - 3) continue;
        if (code[at] == 0x48 && ((code[at + 1] == 0x8d && code[at + 2] == 0x99) || (code[at + 1] == 0x81 && code[at + 2] == 0xc3))) {
            const auto offset = read<std::int32_t>(code + at + 3);
            return offset > 0 && offset < 0x100000 ? static_cast<std::size_t>(offset) : 0;
        }
    }
    return 0;
}

bool configure_modifier_coalesce(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& gate = build.modifier_cascade_gate;
    if (!base || !gate.site_count || gate.site_count > cascade_gate_max_sites) return false;
    std::size_t offsets[cascade_gate_max_sites] = {};
    for (std::size_t i = 0; i < gate.site_count; ++i) {
        const Routine& routine = gate.sites[i].routine;
        offsets[i] = coalesce_node_offset(base + routine.rva, routine.size, gate.sites[i].site - routine.rva);
        if (!offsets[i]) return false;
    }
    std::memcpy(node_offsets, offsets, sizeof offsets);
    site_count = gate.site_count;
    weekly = build.weekly_ai;
    image = base;
    static const CascadeCoalescer coalescer{&coalesce_defer, &coalesce_settle};
    cascade_gate_coalescer = &coalescer;
    return true;
}

bool coalesce_defer(const void* node, std::size_t site) noexcept {
    if (!ai_country_of(node, site)) return false;
    const std::int32_t today = engine_day(image, weekly);
    if (today < 0) return false;
    game_day_key_of(today);
    const std::uint64_t epoch = game_epoch();
    {
        const std::lock_guard<std::mutex> guard(lock);
        forget_other_games(epoch);
        const auto found = settled.find(node);
        if (found == settled.end() || found->second.day != today) return false;
    }
    deferred_count.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool coalesce_settle(const void* node, std::size_t site, bool same, bool readable, std::uint64_t after) noexcept {
    if (!ai_country_of(node, site)) return same;
    const std::int32_t today = engine_day(image, weekly);
    game_day_key_of(today);
    const std::uint64_t epoch = game_epoch();
    const std::lock_guard<std::mutex> guard(lock);
    forget_other_games(epoch);
    if (!readable || today < 0) {
        settled.erase(node);
        return same;
    }
    const auto found = settled.find(node);
    const bool behind = same && found != settled.end() && found->second.content != after;
    if (settled.size() > prune_above) {
        for (auto it = settled.begin(); it != settled.end();)
            it = (today - it->second.day > prune_age_days || it->second.day > today) ? settled.erase(it) : std::next(it);
    }
    settled[node] = Settled{today, after};
    settled_count.fetch_add(1, std::memory_order_relaxed);
    if (behind) caught_up_count.fetch_add(1, std::memory_order_relaxed);
    return same && !behind;
}

void reset_modifier_coalesce() noexcept {
    const std::lock_guard<std::mutex> guard(lock);
    cascade_gate_coalescer = nullptr;
    settled.clear();
    image = nullptr;
    site_count = 0;
}

CoalesceCounts coalesce_counts() noexcept {
    return {deferred_count.load(std::memory_order_relaxed), settled_count.load(std::memory_order_relaxed),
            caught_up_count.load(std::memory_order_relaxed)};
}
}

// The activity summary's view of the counts above (feature_activity.hpp).
namespace {
void read_coalesce_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    const smt::CoalesceCounts c = smt::coalesce_counts();
    t[0] = c.deferred;
    t[1] = c.settled;
    t[2] = c.caught_up;
}
smt::ActivityCounter coalesce_activity{"modifier_coalesce", smt::modifier_coalesce,
                                       {{smt::activity_work, "invalidations left to today's rebuild"},
                                        {smt::activity_other, "first rebuilds of the day"},
                                        {smt::activity_other, "children caught up"}},
                                       &read_coalesce_activity};
}
