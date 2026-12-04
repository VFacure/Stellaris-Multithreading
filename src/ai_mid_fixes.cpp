#include "ai_mid_fixes.hpp"
#include "feature_activity.hpp"
#include "game_epoch.hpp"
#include "build_guard.hpp"
#include "smt_api.hpp"
#include "weekly_ai.hpp"
#include <atomic>
#include <cstring>
#include <iterator>
#include <mutex>
#include <unordered_map>

namespace smt {
BuildStation original_build_station = nullptr;
WarScore original_war_score = nullptr;

namespace {
// Written once by configure_ai_mid_fixes before any hook is written, then only read.
const unsigned char* image = nullptr;
WeeklyAiLayout weekly{};
AiMidFixesLayout bound{};
std::atomic<std::uint64_t> released{0}, widened{0}, raised{0}, refused{0}, refreshes{0};

template <class T> T load(const unsigned char* at) noexcept { T v; std::memcpy(&v, at, sizeof v); return v; }

// How long each fleet has been seen without work, by fleet id.
class IdleSpans {
public:
    // Notes the fleet as idle on `day` and returns for how many days it has been. A fleet not seen for more than `gap`
    // days, or seen on an earlier day than last time (a loaded save), starts again; so does every fleet when the game
    // epoch has moved (game_epoch.hpp: another game state may reuse the id).
    std::int64_t seen(std::uint32_t id, std::int64_t day, std::int64_t gap) {
        game_day_key_of(static_cast<std::int32_t>(day));
        const std::uint64_t epoch = game_epoch();
        std::lock_guard<std::mutex> lock(lock_);
        if (epoch != epoch_) { spans_.clear(); epoch_ = epoch; }
        if (spans_.size() > 4096)
            for (auto it = spans_.begin(); it != spans_.end();)
                it = (day < it->second.last || day - it->second.last > gap) ? spans_.erase(it) : std::next(it);
        auto& span = spans_.try_emplace(id, Span{day, day}).first->second;
        if (day < span.last || day - span.last > gap) span.first = day;
        span.last = day;
        return day - span.first;
    }
    void forget(std::uint32_t id) { std::lock_guard<std::mutex> lock(lock_); spans_.erase(id); }
    void clear() { std::lock_guard<std::mutex> lock(lock_); spans_.clear(); }
private:
    struct Span { std::int64_t first, last; };
    std::mutex lock_;
    std::unordered_map<std::uint32_t, Span> spans_;
    std::uint64_t epoch_ = 0;
};
IdleSpans colony_spans, construction_spans;

// The quarter of the distance penalty this thread's searches use: 4 (all of it) outside a widened BuildStation call.
thread_local int penalty_quarters = 4;

std::int64_t penalty() noexcept {
    const auto value = load<std::int64_t>(image + bound.penalty_rva);
    return penalty_quarters >= 4 ? value : value * penalty_quarters / 4;
}

bool site_matches(const unsigned char* base, const MidSite& site) noexcept {
    return site.length >= mid_hook_min_length && site.length <= mid_hook_max_length && site.routine.size &&
           site.site >= site.routine.rva && site.site + site.length <= site.routine.rva + site.routine.size &&
           expected_code(base + site.routine.rva, site.routine.size, site.routine.sha256) &&
           std::memcmp(base + site.site, site.original, site.length) == 0;
}

MidHookSpec spec_for(unsigned char* base, const MidSite& site, MidHandler handler) noexcept {
    MidHookSpec spec;
    spec.site = base + site.site;
    spec.length = site.length;
    spec.original = site.original;
    spec.handler = handler;
    return spec;
}
}

bool ai_mid_fixes_match(const unsigned char* base, const AiMidFixesLayout& l, std::uint64_t features) noexcept {
    if ((features & ai_colony_ships) && !site_matches(base, l.colony)) return false;
    if ((features & ai_construction_ships) &&
        (!expected_code(base + l.build_station.rva, l.build_station.size, l.build_station.sha256) || !site_matches(base, l.loads[0]) ||
         !site_matches(base, l.loads[1]) || l.load_registers[0] != MidContext::r10 || l.load_registers[1] != MidContext::r8))
        return false;
    if ((features & ai_boss_threat_floor) &&
        (!site_matches(base, l.boss) || !expected_code(base + l.power_getter.rva, l.power_getter.size, l.power_getter.sha256)))
        return false;
    if ((features & ai_opportunist_wars) && !site_matches(base, l.opportunist)) return false;
    if (features & ai_war_plan_check) {
        for (const Routine* r : {&l.war_score, &l.action_factory, &l.action_destroy, &l.action_init, &l.action_possible})
            if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
        if (!site_matches(base, l.war_refresh)) return false;
        // The declare-war vtable must name the reviewed routines (its slots hold the image's relocated addresses).
        const auto* vtable = base + l.declare_war_vtable_rva;
        const auto slot = [&](std::size_t offset) { return load<std::uint64_t>(vtable + offset); };
        if (slot(0) != reinterpret_cast<std::uint64_t>(base + l.action_destroy.rva) ||
            slot(0x38) != reinterpret_cast<std::uint64_t>(base + l.action_init.rva) ||
            slot(0x50) != reinterpret_cast<std::uint64_t>(base + l.action_possible.rva))
            return false;
    }
    return true;
}

void configure_ai_mid_fixes(const unsigned char* base, const WeeklyAiLayout& w, const AiMidFixesLayout& layout) noexcept {
    weekly = w;
    bound = layout;
    image = base;
}

std::size_t ai_mid_fix_specs(unsigned char* base, const AiMidFixesLayout& l, std::uint64_t features, MidHookSpec* out) noexcept {
    std::size_t n = 0;
    if (features & ai_colony_ships) out[n++] = spec_for(base, l.colony, &colony_idle_handler);
    if (features & ai_construction_ships) {
        out[n++] = spec_for(base, l.loads[0], &outpost_penalty_handler);
        out[n++] = spec_for(base, l.loads[1], &station_penalty_handler);
    }
    if (features & ai_boss_threat_floor) {
        out[n] = spec_for(base, l.boss, &boss_threat_handler);
        out[n].continuations[0] = base + l.boss_resume;
        ++n;
    }
    if (features & ai_opportunist_wars) {
        out[n] = spec_for(base, l.opportunist, &opportunist_handler);
        out[n].continuations[0] = base + l.opportunist_join;
        ++n;
    }
    if (features & ai_war_plan_check) out[n++] = spec_for(base, l.war_refresh, &war_refresh_handler);
    return n;
}

namespace {
// The activity summary (feature_activity.hpp): each fix's work, and the chances it had (its site ran).
ActivityCounter colony_activity{"ai_colony_ships", ai_colony_ships,
                                {{activity_work, "idle colony ships not counted"},
                                 {activity_other, "colony ship counts checked"}}};
ActivityCounter construction_activity{"ai_construction_ships", ai_construction_ships,
                                      {{activity_work, "station searches with a smaller penalty"},
                                       {activity_other, "station searches"}}};
ActivityCounter boss_activity{"ai_boss_threat_floor", ai_boss_threat_floor,
                              {{activity_work, "boss estimates raised to the fleet power"},
                               {activity_other, "boss estimates checked"}}};
ActivityCounter opportunist_activity{"ai_opportunist_wars", ai_opportunist_wars,
                                     {{activity_work, "weighings with the target's enemies counted"},
                                      {activity_other, "weighings with nothing to add (not an opportunist, no war)"}}};
ActivityCounter war_plan_activity{"ai_war_plan_check", ai_war_plan_check,
                                  {{activity_work, "war plans scored 0 (declaring not possible)"},
                                   {activity_work, "strategic refreshes asked"},
                                   {activity_other, "war scores checked"}}};
}

// The run: mov eax,[rdi+ships] (rdi the colony fleet). Flags are not touched, as by the mov.
void colony_idle_handler(MidContext& c) noexcept {
    const auto* fleet = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rdi]);
    const auto ships = load<std::uint32_t>(fleet + bound.ships_offset);
    c.gpr[MidContext::rax] = ships;
    const std::int32_t day = engine_day(image, weekly);
    if (day < 0 || !ships) return;
    colony_activity.add(1);
    try {
        if (colony_spans.seen(load<std::uint32_t>(fleet + bound.fleet_id_offset), day, colony_idle_gap) >= colony_idle_days) {
            c.gpr[MidContext::rax] = 0;
            released.fetch_add(1, std::memory_order_relaxed);
            colony_activity.add(0);
        }
    } catch (...) {}  // no memory for the span: the engine's count
}

// The runs: mov r10,[rip+penalty] / mov r8,[rip+penalty].
void outpost_penalty_handler(MidContext& c) noexcept { c.gpr[MidContext::r10] = static_cast<std::uint64_t>(penalty()); }
void station_penalty_handler(MidContext& c) noexcept { c.gpr[MidContext::r8] = static_cast<std::uint64_t>(penalty()); }

// The run: mov [r14],rax ; jmp epilogue (rax the estimate, rbx the fleet; both in the engine's 2^15 fixed point).
void boss_threat_handler(MidContext& c) noexcept {
    auto estimate = static_cast<std::int64_t>(c.gpr[MidContext::rax]);
    const auto cached = load<std::int64_t>(reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbx]) + bound.cached_power_offset);
    boss_activity.add(1);
    if (estimate < cached) {
        estimate = cached;
        raised.fetch_add(1, std::memory_order_relaxed);
        boss_activity.add(0);
    }
    c.gpr[MidContext::rax] = static_cast<std::uint64_t>(estimate);
    std::memcpy(reinterpret_cast<unsigned char*>(c.gpr[MidContext::r14]), &estimate, sizeof estimate);
}

namespace {
// The object a registry global holds for `id`, as the engine looks it up: index = low 24 bits, then the full id.
const unsigned char* registry_object(std::uintptr_t global_rva, std::uint32_t id, std::size_t id_offset) noexcept {
    const auto* db = load<const unsigned char*>(image + global_rva);
    if (!db) return nullptr;
    const std::uint32_t index = id & 0xffffffu;
    if (index >= load<std::uint32_t>(db + 0x20)) return nullptr;
    const auto* object = load<const unsigned char*>(load<const unsigned char*>(db + 0x18) + index * 16 + 8);
    return object && load<std::uint32_t>(object + id_offset) == id ? object : nullptr;
}

// The engine's half power: (power << 15) / 65536, rounded towards zero.
std::int64_t half_power(const unsigned char* country) noexcept {
    const auto v = static_cast<std::int64_t>(static_cast<std::uint64_t>(load<std::int64_t>(country + bound.power)) << 15);
    return (v + (v < 0 ? 0xffff : 0)) >> 16;
}
}

std::int64_t opportunist_power(const unsigned char* our, const unsigned char* target) noexcept {
    const auto* personality = load<const unsigned char*>(our + bound.personality);
    const auto wars = load<std::int32_t>(target + bound.war_count);
    if (!personality || !personality[bound.opportunist_flag] || wars <= 0) return 0;
    const auto* war_ids = load<const std::uint32_t*>(target + bound.wars);
    const auto target_id = load<std::uint32_t>(target + bound.country_id), our_id = load<std::uint32_t>(our + bound.country_id);
    const auto* null_country = load<const unsigned char*>(image + bound.null_country_rva);
    std::int64_t sum = 0;
    for (std::int32_t w = 0; w < wars; ++w) {
        const auto* war = registry_object(bound.war_db_rva, war_ids[w], bound.war_id);
        if (!war) continue;  // a war the registry does not hold has no sides
        const auto side = [&](std::size_t base, std::int32_t& n) {
            n = load<std::int32_t>(war + base + 0x14);
            return load<const unsigned char*>(war + base + 8);
        };
        std::int32_t n = 0;
        const auto* attackers = side(bound.attackers, n);
        bool target_attacks = false;
        for (std::int32_t i = 0; i < n && !target_attacks; ++i)
            target_attacks = load<std::uint32_t>(attackers + i * bound.member_stride + bound.member_id) == target_id;
        const auto* enemies = side(target_attacks ? bound.defenders : bound.attackers, n);
        for (std::int32_t i = 0; i < n; ++i) {
            const auto id = load<std::uint32_t>(enemies + i * bound.member_stride + bound.member_id);
            if (id == our_id) continue;
            const auto* country = registry_object(bound.country_db_rva, id, bound.country_id);
            if (const auto* counted = country ? country : null_country) sum += half_power(counted);
        }
    }
    return sum;
}

// The run: mov r11,[rbp+target] ; cmp dword [r11+war count],0 ; the pass follows. The handler sets r11 as the run
// would, adds its sum to rdi and continues at the join; rsi, r9, r10 and rbx already hold what the join reads.
void opportunist_handler(MidContext& c) noexcept {
    const auto* target = load<const unsigned char*>(reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbp]) + bound.target_slot);
    c.gpr[MidContext::r11] = reinterpret_cast<std::uint64_t>(target);
    const auto* our = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::r14]);
    if (our && target) {
        const std::int64_t added = opportunist_power(our, target);
        c.gpr[MidContext::rdi] += static_cast<std::uint64_t>(added);
        opportunist_activity.add(added ? 0 : 1);
    }
}

// The run: xor eax,[rdi+flags] ; and eax,preparing ; xor [rdi+flags],eax (eax: the wanted bit, rdi: the AI). The
// flags it leaves are dead (tools/ai_mid_fixes.py); eax is zero-extended as by the 32-bit operations.
void war_refresh_handler(MidContext& c) noexcept {
    auto* flags = reinterpret_cast<unsigned char*>(c.gpr[MidContext::rdi]) + bound.ai_flags;
    const auto before = load<std::uint32_t>(flags);
    const std::uint32_t changed = (static_cast<std::uint32_t>(c.gpr[MidContext::rax]) ^ before) & bound.preparing_bit;
    std::uint32_t after = before ^ changed;
    if ((changed & bound.preparing_bit) && !(after & bound.preparing_bit) && !(after & bound.need_refresh_bit)) {
        after |= bound.need_refresh_bit;
        refreshes.fetch_add(1, std::memory_order_relaxed);
        war_plan_activity.add(1);
    }
    std::memcpy(flags, &after, sizeof after);
    c.gpr[MidContext::rax] = changed;
}

std::int64_t* war_score_entry(void* minister, std::int64_t* score, const unsigned char* relation, bool* truce,
                              const unsigned char* attacker, void* war_data) {
    std::int64_t* result = original_war_score(minister, score, relation, truce, attacker, war_data);
    if (!image || !score || *score <= 0 || !relation || !attacker) return result;
    const auto* defender = registry_object(bound.war_country_db_rva, load<std::uint32_t>(relation + bound.relation_country),
                                           bound.war_country_id);
    if (!defender) return result;
    using Factory = void* (*)(std::uint32_t);
    using Init = void (*)(void*, const unsigned char*, const unsigned char*);
    using Possible = bool (*)(void*, void*);
    using Destroy = void (*)(void*, unsigned);
    const auto at = [](const Routine& r) { return reinterpret_cast<std::uintptr_t>(image + r.rva); };
    void* action = reinterpret_cast<Factory>(at(bound.action_factory))(bound.declare_war_type);
    if (!action) return result;
    reinterpret_cast<Init>(at(bound.action_init))(action, attacker, defender);
    const bool possible = reinterpret_cast<Possible>(at(bound.action_possible))(action, nullptr);
    reinterpret_cast<Destroy>(at(bound.action_destroy))(action, 1);
    war_plan_activity.add(2);
    if (!possible) {
        *score = 0;
        refused.fetch_add(1, std::memory_order_relaxed);
        war_plan_activity.add(0);
    }
    return result;
}

std::uint64_t build_station_entry(void* minister, void* fleet, void* a3, std::uint64_t a4, void* a5, void* a6) {
    const std::int32_t day = image ? engine_day(image, weekly) : -1;
    if (day < 0 || !fleet) return original_build_station(minister, fleet, a3, a4, a5, a6);
    const auto id = load<std::uint32_t>(static_cast<const unsigned char*>(fleet) + bound.fleet_id_offset);
    std::int64_t idle = 0;
    try { idle = construction_spans.seen(id, day, construction_idle_gap); } catch (...) {}
    const int quarters = idle >= 2 * construction_idle_days ? 0 : idle >= construction_idle_days ? 2 : 4;
    const int before = penalty_quarters;
    penalty_quarters = quarters;
    const std::uint64_t found = original_build_station(minister, fleet, a3, a4, a5, a6);
    penalty_quarters = before;
    construction_activity.add(1);
    if (quarters < 4) {
        widened.fetch_add(1, std::memory_order_relaxed);
        construction_activity.add(0);
    }
    else if (found & 0xff) try { construction_spans.forget(id); } catch (...) {}  // work at the engine's own range
    return found;
}

std::uint64_t colony_ships_released() noexcept { return released.load(std::memory_order_relaxed); }
std::uint64_t construction_searches_widened() noexcept { return widened.load(std::memory_order_relaxed); }
std::uint64_t boss_estimates_raised() noexcept { return raised.load(std::memory_order_relaxed); }
std::uint64_t war_plans_refused() noexcept { return refused.load(std::memory_order_relaxed); }
std::uint64_t war_refreshes_requested() noexcept { return refreshes.load(std::memory_order_relaxed); }
void reset_ai_mid_fixes() noexcept {
    try { colony_spans.clear(); construction_spans.clear(); } catch (...) {}
}
}
