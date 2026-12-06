#include "combat_map_lean.hpp"
#include "build_guard.hpp"
#include "combat_skip_empty.hpp"
#include "feature_activity.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>

// The relay jumps through this; configure_combat_map_lean sets it before a site is written.
extern "C" const void* smt_combat_map_missile_target = nullptr;
extern "C" void* smt_combat_map_pending = nullptr;

namespace smt {
namespace {
using namespace combat_map_lean_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }

using Lookup = void** (*)(void* map, void** out, const std::uint32_t* key);
Lookup engine_lookup = nullptr;
std::atomic<bool> active{false};
void (*sink)(const char*) = nullptr;

// Only the micro update's thread looks up, so a counter is a plain load and store; the activity line reads it from
// another thread.
std::atomic<std::uint64_t> lookups{0}, absent{0}, handed{0}, checked{0}, engine{0}, mismatches{0};
void bump(std::atomic<std::uint64_t>& counter) noexcept {
    counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

// The slot the engine's lookup returns for a fleet it does not find, and the loop compares with: the slots, plus the
// mask and the longest probe and one, in 32 bits, sign-extended, times the slot size (the lookup's own arithmetic).
void* end_slot(const void* map) noexcept {
    const auto* m = static_cast<const unsigned char*>(map);
    const auto mask = load<std::uint32_t>(m + map_mask);
    const std::uint32_t longest = m[map_longest_probe];
    const auto index = static_cast<std::int32_t>(longest + 1u + mask);
    return load<unsigned char*>(m + map_slots) + static_cast<std::int64_t>(index) * static_cast<std::int64_t>(slot_size);
}

void end_feature(const char* why) noexcept {
    if (!active.exchange(false)) return;
    char line[300];
    std::snprintf(line, sizeof line, "combat_map_lean: ended for the session: %s; every lookup now asks the engine and "
                  "every set is copied", why);
    if (sink) sink(line);
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const CombatMapLeanTotals t = combat_map_lean_totals();
    out[0] = t.absent + t.handed;
    out[1] = t.absent;
    out[2] = t.handed;
    out[3] = t.checked;
    out[4] = t.engine;
}
ActivityCounter combat_map_lean_activity{"combat_map_lean", Feature2::combat_map_lean,
                                         {{activity_work, "lookups answered without a probe or a copy"},
                                          {activity_other, "fleets with no entry, no probe"},
                                          {activity_other, "sets handed on without a copy"},
                                          {activity_other, "engine-checked lookups"},
                                          {activity_declined, "lookups after the feature ended"}},
                                         &read_activity};
}

bool combat_map_lean_routines_match(const unsigned char* base, const CombatMapLeanLayout& l) noexcept {
    if (!l.micro.size || !l.lookup.size || !expected_code(base + l.micro.rva, l.micro.size, l.micro.sha256) ||
        !expected_code(base + l.lookup.rva, l.lookup.size, l.lookup.sha256))
        return false;
    const auto inside = [&](std::uintptr_t call) {
        return call >= l.micro.rva && call + direct_call_length <= l.micro.rva + l.micro.size;
    };
    return inside(l.lookup_call) && inside(l.missile_call) && l.lookup_target == l.lookup.rva && l.missile_target &&
           is_direct_call(base + l.lookup_call, base + l.lookup_target) &&
           is_direct_call(base + l.missile_call, base + l.missile_target) && l.map_global_rva;
}

void configure_combat_map_lean(unsigned char* base, const CombatMapLeanLayout& layout) noexcept {
    engine_lookup = reinterpret_cast<Lookup>(base + layout.lookup_target);
    smt_combat_map_missile_target = base + layout.missile_target;
    smt_combat_map_pending = nullptr;
    active = true;
}

std::size_t prepare_combat_map_lean(unsigned char* base, const CombatMapLeanLayout& l,
                                    CallRedirect (&out)[combat_map_lean_sites], const void* through) noexcept {
    const DirectCallTarget targets[combat_map_lean_sites] = {
        {base + l.lookup_call, base + l.lookup_target, through ? through : reinterpret_cast<const void*>(&smt_combat_map_lookup)},
        {base + l.missile_call, base + l.missile_target, reinterpret_cast<const void*>(&smt_combat_map_missile_relay)}};
    return prepare_direct_call_redirects(targets, combat_map_lean_sites, out) ? combat_map_lean_sites : 0;
}

CombatMapLeanTotals combat_map_lean_totals() noexcept {
    CombatMapLeanTotals t;
    t.lookups = lookups.load(); t.absent = absent.load(); t.handed = handed.load();
    t.checked = checked.load(); t.engine = engine.load(); t.mismatches = mismatches.load();
    return t;
}

bool combat_map_lean_active() noexcept { return active.load(std::memory_order_relaxed); }

void reset_combat_map_lean_for_tests() noexcept {
    for (auto* counter : {&lookups, &absent, &handed, &checked, &engine, &mismatches}) counter->store(0);
    smt_combat_map_pending = nullptr;
    active = engine_lookup != nullptr;
}

void set_combat_map_lean_sink(void (*lines)(const char* line)) noexcept { sink = lines; }
}

// The fifth loop's lookup. Every answer is one the engine gives: "absent" (the end slot) for a fleet with no entry, or
// the engine's own iterator on engine-checked lookups and while the record cannot answer. A fleet the probe finds is
// answered "absent" too, and its participants are kept for the relay, so the missile update reads them in place.
extern "C" void** smt_combat_map_lookup(void* map, void** out, const std::uint32_t* key) {
    using namespace smt;
    using namespace smt::combat_map_lean_shape;
    smt_combat_map_pending = nullptr;
    const std::uint64_t n = lookups.load(std::memory_order_relaxed) + 1;
    lookups.store(n, std::memory_order_relaxed);
    if (!active.load(std::memory_order_relaxed)) {
        bump(engine);
        return engine_lookup(map, out, key);
    }
    const bool maybe = combat_id_maybe_in_map(*key);
    if (n <= checked_first || n % checked_every == 0) {
        // The engine's own path, and the short answer compared with its probe.
        bump(checked);
        void** found = engine_lookup(map, out, key);
        if (!maybe && *out != end_slot(map)) {
            bump(mismatches);
            end_feature("a fleet the record called absent has an entry");
        }
        return found;
    }
    if (!maybe) {
        *out = end_slot(map);
        bump(absent);
        return out;
    }
    engine_lookup(map, out, key);
    void* slot = *out;
    if (slot != end_slot(map)) {
        smt_combat_map_pending = static_cast<unsigned char*>(slot) + slot_value;
        *out = end_slot(map);
        bump(handed);
    }
    return out;
}
