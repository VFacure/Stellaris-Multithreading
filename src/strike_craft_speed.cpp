#include "strike_craft_speed.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include "offload.hpp"
#include <atomic>
#include <cstring>
#include <limits>
#include <vector>

namespace smt {
namespace {
using namespace strike_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }
template <class T> void store(unsigned char* p, T v) noexcept { std::memcpy(p, &v, sizeof v); }

// The engine's 64-bit arithmetic wraps; these do the same without undefined behaviour.
std::int64_t add(std::int64_t a, std::int64_t b) noexcept { return static_cast<std::int64_t>(static_cast<std::uint64_t>(a) + static_cast<std::uint64_t>(b)); }
std::int64_t sub(std::int64_t a, std::int64_t b) noexcept { return static_cast<std::int64_t>(static_cast<std::uint64_t>(a) - static_cast<std::uint64_t>(b)); }
std::int64_t mul(std::int64_t a, std::int64_t b) noexcept { return static_cast<std::int64_t>(static_cast<std::uint64_t>(a) * static_cast<std::uint64_t>(b)); }
// x / 100000, truncated: what the engine's multiply by its magic constant, shift and sign fix give for every x.
std::int64_t by_one(std::int64_t x) noexcept { return x / one; }
// The engine's idiv. False where the processor would fault.
bool divide(std::int64_t a, std::int64_t b, std::int64_t& quotient) noexcept {
    if (b == 0 || (a == (std::numeric_limits<std::int64_t>::min)() && b == -1)) return false;
    quotient = a / b;
    return true;
}

// a * b in fixed point: one multiply when both fit, else the larger factor split into whole and rest.
std::int64_t multiply_fixed(std::int64_t a, std::int64_t b) noexcept {
    if (static_cast<std::uint64_t>(b) + multiply_bias <= multiply_span && static_cast<std::uint64_t>(a) + multiply_bias <= multiply_span)
        return by_one(mul(a, b));
    const std::int64_t larger = a < b ? b : a, smaller = a > b ? b : a;
    const std::int64_t whole = by_one(larger), rest = sub(larger, mul(whole, one));
    return add(by_one(mul(rest, smaller)), mul(whole, smaller));
}

// number / divisor in fixed point, by the engine's three ranges.
bool divide_fixed(std::int64_t number, std::int64_t divisor, std::int64_t& result) noexcept {
    if (divisor == 0) { result = 0xffffffff; return true; }
    if (static_cast<std::uint64_t>(number) + divide_bias <= divide_span) return divide(mul(number, one), divisor, result);
    const std::int64_t sign = divisor >> 63, magnitude = sub(divisor ^ sign, sign);
    if (magnitude < wide_divisor) {
        const std::int64_t whole = mul(by_one(number), one), rest = sub(number, whole);
        std::int64_t whole_quotient, rest_quotient, carry_quotient;
        if (!divide(whole, divisor, whole_quotient)) return false;
        const std::int64_t whole_remainder = whole % divisor;
        if (!divide(mul(rest, one), divisor, rest_quotient) || !divide(mul(whole_remainder, one), divisor, carry_quotient)) return false;
        result = add(add(rest_quotient, carry_quotient), mul(whole_quotient, one));
        return true;
    }
    return divide(number, by_one(divisor), result);
}

// The value of modifier `id` in the container (its first entry), limited when its definition says so; 0 when absent.
std::int64_t modifier_value(const unsigned char* container, std::int32_t count, std::int64_t id, const unsigned char* definitions) noexcept {
    if (count <= 0) return 0;
    const unsigned char* ids = load<const unsigned char*>(container + container_ids);
    for (std::int64_t at = 0; at < count; ++at) {
        if (load<std::int32_t>(ids + at * 4) != static_cast<std::int32_t>(id)) continue;
        std::int64_t value = load<std::int64_t>(load<const unsigned char*>(container + container_values) + at * value_size);
        const auto flags = load<std::uint32_t>(definitions + id * static_cast<std::int64_t>(definition_size) + definition_flags);
        if ((flags >> definition_clamped_bit) & 1) value = value < 0 ? 0 : (value > one ? one : value);
        return value;
    }
    return 0;
}

// --- The pass (the main thread only, except where a member says otherwise) ----------------------------------------
unsigned char* image = nullptr;
StrikeCraftSpeedLayout bound{};
OffloadSite site{"strike_craft_speed"};

struct Entry { std::uint32_t id = 0, pass = 0; const unsigned char* container = nullptr; const unsigned char* type = nullptr; std::int64_t speed = 0; };
std::vector<Entry> table;                       // by the craft's slot index; an entry counts only with this pass's number

struct Pass {
    bool active = false;                        // the table holds this pass's speeds
    bool hit = false;                           // a craft was in range of its target, or the loop removed one
    bool engine_checked = false;                // nothing is served: the engine computes and the check compares
    bool usable = false;                        // the craft in the update has an entry computed from its container
    std::uint32_t after_hit = 0;                // usable entries met since the hit
    std::uint32_t number = 0;
    const unsigned char* manager = nullptr;
    std::int32_t count = 0;                     // the manager's craft count when the workers ran
};
Pass pass;
std::uint64_t passes_begun = 0;
std::uint32_t check_first = strike_check_first, check_every = strike_check_every;
// The table is served after a hit or a removal; false for the session once a speed differed there. Read by the tests'
// thread too.
std::atomic<bool> serve_after_hit{true};

std::atomic<std::uint64_t> served{0}, served_after_hit{0}, passes{0}, passes_declined{0}, engine_checked{0}, no_entry{0},
    same_after_hit{0}, stale_after_hit{0}, mismatches{0};
void count(std::atomic<std::uint64_t>& counter) noexcept { counter.fetch_add(1, std::memory_order_relaxed); }

// What the workers read of the pass, fixed before they start.
struct PassInput {
    const std::uint32_t* ids = nullptr;
    const unsigned char* crafts = nullptr;      // the craft table
    const unsigned char* ships = nullptr;       // the ship table
    const unsigned char* null_ship = nullptr;
    const unsigned char* definitions = nullptr;
};
// One craft's result; every byte is written or left zero, so two runs compare byte for byte.
struct Computed { std::uint32_t id, valid; const unsigned char* container; const unsigned char* type; std::int64_t speed; };

// The engine's object lookup: the table's slot for the id's index, when it holds an object with that id.
const unsigned char* lookup(const unsigned char* objects, std::uint32_t id, std::size_t id_offset) noexcept {
    if (!objects) return nullptr;
    const std::uint32_t index = id & slot_mask;
    if (index >= load<std::uint32_t>(objects + table_capacity)) return nullptr;
    const unsigned char* object = load<const unsigned char*>(load<const unsigned char*>(objects + table_slots) + index * slot_size + slot_object);
    return object && load<std::uint32_t>(object + id_offset) == id ? object : nullptr;
}

using ModifiersGetter = const unsigned char* (*)(const unsigned char* modifiers);

// On a worker. Reads the craft, its ship, the ship's container, the type and the definitions; writes only `result`.
void compute_speed(void* context, std::size_t index, void* result) {
    const auto& in = *static_cast<const PassInput*>(context);
    Computed out{};
    out.id = in.ids[index];
    const unsigned char* craft = lookup(in.crafts, out.id, craft_id);
    if (craft && !load<std::uint8_t>(craft + craft_dead) && !load<std::uint8_t>(craft + craft_returned)) {
        const unsigned char* ship = lookup(in.ships, load<std::uint32_t>(craft + craft_ship), ship_id);
        if (!ship) ship = in.null_ship;
        const unsigned char* type = load<const unsigned char*>(craft + craft_type);
        if (ship && type && in.definitions) {
            const unsigned char* modifiers = ship + ship_modifiers;
            const auto getter = load<ModifiersGetter>(load<const unsigned char*>(modifiers) + modifiers_getter_slot);
            const unsigned char* container = getter(modifiers);
            std::int64_t speed = 0;
            if (container && strike_craft_top_speed(container, type, in.definitions, speed)) {
                out.valid = 1;
                out.container = container;
                out.type = type;
                out.speed = speed;
            }
        }
    }
    std::memcpy(result, &out, sizeof out);
}

// On the main thread, in index order: the table's entry for the craft.
void keep_speed(void*, std::size_t, const void* result) {
    Computed in;
    std::memcpy(&in, result, sizeof in);
    const std::uint32_t index = in.id & slot_mask;
    if (in.valid && index < table.size()) table[index] = {in.id, pass.number, in.container, in.type, in.speed};
}

void begin_pass(const unsigned char* manager, std::int32_t crafts) noexcept {
    pass.active = false;
    pass.hit = false;
    pass.after_hit = 0;
    pass.manager = manager;
    pass.count = crafts;
    if (++pass.number == 0) pass.number = 1;
    pass.engine_checked = passes_begun < check_first || (check_every && passes_begun % check_every == 0);
    ++passes_begun;
    static PassInput input;
    input.ids = load<const std::uint32_t*>(manager + manager_ids);
    input.crafts = load<const unsigned char*>(image + bound.craft_table_global_rva);
    input.ships = load<const unsigned char*>(image + bound.ship_table_global_rva);
    input.null_ship = load<const unsigned char*>(image + bound.null_ship_global_rva);
    input.definitions = load<const unsigned char*>(image + bound.modifier_defs_global_rva);
    bool offloaded = false;
    if (input.ids && input.crafts) {
        try {
            const std::uint32_t capacity = load<std::uint32_t>(input.crafts + table_capacity);
            if (table.size() < capacity) table.resize(capacity);
            OffloadItems items;
            items.count = static_cast<std::size_t>(crafts);
            items.result_size = sizeof(Computed);
            items.context = &input;
            items.compute = &compute_speed;
            items.apply = &keep_speed;
            items.chunk = 128;
            items.minimum = 256;
            offloaded = offload_items(site, items);
        } catch (...) {}
    }
    pass.active = offloaded;
    count(offloaded ? passes : passes_declined);
}

// The craft's entry of this pass, when the craft still has the id and the type it was computed from.
const Entry* entry_of(const unsigned char* craft, const unsigned char* type) noexcept {
    const std::uint32_t id = load<std::uint32_t>(craft + craft_id), index = id & slot_mask;
    if (index >= table.size()) return nullptr;
    const Entry& entry = table[index];
    return entry.id == id && entry.pass == pass.number && entry.type == type ? &entry : nullptr;
}
// True once something the workers read may have changed: a hit, or a craft removed from the manager's list.
bool pass_broken() noexcept {
    if (!pass.hit && load<std::int32_t>(pass.manager + manager_count) != pass.count) pass.hit = true;
    return pass.hit;
}
// After a hit: whether this craft's speed is the engine's to compute. All of them under the strict rule; otherwise
// one in strike_recheck_every, which the check run compares with the table.
bool engine_after_hit() noexcept {
    return !serve_after_hit.load(std::memory_order_relaxed) || ++pass.after_hit % strike_recheck_every == 0;
}

// prepare: `mov esi,[rbp+count] ; sub esi,1 ; mov [rsp+spill],esi ; js exit`, then the offloaded pass.
void prepare_run(MidContext& c) noexcept {
    const auto* manager = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbp]);
    const std::int32_t crafts = load<std::int32_t>(manager + manager_count);
    const std::int32_t last = static_cast<std::int32_t>(static_cast<std::uint32_t>(crafts) - 1u);
    c.gpr[MidContext::rsi] = static_cast<std::uint32_t>(last);
    store<std::int32_t>(reinterpret_cast<unsigned char*>(c.gpr[MidContext::rsp]) + prepare_spill, last);
    pass.active = false;
    if (last < 0) { c.continuation = 1; return; }
    begin_pass(manager, crafts);
    c.continuation = 0;
}

// end: `mov rbx,[rsp+spill]`; the pass is over.
void end_run(MidContext& c) noexcept {
    c.gpr[MidContext::rbx] = load<std::uint64_t>(reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rsp]) + end_spill);
    pass.active = false;
}

// serve: rax is the ship's modifier container, rsi the craft. A usable entry skips the engine's computation: the
// update continues where the speed is first used, with the registers the engine's code leaves there.
void serve_run(MidContext& c) noexcept {
    const auto* craft = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rsi]);
    const unsigned char* type = load<const unsigned char*>(craft + craft_type);
    if (pass.active) {
        const Entry* entry = entry_of(craft, type);
        pass.usable = entry && entry->container == reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rax]);
        if (!pass.usable) {
            count(no_entry);
        } else if (!pass.engine_checked && site.state() == OffloadState::active && !(pass_broken() && engine_after_hit())) {
            count(served);
            if (pass.hit) count(served_after_hit);
            c.gpr[MidContext::rbx] = static_cast<std::uint64_t>(entry->speed);
            c.gpr[MidContext::r14] = 0xffffffffull;
            c.gpr[MidContext::r12] = division_magic;
            c.gpr[MidContext::rcx] = load<std::uint64_t>(craft + craft_speed);
            c.gpr[MidContext::rax] = static_cast<std::uint64_t>(entry->speed);
            c.continuation = 1;
            return;
        }
    }
    // The replaced run: `mov r12,[rsi+type] ; xor ecx,ecx ; mov r14,[definitions]`.
    c.gpr[MidContext::r12] = reinterpret_cast<std::uint64_t>(type);
    c.gpr[MidContext::rcx] = 0;
    c.gpr[MidContext::r14] = load<std::uint64_t>(image + bound.modifier_defs_global_rva);
    c.continuation = 0;
}

// check: `mov rcx,[rsi+speed] ; mov rax,rbx`, reached only when the engine computed rbx, after the serve run for the
// same craft. Before any hit the table's speed must equal it, or the feature ends. After a hit only an entry the serve
// run could have used is compared, and a difference ends only the serving after a hit.
void check_run(MidContext& c) noexcept {
    const auto* craft = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rsi]);
    const auto engine = static_cast<std::int64_t>(c.gpr[MidContext::rbx]);
    c.gpr[MidContext::rcx] = load<std::uint64_t>(craft + craft_speed);
    c.gpr[MidContext::rax] = c.gpr[MidContext::rbx];
    if (!pass.active) return;
    const Entry* entry = entry_of(craft, load<const unsigned char*>(craft + craft_type));
    if (!entry) return;
    if (pass_broken()) {
        if (!pass.usable) return;
        if (entry->speed == engine) {
            count(same_after_hit);
        } else {
            count(stale_after_hit);
            if (serve_after_hit.exchange(false, std::memory_order_relaxed))
                site.note("a speed differed after a hit: from the first hit or removal of a pass, the engine computes the rest of it, for the session");
        }
    } else if (entry->speed == engine) {
        count(engine_checked);
    } else {
        count(mismatches);
        site.leave(OffloadState::failed, OffloadReason::mismatch, entry->id);
    }
}

// hit: `cmp byte [flag],0 ; jne set`. Only a craft in range of its target gets here.
void hit_run(MidContext& c) noexcept {
    pass.hit = true;
    c.continuation = load<std::uint8_t>(image + bound.hit_flag_global_rva) != 0 ? 1 : 0;
}

bool run_matches(const unsigned char* base, const MidSite& run, const Routine& routine) noexcept {
    return run.routine.rva == routine.rva && run.length >= mid_hook_min_length && run.length <= mid_hook_max_length &&
           run.site >= routine.rva && run.site + run.length <= routine.rva + routine.size &&
           std::memcmp(base + run.site, run.original, run.length) == 0;
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const StrikeCraftSpeedTotals t = strike_craft_speed_totals();
    out[0] = t.served; out[1] = t.passes; out[2] = t.engine_checked; out[3] = t.served_after_hit; out[4] = t.same_after_hit;
    out[5] = t.stale_after_hit; out[6] = t.passes_declined; out[7] = t.no_entry;
}
ActivityCounter strike_activity{"strike_craft_speed", Feature2::strike_craft_speed,
                                {{activity_work, "speeds taken from the workers' table"},
                                 {activity_other, "passes computed on the workers"},
                                 {activity_other, "engine speeds checked equal"},
                                 {activity_other, "after a hit: taken from the table"},
                                 {activity_other, "after a hit: checked equal"},
                                 {activity_other, "after a hit: differed"},
                                 {activity_declined, "pass not offloaded"},
                                 {activity_declined, "no usable entry"}},
                                &read_activity};
}

bool strike_craft_top_speed(const unsigned char* container, const unsigned char* type, const unsigned char* definitions,
                            std::int64_t& speed) noexcept {
    std::int64_t sum = 0;
    const std::int64_t wanted = load<std::int32_t>(type + type_modifier_count);
    if (wanted > 0) {
        const unsigned char* list = load<const unsigned char*>(type + type_modifiers);
        const std::int32_t held = load<std::int32_t>(container + container_count);
        for (std::int64_t k = 0; k < wanted; ++k) {
            const std::int64_t id = load<std::int32_t>(list + type_modifier_id + k * static_cast<std::int64_t>(type_modifier_size));
            sum = add(sum, modifier_value(container, held, id, definitions));
        }
    }
    std::int64_t divisor = add(sum, one);
    if (!(divisor > least_divisor)) divisor = least_divisor;
    const std::int64_t bonus = modifier_value(container, load<std::int32_t>(container + container_count), fixed_modifier, definitions);
    const std::int64_t scaled = multiply_fixed(add(bonus, one), load<std::int64_t>(type + type_base_speed));
    std::int64_t result;
    if (!divide_fixed(scaled, divisor, result)) return false;
    speed = result;
    return true;
}

bool strike_craft_speed_routines_match(const unsigned char* base, const StrikeCraftSpeedLayout& l) noexcept {
    for (const Routine* r : {&l.update, &l.manager})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    return run_matches(base, l.prepare, l.manager) && run_matches(base, l.end, l.manager) && run_matches(base, l.serve, l.update) &&
           run_matches(base, l.check, l.update) && run_matches(base, l.hit, l.update) &&
           l.loop == l.prepare.site + l.prepare.length && l.exit == l.end.site && l.end_resume == l.end.site + l.end.length &&
           l.serve_resume == l.serve.site + l.serve.length && l.served == l.check.site + l.check.length &&
           l.hit_clear == l.hit.site + l.hit.length && l.hit_set > l.hit_clear && l.hit_set < l.update.rva + l.update.size &&
           l.craft_table_global_rva && l.ship_table_global_rva && l.null_ship_global_rva && l.modifier_defs_global_rva &&
           l.hit_flag_global_rva;
}

void configure_strike_craft_speed(unsigned char* base, const StrikeCraftSpeedLayout& layout) noexcept {
    image = base;
    bound = layout;
    pass = Pass{};
}

std::size_t strike_craft_speed_specs(unsigned char* base, const StrikeCraftSpeedLayout& l,
                                     MidHookSpec (&specs)[strike_craft_speed_runs]) noexcept {
    const auto spec = [&](const MidSite& run, MidHandler handler, std::uintptr_t first, std::uintptr_t second) {
        MidHookSpec s;
        s.site = base + run.site;
        s.length = run.length;
        s.original = run.original;
        s.handler = handler;
        s.continuations[0] = base + first;
        s.continuation_count = 1;
        if (second) { s.continuations[1] = base + second; s.continuation_count = 2; }
        return s;
    };
    specs[0] = spec(l.prepare, &prepare_run, l.loop, l.exit);
    specs[1] = spec(l.end, &end_run, l.end_resume, 0);
    specs[2] = spec(l.serve, &serve_run, l.serve_resume, l.served);
    specs[3] = spec(l.check, &check_run, l.served, 0);
    specs[4] = spec(l.hit, &hit_run, l.hit_clear, l.hit_set);
    return strike_craft_speed_runs;
}

StrikeCraftSpeedTotals strike_craft_speed_totals() noexcept {
    StrikeCraftSpeedTotals t;
    t.served = served.load(); t.served_after_hit = served_after_hit.load(); t.passes = passes.load();
    t.passes_declined = passes_declined.load(); t.engine_checked = engine_checked.load(); t.no_entry = no_entry.load();
    t.same_after_hit = same_after_hit.load(); t.stale_after_hit = stale_after_hit.load(); t.mismatches = mismatches.load();
    return t;
}

bool strike_craft_speed_active() noexcept { return site.state() == OffloadState::active; }
bool strike_craft_speed_serves_after_hit() noexcept { return serve_after_hit.load(std::memory_order_relaxed); }

void reset_strike_craft_speed_for_tests(std::uint32_t first, std::uint32_t every, bool after_hit) noexcept {
    check_first = first;
    check_every = every;
    serve_after_hit.store(after_hit);
    passes_begun = 0;
    pass = Pass{};
    site.reset_for_tests({first, every, false});
    for (auto* counter : {&served, &served_after_hit, &passes, &passes_declined, &engine_checked, &no_entry, &same_after_hit,
                          &stale_after_hit, &mismatches})
        counter->store(0);
}
}
