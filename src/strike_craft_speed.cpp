#include "strike_craft_speed.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include "offload.hpp"
#include "parallel_pool.hpp"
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

// a * b in fixed point: one multiply when both fit, else the larger factor split into whole and rest. The fit test is
// the update's own, kept as it is: x + 0xb504f333 <= 0x16a09e666, unsigned, holds exactly when |x| <= 0xb504f333, about
// sqrt(2^63), so the plain product of two such factors cannot overflow. Outside it the engine splits as below, and a
// product that wraps in the engine wraps here too (add, sub and mul wrap as its instructions do).
std::int64_t multiply_fixed(std::int64_t a, std::int64_t b) noexcept {
    if (static_cast<std::uint64_t>(b) + multiply_bias <= multiply_span && static_cast<std::uint64_t>(a) + multiply_bias <= multiply_span)
        return by_one(mul(a, b));
    const std::int64_t larger = a < b ? b : a, smaller = a > b ? b : a;
    const std::int64_t whole = by_one(larger), rest = sub(larger, mul(whole, one));
    return add(by_one(mul(rest, smaller)), mul(whole, smaller));
}

// number / divisor in fixed point, by the engine's three ranges, each tested as the update tests it:
//   - a divisor of 0 gives 0xffffffff, with no division;
//   - |number| <= 0x53e2d6238da3 (2^63 / 100000, the unsigned test with bias and span): number * 100000 cannot
//     overflow, so one division;
//   - otherwise, a divisor below 10^10 (0x2540be400) divides the whole and the rest of number apart and adds them,
//     carrying the remainder's share; from 10^10 up, number is divided by divisor / 100000 (the divisor's last five
//     digits are lost, as in the engine).
// `divide` refuses where idiv would fault. Such a craft gets no table entry: the engine computes it, as it would
// without the feature.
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

// --- Code that provably writes nothing (strike_craft_skip) -------------------------------------------------------
// Set once by configure_strike_craft_skip, before the runs are written; the workers only read them.
const unsigned char* code_begin = nullptr;
const unsigned char* code_end = nullptr;
bool in_image(const unsigned char* p, std::size_t size) noexcept {
    return p >= code_begin && p < code_end && static_cast<std::size_t>(code_end - p) >= size;
}
// The function a virtual table slot names, when the table and the function lie inside the image; and the function's
// body after at most one adjustor thunk `sub rcx,imm8 ; jmp rel32`, with the thunk's change to rcx.
const unsigned char* body_of(const unsigned char* object, std::size_t slot, std::int64_t& adjust) noexcept {
    adjust = 0;
    const unsigned char* table = load<const unsigned char*>(object);
    if (!in_image(table, slot + 8)) return nullptr;
    const unsigned char* code = load<const unsigned char*>(table + slot);
    if (!in_image(code, 9)) return nullptr;
    if (code[0] == 0x48 && code[1] == 0x83 && code[2] == 0xe9 && code[4] == 0xe9) {
        adjust = -static_cast<std::int64_t>(static_cast<std::int8_t>(code[3]));
        code = code + 9 + load<std::int32_t>(code + 5);
        if (!in_image(code, 8)) return nullptr;
    }
    return code;
}
// 1 for `mov al,1 ; ret`, 0 for `xor al,al ; ret`; -1 for any other code.
int constant_flag(const unsigned char* object, std::size_t slot) noexcept {
    std::int64_t adjust;
    const unsigned char* code = body_of(object, slot, adjust);
    if (!code) return -1;
    if (code[0] == 0xb0 && code[1] == 0x01 && code[2] == 0xc3) return 1;
    if ((code[0] == 0x32 || code[0] == 0x30) && code[1] == 0xc0 && code[2] == 0xc3) return 0;
    return -1;
}
// For `lea rax,[rcx+disp] ; ret`: the address the call returns for `object`; nullptr for any other code.
const unsigned char* fixed_address(const unsigned char* object, std::size_t slot) noexcept {
    std::int64_t adjust;
    const unsigned char* code = body_of(object, slot, adjust);
    if (!code || code[0] != 0x48 || code[1] != 0x8d) return nullptr;
    if (code[2] == 0x81 && code[7] == 0xc3) return object + adjust + load<std::int32_t>(code + 3);
    if (code[2] == 0x41 && code[4] == 0xc3) return object + adjust + static_cast<std::int8_t>(code[3]);
    return nullptr;
}

using TargetLookup = const unsigned char* (*)(std::uint32_t kind, std::uint32_t id);
using Distance = std::int64_t* (*)(const std::int64_t* difference, std::int64_t* out);

// The update's path after the top speed, decided without running it: the new speed it stores, and whether it then
// returns (idle) or reaches the target (busy). Unknown when the path would run code not proven to write nothing.
StrikeCraftVerdict decide(const unsigned char* craft, const unsigned char* type, std::int64_t top, TargetLookup lookup,
                          Distance distance, const unsigned char* null_target, std::int64_t& new_speed) noexcept {
    const std::int64_t step = add(load<std::int64_t>(craft + craft_speed), acceleration);
    new_speed = step < top ? step : top;
    // Kind 3 or id -1: the null target. Otherwise the lookup's, when its validity says so, else the null target. The
    // engine looks the target up again before it uses it; the lookup only reads, so it is the same.
    const unsigned char* target = null_target;
    const std::uint32_t kind = load<std::uint32_t>(craft + craft_target_kind), id = load<std::uint32_t>(craft + craft_target_id);
    if (kind != no_target_kind && id != no_target_id) {
        const unsigned char* found = lookup(kind, id);
        const int valid = found ? constant_flag(found, validity_slot) : -1;
        if (valid < 0) return StrikeCraftVerdict::unknown;
        if (valid) target = found;
    }
    const int valid = target ? constant_flag(target, validity_slot) : -1;
    if (valid < 0) return StrikeCraftVerdict::unknown;
    if (!valid || new_speed < top) return StrikeCraftVerdict::idle;
    const unsigned char* position = fixed_address(target, position_slot);
    if (!position) return StrikeCraftVerdict::unknown;
    const std::int64_t range = load<std::int64_t>(type + type_range);
    const std::int64_t difference[2] = {sub(load<std::int64_t>(craft + craft_x), load<std::int64_t>(position + position_x)),
                                        sub(load<std::int64_t>(craft + craft_y), load<std::int64_t>(position + position_y))};
    std::int64_t squared = 0;
    distance(difference, &squared);
    return squared >= multiply_fixed(range, range) ? StrikeCraftVerdict::idle : StrikeCraftVerdict::busy;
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

// --- The skip's part of the pass (strike_craft_skip) ---------------------------------------------------------------
StrikeCraftSkipLayout skip_bound{};
bool skip_configured = false;
// False for the session once an update differed from its decision. Read by the tests' thread too.
std::atomic<bool> skip_on{false};
// By the loop's index, every index rewritten each pass; a decision counts only for the craft id it was made for.
struct Decision { std::uint32_t id = 0; StrikeCraftVerdict verdict = StrikeCraftVerdict::unknown;
                  const unsigned char* craft = nullptr; std::int64_t new_speed = 0; };
std::vector<Decision> decisions;
struct SkipPass {
    bool live = false;                          // every craft of the pass so far was skipped, or idle and engine-checked
    std::size_t count = 0;                      // the decisions the workers made (whether all are idle: not_idle)
    // Engine-checked: the craft whose update the engine is running, what its decision expects, and what was seen.
    const Decision* expected = nullptr;
    bool speed_seen = false, hit_seen = false;
};
SkipPass skip_pass;
// Set by any craft of the pass whose decision is not idle; read once the pass has joined. Workers set it under the lean
// passes (offload.hpp, apply_anywhere), so it is a flag set at most once a pass, not a count.
std::atomic<bool> not_idle{false};
std::atomic<std::uint64_t> skipped{0}, skip_passes{0}, whole_passes{0}, idle_checked{0}, busy_checked{0}, after_engine{0},
    busy_craft{0}, unknown_craft{0}, skip_mismatches{0};

// What the workers read of the pass, fixed before they start.
struct PassInput {
    const std::uint32_t* ids = nullptr;
    const unsigned char* crafts = nullptr;      // the craft table
    const unsigned char* ships = nullptr;       // the ship table
    const unsigned char* null_ship = nullptr;
    const unsigned char* definitions = nullptr;
    bool decide = false;                        // strike_craft_skip: decide each craft's update too
    TargetLookup lookup = nullptr;
    Distance distance = nullptr;
    const unsigned char* null_target = nullptr;
};
// One craft's result; every byte is written or left zero, so two runs compare byte for byte.
struct Computed { std::uint32_t id, valid; const unsigned char* container; const unsigned char* type; std::int64_t speed;
                  const unsigned char* craft; std::int64_t new_speed; StrikeCraftVerdict verdict; std::uint32_t unused; };
static_assert(sizeof(Computed) == 56, "no padding: two runs compare byte for byte");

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
// When the skip decides too, it also reads the craft's speed, target and position, the target's validity and position
// through their proven code, and calls the lookup and the distance.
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
                // The update also calls the getter, so it must be proven code; a skipped craft does not call it.
                if (in.decide && fixed_address(modifiers, modifiers_getter_slot) == container) {
                    out.craft = craft;
                    out.verdict = decide(craft, type, speed, in.lookup, in.distance, in.null_target, out.new_speed);
                }
            }
        }
    }
    std::memcpy(result, &out, sizeof out);
}

// The table's entry for the craft, and the craft's decision at its loop index: on the main thread in index order, or on
// the workers under the lean passes. Each writes only its own craft's slot (live craft of one pass have distinct slots)
// and its own index's decision.
void keep_speed(void*, std::size_t index, const void* result) {
    Computed in;
    std::memcpy(&in, result, sizeof in);
    const std::uint32_t slot = in.id & slot_mask;
    if (in.valid && slot < table.size()) table[slot] = {in.id, pass.number, in.container, in.type, in.speed};
    if (index < decisions.size()) decisions[index] = {in.id, in.verdict, in.craft, in.new_speed};
    if (in.verdict != StrikeCraftVerdict::idle && !not_idle.load(std::memory_order_relaxed))
        not_idle.store(true, std::memory_order_relaxed);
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
    input.decide = skip_configured && skip_on.load(std::memory_order_relaxed);
    if (input.decide) {
        input.lookup = reinterpret_cast<TargetLookup>(image + skip_bound.lookup.rva);
        input.distance = reinterpret_cast<Distance>(image + skip_bound.distance.rva);
        input.null_target = load<const unsigned char*>(image + skip_bound.null_target_global_rva);
    }
    skip_pass = SkipPass{};
    bool offloaded = false;
    if (input.ids && input.crafts) {
        try {
            const std::uint32_t capacity = load<std::uint32_t>(input.crafts + table_capacity);
            if (table.size() < capacity) table.resize(capacity);
            if (input.decide && decisions.size() < static_cast<std::size_t>(crafts)) decisions.resize(static_cast<std::size_t>(crafts));
            OffloadItems items;
            items.count = static_cast<std::size_t>(crafts);
            items.result_size = sizeof(Computed);
            items.context = &input;
            items.compute = &compute_speed;
            items.apply = &keep_speed;
            items.chunk = 128;
            items.minimum = 256;
            items.apply_anywhere = true;        // keep_speed: one slot and one decision per craft, a flag at most
            not_idle.store(false, std::memory_order_relaxed);
            offloaded = offload_items(site, items);
        } catch (...) {}
    }
    pass.active = offloaded;
    count(offloaded ? passes : passes_declined);
    if (offloaded && input.decide) {
        skip_pass.live = true;
        skip_pass.count = static_cast<std::size_t>(crafts);
        count(skip_passes);
    }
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

// An update differed from its decision: nothing is skipped for the rest of the session, with a log line.
void skip_mismatch() noexcept {
    count(skip_mismatches);
    skip_pass.live = false;
    skip_pass.expected = nullptr;
    if (skip_on.exchange(false, std::memory_order_relaxed))
        site.note("strike_craft_skip: an update differed from the workers' decision; nothing is skipped for the rest of the session");
}
// Engine-checked: the head lets a decided craft through to the engine, and its update is watched.
void expect(const Decision* decision) noexcept {
    skip_pass.expected = decision;
    skip_pass.speed_seen = false;
    skip_pass.hit_seen = false;
}
// The watched update has ended (the next craft's head, or the loop's end): it must have stored the decided speed, and
// reached its target exactly when the decision said busy.
void resolve_expected() noexcept {
    const Decision* decision = skip_pass.expected;
    if (!decision) return;
    skip_pass.expected = nullptr;
    const bool busy = decision->verdict == StrikeCraftVerdict::busy;
    if (!skip_pass.speed_seen || skip_pass.hit_seen != busy) skip_mismatch();
    else count(busy ? busy_checked : idle_checked);
}

// head: `mov rax,[rbp+ids] ; mov edx,[r12+rax] ; mov eax,edx ; and eax,mask`, the loop's head for the craft at index
// esi (r12 is the index times 4). Continuation 0 goes on with the engine's lookup, 1 to the loop's step: an idle
// craft's update would store its new speed and return, and the loop would go on.
void head_run(MidContext& c) noexcept {
    const auto* manager = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbp]);
    const unsigned char* ids = load<const unsigned char*>(manager + manager_ids);
    const std::uint32_t id = load<std::uint32_t>(ids + c.gpr[MidContext::r12]);
    c.gpr[MidContext::rdx] = id;
    c.gpr[MidContext::rax] = id & slot_mask;
    c.continuation = 0;
    resolve_expected();
    if (!skip_pass.live) {
        if (skip_pass.count) count(after_engine);
        return;
    }
    const std::size_t index = static_cast<std::uint32_t>(c.gpr[MidContext::rsi]);
    const Decision* decision = index < skip_pass.count ? &decisions[index] : nullptr;
    if (!decision || decision->id != id || decision->verdict == StrikeCraftVerdict::unknown) {
        skip_pass.live = false;
        count(unknown_craft);
        return;
    }
    if (decision->verdict == StrikeCraftVerdict::busy) {
        skip_pass.live = false;
        count(busy_craft);
        if (pass.engine_checked) expect(decision);
        return;
    }
    if (pass.engine_checked) { expect(decision); return; }
    if (!skip_on.load(std::memory_order_relaxed) || site.state() != OffloadState::active) {
        skip_pass.live = false;
        count(after_engine);
        return;
    }
    // The craft's own field; the engine stores it whatever it held, and nothing else reads it before the craft's turn.
    unsigned char* speed = const_cast<unsigned char*>(decision->craft) + craft_speed;
    if (load<std::int64_t>(speed) != decision->new_speed) store<std::int64_t>(speed, decision->new_speed);
    count(skipped);
    c.continuation = 1;
}

// One craft's new speed, stored by whichever thread runs its index (skip_whole_pass): each index its own craft.
void store_new_speed(void*, std::size_t i) noexcept {
    unsigned char* speed = const_cast<unsigned char*>(decisions[i].craft) + craft_speed;
    if (load<std::int64_t>(speed) != decisions[i].new_speed) store<std::int64_t>(speed, decisions[i].new_speed);
}
// The whole pass's stores run on the worker pool in chunks of this many craft, from this many craft up.
constexpr std::size_t whole_pass_chunk = 256, whole_pass_parallel_from = 2048;

// The whole pass idle, on a pass that is not engine-checked: every update would store its craft's new speed and
// return, and no craft would be removed, so the loop's only effect is those stores, each to its own craft, in any
// order. They are made here and the manager goes on at its epilogue. True when the pass was skipped.
// The stores run on the worker pool, which returns only after every index ran. One thread walking every craft's line
// and every decision's line in turn held the main thread about 19 ms a game day in run N: with the lean passes the
// workers wrote the decisions, so none of those lines was in the main thread's cache.
bool skip_whole_pass() noexcept {
    if (!skip_pass.live || pass.engine_checked || not_idle.load(std::memory_order_relaxed) ||
        !skip_on.load(std::memory_order_relaxed) || site.state() != OffloadState::active)
        return false;
    parallel_for(skip_pass.count, &store_new_speed, nullptr, whole_pass_chunk, whole_pass_parallel_from);
    skipped.fetch_add(skip_pass.count, std::memory_order_relaxed);
    count(whole_passes);
    skip_pass.live = false;
    return true;
}

// prepare: `mov esi,[rbp+count] ; sub esi,1 ; mov [rsp+spill],esi ; js exit`, then the offloaded pass. Continuation 0
// is the loop, 1 the exit; a pass the skip took whole goes to the exit too.
void prepare_run(MidContext& c) noexcept {
    const auto* manager = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbp]);
    const std::int32_t crafts = load<std::int32_t>(manager + manager_count);
    const std::int32_t last = static_cast<std::int32_t>(static_cast<std::uint32_t>(crafts) - 1u);
    c.gpr[MidContext::rsi] = static_cast<std::uint32_t>(last);
    store<std::int32_t>(reinterpret_cast<unsigned char*>(c.gpr[MidContext::rsp]) + prepare_spill, last);
    pass.active = false;
    if (last < 0) { c.continuation = 1; return; }
    begin_pass(manager, crafts);
    c.continuation = skip_whole_pass() ? 1 : 0;
}

// end: `mov rbx,[rsp+spill]`; the pass is over.
void end_run(MidContext& c) noexcept {
    c.gpr[MidContext::rbx] = load<std::uint64_t>(reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rsp]) + end_spill);
    pass.active = false;
    resolve_expected();
    skip_pass.live = false;
}

// serve: rax is the ship's modifier container, rsi the craft. A usable entry skips the engine's computation: the
// update continues where the speed is first used, with the registers the engine's code leaves there.
// Those are the five the path through the computation and the check site leaves at `served` (update +0x366) for what
// follows: rbx the top speed, rax its copy and rcx the craft's speed (the check site's two instructions, which a served
// craft does not run), r12 the division magic the computation loads at +0x1de, and r14 the 0xffffffff it loads at
// +0x28a. The update's shape (UPDATE_SHAPE, tools/strike_craft_speed.py) fixes every instruction, so on a build whose
// shape matches, the code after `served` sees what the engine's own path would leave. On a build whose shape changed,
// a porter reads again which registers the code after `served` reads before it writes them, and changes this run with it.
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
    // strike_craft_skip, engine-checked: the watched update stores the speed its decision says.
    if (skip_pass.expected && skip_pass.expected->craft == craft) {
        const std::int64_t step = add(load<std::int64_t>(craft + craft_speed), acceleration);
        if ((step < engine ? step : engine) == skip_pass.expected->new_speed) skip_pass.speed_seen = true;
        else skip_mismatch();
    }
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
    if (skip_pass.expected && skip_pass.expected->craft == reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rsi]))
        skip_pass.hit_seen = true;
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
                                 {activity_work, "passes computed on the workers (served, or stored by the whole-pass skip)"},
                                 {activity_other, "engine speeds checked equal"},
                                 {activity_other, "after a hit: taken from the table"},
                                 {activity_other, "after a hit: checked equal"},
                                 {activity_other, "after a hit: differed"},
                                 {activity_declined, "pass not offloaded"},
                                 {activity_declined, "no usable entry"}},
                                &read_activity};

void read_skip_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const StrikeCraftSkipTotals t = strike_craft_skip_totals();
    out[0] = t.skipped; out[1] = t.whole_passes; out[2] = t.idle_checked; out[3] = t.busy_checked; out[4] = t.after_engine;
    out[5] = t.busy; out[6] = t.unknown; out[7] = t.mismatches;
}
ActivityCounter skip_activity{"strike_craft_skip", Feature2::strike_craft_skip,
                              {{activity_work, "craft skipped (lookup, flags and update)"},
                               {activity_other, "passes skipped whole (every craft idle)"},
                               {activity_other, "engine-checked: idle updates as decided"},
                               {activity_other, "engine-checked: busy updates as decided"},
                               {activity_declined, "after the pass's first engine update"},
                               {activity_declined, "in range of the target"},
                               {activity_declined, "undecided (unproven code, dead, returned)"},
                               {activity_other, "updates that differed (the skip ends)"}},
                              &read_skip_activity};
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

// What a porter re-checks on a new build. tools/strike_craft_speed.py finds the update by the strike_craft.cpp path it
// loads, and both routines by their instruction shapes. A shape that still matches keeps every offset in strike_shape,
// the five runs and the continuations. A shape that changed needs every REVIEWED_LINES entry, the runs' bytes and the
// serve run's registers read again before the manifest's state is raised. The relations below are what each run's
// continuation relies on: the loop starts right after the prepare run, the end run is the exit's first instruction,
// the serve run's continuations are the instruction after it and the one after the check site, and the hit run's are
// the instruction after it (the flag clear) and its jump's target, later inside the update.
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
    skip_pass = SkipPass{};
    skip_on.store(skip_configured);
    for (auto* counter : {&skipped, &skip_passes, &whole_passes, &idle_checked, &busy_checked, &after_engine, &busy_craft,
                          &unknown_craft, &skip_mismatches})
        counter->store(0);
}

bool strike_craft_skip_routines_match(const unsigned char* base, const StrikeCraftSpeedLayout& speed,
                                      const StrikeCraftSkipLayout& l) noexcept {
    for (const Routine* r : {&l.manager, &l.lookup, &l.distance})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    return l.manager.rva == speed.manager.rva && l.manager.size == speed.manager.size && run_matches(base, l.head, l.manager) &&
           l.head_resume == l.head.site + l.head.length && l.next_craft > l.head_resume &&
           l.next_craft < l.manager.rva + l.manager.size && l.null_target_global_rva;
}

void configure_strike_craft_skip(unsigned char* base, std::size_t image_size, const StrikeCraftSkipLayout& layout) noexcept {
    code_begin = base;
    code_end = base + image_size;
    skip_bound = layout;
    skip_pass = SkipPass{};
    skip_configured = true;
    skip_on.store(true);
}

std::size_t strike_craft_skip_specs(unsigned char* base, const StrikeCraftSkipLayout& l,
                                    MidHookSpec (&specs)[strike_craft_skip_runs]) noexcept {
    MidHookSpec s;
    s.site = base + l.head.site;
    s.length = l.head.length;
    s.original = l.head.original;
    s.handler = &head_run;
    s.continuations[0] = base + l.head_resume;
    s.continuations[1] = base + l.next_craft;
    s.continuation_count = 2;
    specs[0] = s;
    return strike_craft_skip_runs;
}

StrikeCraftSkipTotals strike_craft_skip_totals() noexcept {
    StrikeCraftSkipTotals t;
    t.skipped = skipped.load(); t.passes = skip_passes.load(); t.whole_passes = whole_passes.load();
    t.idle_checked = idle_checked.load();
    t.busy_checked = busy_checked.load(); t.after_engine = after_engine.load(); t.busy = busy_craft.load();
    t.unknown = unknown_craft.load(); t.mismatches = skip_mismatches.load();
    return t;
}

bool strike_craft_skip_active() noexcept {
    return skip_on.load(std::memory_order_relaxed) && site.state() == OffloadState::active;
}
}
