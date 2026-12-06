#include "ship_step_skip.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include "offload.hpp"
#include <atomic>
#include <cstring>
#include <vector>
#include <xmmintrin.h>

namespace smt {
namespace {
using namespace ship_step_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }

// The engine's object lookup: the table's slot for the id's index, when it holds an object with that id.
const unsigned char* lookup(const unsigned char* objects, std::uint32_t id, std::size_t id_offset) noexcept {
    if (!objects) return nullptr;
    const std::uint32_t index = id & slot_mask;
    if (index >= load<std::uint32_t>(objects + table_capacity)) return nullptr;
    const unsigned char* object = load<const unsigned char*>(load<const unsigned char*>(objects + table_slots) + index * slot_size + slot_object);
    return object && load<std::uint32_t>(object + id_offset) == id ? object : nullptr;
}

// The step's fleet: the table's, or the engine's stand-in when the id has none.
const unsigned char* fleet_of(const unsigned char* ship, const unsigned char* fleets, const unsigned char* null_fleet) noexcept {
    const unsigned char* fleet = lookup(fleets, load<std::uint32_t>(ship + ship_fleet_id), fleet_id);
    return fleet ? fleet : null_fleet;
}

// What the step's combat byte would be: the fleet's combat part has participants and the fleet is engaged. False with
// `known` cleared when a pointer the step follows is null (the step would fault; the engine is left to it).
bool in_combat(const unsigned char* fleet, bool& known) noexcept {
    const unsigned char* combat = fleet ? load<const unsigned char*>(fleet + fleet_combat) : nullptr;
    known = combat != nullptr;
    return known && load<std::int32_t>(combat + combat_participants) != 0 && load<std::int32_t>(fleet + fleet_engaged) != 0;
}

// The two facts the step's walk gives: the combat byte, and whether any group holds a hangar.
struct Walk {
    bool known = false, combat = false, hangars = false;
    std::uint32_t hangar_total = 0;
    const unsigned char* fleet = nullptr;
};
Walk walk(const unsigned char* ship, const unsigned char* fleets, const unsigned char* null_fleet) noexcept {
    Walk w;
    if (!ship) return w;
    w.fleet = fleet_of(ship, fleets, null_fleet);
    w.combat = in_combat(w.fleet, w.known);
    if (!w.known) return w;
    const std::int32_t groups = load<std::int32_t>(ship + ship_group_count);
    const unsigned char* list = groups > 0 ? load<const unsigned char*>(ship + ship_groups) : nullptr;
    for (std::int32_t g = 0; g < groups; ++g) {
        const unsigned char* group = list ? load<const unsigned char*>(list + static_cast<std::size_t>(g) * 8) : nullptr;
        if (!group) { w.known = false; return w; }
        const std::int32_t held = load<std::int32_t>(group + group_hangar_count);
        if (held > 0) { w.hangars = true; w.hangar_total += static_cast<std::uint32_t>(held); }
    }
    return w;
}

ShipStepState state_of(const Walk& w) noexcept {
    if (!w.known) return ShipStepState::unknown;
    if (w.combat) return ShipStepState::in_combat;
    return w.hangars ? ShipStepState::hangars : ShipStepState::no_op;
}

// --- The pass (the main thread only, except where a member says otherwise) ----------------------------------------
unsigned char* image = nullptr;
ShipStepSkipLayout bound{};
OffloadSite site{"ship_step_skip"};

// By the loop's index; an entry counts only with this pass's number and the same ship.
struct Entry {
    const unsigned char* ship = nullptr;
    const unsigned char* fleet = nullptr;       // the fleet the walk found (micro_prefetch's read-ahead)
    std::uint32_t pass = 0;
    std::uint8_t known = 0, combat = 0, hangars = 0;
    std::uint32_t refill = 0;                   // 1-based into `refills` of this pass; 0: the engine's step
};
std::vector<Entry> table;

struct Pass {
    bool active = false;                        // the table holds this pass's entries
    bool engine_checked = false;                // nothing is skipped: the engine runs every step and the check compares
    std::uint32_t number = 0;
    std::size_t count = 0;                      // the entries the workers made
};
Pass pass;
std::uint64_t passes_begun = 0;
std::uint32_t check_first = ship_step_check_first, check_every = ship_step_check_every;

std::atomic<std::uint64_t> skipped{0}, passes{0}, passes_declined{0}, engine_checked{0}, combat_steps{0}, hangar_steps{0},
    combat_began{0}, no_entry{0}, mismatches{0};
void count(std::atomic<std::uint64_t>& counter) noexcept { counter.fetch_add(1, std::memory_order_relaxed); }

// What the workers read of the pass, fixed before they start.
struct PassInput {
    const unsigned char* const* ships = nullptr;
    const unsigned char* fleets = nullptr;
    const unsigned char* null_fleet = nullptr;
};
// One ship's result; every byte is written, so two runs compare byte for byte.
struct Walked { const unsigned char* ship; const unsigned char* fleet; std::uint8_t known, combat, hangars, refillable, unused[4]; };

// On a worker. Reads the ship, its fleet, the fleet's combat part and the ship's groups; writes only `result`. It also
// loads the lines the loop itself reads next (the ship's kind, flags and counter, the fleet's kind), so the main
// thread finds them in the shared cache; their values are not used.
void walk_ship(void* context, std::size_t index, void* result) {
    const auto& in = *static_cast<const PassInput*>(context);
    Walked out{};
    out.ship = in.ships[index];
    const Walk w = walk(out.ship, in.fleets, in.null_fleet);
    out.fleet = w.fleet;
    out.known = w.known;
    out.combat = w.combat;
    out.hangars = w.hangars;
    out.refillable = w.known && !w.combat && w.hangars && w.hangar_total <= hangar_refill_max;
    if (out.ship && w.fleet) {
        const volatile unsigned char* lines[] = {out.ship + ship_kind, out.ship + ship_flags, out.ship + ship_counter,
                                                 w.fleet + fleet_kind};
        for (const volatile unsigned char* line : lines) (void)*line;
    }
    std::memcpy(result, &out, sizeof out);
}

// --- The hangar refill (feature hangar_refill), a second pass in the same prepare run -----------------------------
bool refill_armed = false;
HangarRefillLayout refill_bound{};
OffloadSite refill_site{"hangar_refill"};
constexpr std::size_t none = static_cast<std::size_t>(-1);

// One hangar's two values, as the update stored them in the copy.
struct Refill { const unsigned char* hangar; std::int64_t stock, progress; };
// One ship's hangars; every byte is written, so two runs compare byte for byte.
struct ShipRefill {
    const unsigned char* ship;
    std::uint32_t index, count;                 // the ship's place in the loop's list; its hangars (0: none usable)
    Refill hangar[hangar_refill_max];
};
std::vector<std::uint32_t> refill_ships;        // the loop's indices of the ships the walk found refillable
std::vector<ShipRefill> refills;
struct RefillPass { bool active = false, engine_checked = false; };
RefillPass refill_pass;
std::size_t refill_pending = none;              // a ship whose step ran beside its refill: compared at the next ship
std::uint64_t refills_begun = 0;
std::uint32_t refill_first = hangar_refill_check_first, refill_every = hangar_refill_check_every;
std::atomic<std::uint64_t> refilled{0}, refill_hangars{0}, refill_passes{0}, refill_declined{0}, refill_too_many{0},
    refill_checked{0}, refill_mismatches{0};

// On the main thread, in index order: the table's entry for the ship.
void keep_entry(void*, std::size_t index, const void* result) {
    Walked in;
    std::memcpy(&in, result, sizeof in);
    table[index] = {in.ship, in.fleet, pass.number, in.known, in.combat, in.hangars, 0};
    if (refill_armed && in.refillable) refill_ships.push_back(static_cast<std::uint32_t>(index));
}

struct RefillInput {
    const std::uint32_t* ships = nullptr;
    const Entry* entries = nullptr;
    const unsigned char* fleets = nullptr;
    const unsigned char* null_fleet = nullptr;
    HangarUpdate update = nullptr;
};

// On a worker. The engine's hangar update on a copy of each of the ship's hangars, with the step's context and its
// combat byte clear; writes only `result` (and the copies on its own stack).
void refill_ship(void* context, std::size_t k, void* result) {
    const auto& in = *static_cast<const RefillInput*>(context);
    ShipRefill out{};
    out.index = in.ships[k];
    out.ship = in.entries[out.index].ship;
    const HangarContext step_context{out.ship, fleet_of(out.ship, in.fleets, in.null_fleet), 0, {}};
    const std::int32_t groups = load<std::int32_t>(out.ship + ship_group_count);
    const unsigned char* list = load<const unsigned char*>(out.ship + ship_groups);
    std::uint32_t count = 0;
    bool usable = list != nullptr;
    for (std::int32_t g = 0; usable && g < groups; ++g) {
        const unsigned char* group = load<const unsigned char*>(list + static_cast<std::size_t>(g) * 8);
        const std::int32_t held = group ? load<std::int32_t>(group + group_hangar_count) : -1;
        const unsigned char* hangars = held > 0 ? load<const unsigned char*>(group + group_hangars) : nullptr;
        if (!group || (held > 0 && !hangars)) { usable = false; break; }
        for (std::int32_t h = 0; h < held; ++h) {
            const unsigned char* hangar = load<const unsigned char*>(hangars + static_cast<std::size_t>(h) * 8);
            if (!hangar || count == hangar_refill_max) { usable = false; break; }
            alignas(16) unsigned char copy[hangar_size];
            std::memcpy(copy, hangar, hangar_size);
            in.update(copy, &step_context);
            out.hangar[count++] = {hangar, load<std::int64_t>(copy + hangar_stock), load<std::int64_t>(copy + hangar_progress)};
        }
    }
    out.count = usable ? count : 0;
    if (!usable) std::memset(out.hangar, 0, sizeof out.hangar);
    std::memcpy(result, &out, sizeof out);
}

// On the main thread, in order: the ship's entry points at its refill.
void keep_refill(void*, std::size_t k, const void* result) {
    std::memcpy(&refills[k], result, sizeof(ShipRefill));
    if (refills[k].count) table[refills[k].index].refill = static_cast<std::uint32_t>(k + 1);
    else count(refill_too_many);
}

void begin_refill(const unsigned char* fleets, const unsigned char* null_fleet) noexcept {
    refill_pass = RefillPass{};
    if (refill_ships.empty()) return;
    refill_pass.engine_checked = refills_begun < refill_first || (refill_every && refills_begun % refill_every == 0);
    ++refills_begun;
    bool offloaded = false;
    try {
        refills.resize(refill_ships.size());
        static RefillInput input;
        input.ships = refill_ships.data();
        input.entries = table.data();
        input.fleets = fleets;
        input.null_fleet = null_fleet;
        input.update = reinterpret_cast<HangarUpdate>(image + refill_bound.update.rva);
        OffloadItems items;
        items.count = refill_ships.size();
        items.result_size = sizeof(ShipRefill);
        items.context = &input;
        items.compute = &refill_ship;
        items.apply = &keep_refill;
        items.chunk = 4;
        items.minimum = 8;
        offloaded = offload_items(refill_site, items);
    } catch (...) {}
    refill_pass.active = offloaded;
    count(offloaded ? refill_passes : refill_declined);
}

// The ship before this one ran its step beside a refill: every hangar must hold the pass's two values.
void compare_pending() noexcept {
    if (refill_pending == none) return;
    const std::size_t k = refill_pending;
    refill_pending = none;
    if (!refill_pass.active || k >= refills.size()) return;
    const ShipRefill& r = refills[k];
    for (std::uint32_t h = 0; h < r.count; ++h)
        if (load<std::int64_t>(r.hangar[h].hangar + hangar_stock) != r.hangar[h].stock ||
            load<std::int64_t>(r.hangar[h].hangar + hangar_progress) != r.hangar[h].progress) {
            count(refill_mismatches);
            refill_site.leave(OffloadState::failed, OffloadReason::mismatch, r.index);
            return;
        }
    count(refill_checked);
}

// The ship's refill, when the pass made one for it and it is still this ship's.
const ShipRefill* refill_of(const Entry& entry, const unsigned char* ship) noexcept {
    if (!refill_pass.active || entry.refill == 0 || entry.refill > refills.size()) return nullptr;
    const ShipRefill& r = refills[entry.refill - 1];
    return r.ship == ship && r.count ? &r : nullptr;
}

// --- micro_prefetch's read-ahead in the ship loop (main thread only) -----------------------------------------------
std::atomic<std::uint64_t>* prefetch_asked = nullptr;      // armed when non-null: micro_prefetch's ship count
ShipPrefetchObserver prefetch_observer = nullptr;          // tests only
std::size_t asked_through = 0;                             // this pass's entries below this were asked for
const unsigned char* last_fleet_asked = nullptr;

inline void prefetch(const unsigned char* address) noexcept {
    if (prefetch_observer) prefetch_observer(address);
    _mm_prefetch(reinterpret_cast<const char*>(address), _MM_HINT_T0);
}

// At the serve run of the ship at `index`: every entry of this pass up to the distance ahead not asked for yet has its
// ship's lines asked for, and its fleet's when the entry before it named another fleet. A ship that never reaches the
// serve run (its flags send it past) is still asked for by the next one that does.
void ask_ships_ahead(std::size_t index) noexcept {
    using namespace ship_prefetch_shape;
    const std::size_t to = index + distance + 1 < pass.count ? index + distance + 1 : pass.count;
    for (std::size_t k = asked_through > index + 1 ? asked_through : index + 1; k < to; ++k) {
        const Entry& e = table[k];
        if (e.pass != pass.number || !e.ship) continue;
        for (const std::size_t field : ship_fields) prefetch(e.ship + field);
        if (e.fleet && e.fleet != last_fleet_asked)
            for (const std::size_t field : fleet_fields) prefetch(e.fleet + field);
        last_fleet_asked = e.fleet;
        prefetch_asked->store(prefetch_asked->load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }
    if (to > asked_through) asked_through = to;
}

void begin_pass(std::int64_t loop_count) noexcept {
    pass.active = false;
    pass.count = 0;
    asked_through = 0;
    last_fleet_asked = nullptr;
    refill_pass = RefillPass{};
    refill_pending = none;
    refill_ships.clear();
    if (++pass.number == 0) pass.number = 1;
    pass.engine_checked = passes_begun < check_first || (check_every && passes_begun % check_every == 0);
    ++passes_begun;
    static PassInput input;
    input.ships = load<const unsigned char* const*>(image + bound.ship_list_global_rva);
    input.fleets = load<const unsigned char*>(image + bound.fleet_table_global_rva);
    input.null_fleet = load<const unsigned char*>(image + bound.null_fleet_global_rva);
    const std::int64_t listed = load<std::int32_t>(image + bound.ship_count_global_rva);
    const std::int64_t ships = loop_count < listed ? loop_count : listed;
    bool offloaded = false;
    if (input.ships && ships > 0) {
        try {
            if (table.size() < static_cast<std::size_t>(ships)) table.resize(static_cast<std::size_t>(ships));
            OffloadItems items;
            items.count = static_cast<std::size_t>(ships);
            items.result_size = sizeof(Walked);
            items.context = &input;
            items.compute = &walk_ship;
            items.apply = &keep_entry;
            items.chunk = 64;
            items.minimum = 256;
            offloaded = offload_items(site, items);
        } catch (...) {}
    }
    pass.active = offloaded;
    if (offloaded) pass.count = static_cast<std::size_t>(ships);
    count(offloaded ? passes : passes_declined);
    if (offloaded && refill_armed) begin_refill(input.fleets, input.null_fleet);
}

// prepare: `mov r15d,esi ; mov rdi,rsi`, the loop's set-up; then the offloaded pass. r12 holds the loop's count.
void prepare_run(MidContext& c) noexcept {
    c.gpr[MidContext::r15] = static_cast<std::uint32_t>(c.gpr[MidContext::rsi]);
    c.gpr[MidContext::rdi] = c.gpr[MidContext::rsi];
    c.continuation = 0;
    begin_pass(static_cast<std::int64_t>(c.gpr[MidContext::r12]));
}

// serve: `shr ecx,8 ; test cl,1 ; jne after ; mov rcx,rbx`, right before the step call. rbx is the ship and rdi its
// index in the loop's list. Continuation 0 is the step call, 1 the instruction after it.
void serve_run(MidContext& c) noexcept {
    compare_pending();
    if (prefetch_asked && pass.active && c.gpr[MidContext::rdi] < pass.count)
        ask_ships_ahead(static_cast<std::size_t>(c.gpr[MidContext::rdi]));
    const std::uint32_t flags = static_cast<std::uint32_t>(c.gpr[MidContext::rcx]) >> 8;
    c.gpr[MidContext::rcx] = flags;
    if (flags & 1) { c.continuation = 1; return; }      // the engine's own branch past the step
    c.gpr[MidContext::rcx] = c.gpr[MidContext::rbx];
    c.continuation = 0;
    const auto* ship = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbx]);
    const std::uint64_t index = c.gpr[MidContext::rdi];
    if (!pass.active || index >= pass.count) { count(no_entry); return; }
    const Entry& entry = table[static_cast<std::size_t>(index)];
    if (entry.pass != pass.number || entry.ship != ship || !entry.known) { count(no_entry); return; }
    const unsigned char* fleets = load<const unsigned char*>(image + bound.fleet_table_global_rva);
    const unsigned char* null_fleet = load<const unsigned char*>(image + bound.null_fleet_global_rva);
    if (pass.engine_checked) {
        // The engine runs the step; the walk is made again here, at the call, and must find the hangars the workers
        // found. Combat may begin inside the loop, so the combat byte is only counted.
        const Walk now = walk(ship, fleets, null_fleet);
        if (now.known && now.combat && !entry.combat) count(combat_began);
        if (!now.known || now.hangars != static_cast<bool>(entry.hangars)) {
            count(mismatches);
            site.leave(OffloadState::failed, OffloadReason::mismatch, index);
        } else {
            count(engine_checked);
        }
        if (now.known && !now.combat && refill_of(entry, ship)) refill_pending = entry.refill - 1;
        return;
    }
    if (entry.combat) { count(combat_steps); return; }
    if (entry.hangars) {
        const ShipRefill* r = refill_of(entry, ship);
        if (!r) { count(hangar_steps); return; }
        bool known_now = false;
        if (in_combat(fleet_of(ship, fleets, null_fleet), known_now) || !known_now) { count(combat_began); return; }
        if (refill_pass.engine_checked || refill_site.state() != OffloadState::active ||
            site.state() != OffloadState::active) {
            refill_pending = entry.refill - 1;
            count(hangar_steps);
            return;
        }
        for (std::uint32_t h = 0; h < r->count; ++h) {
            auto* hangar = const_cast<unsigned char*>(r->hangar[h].hangar);
            std::memcpy(hangar + hangar_stock, &r->hangar[h].stock, sizeof(std::int64_t));
            std::memcpy(hangar + hangar_progress, &r->hangar[h].progress, sizeof(std::int64_t));
        }
        count(refilled);
        refill_hangars.fetch_add(r->count, std::memory_order_relaxed);
        c.continuation = 1;
        return;
    }
    if (site.state() != OffloadState::active) { count(no_entry); return; }
    bool known = false;
    if (in_combat(fleet_of(ship, fleets, null_fleet), known) || !known) { count(combat_began); return; }
    count(skipped);
    c.continuation = 1;
}

bool run_matches(const unsigned char* base, const MidSite& run, const Routine& routine) noexcept {
    return run.routine.rva == routine.rva && run.length >= mid_hook_min_length && run.length <= mid_hook_max_length &&
           run.site >= routine.rva && run.site + run.length <= routine.rva + routine.size &&
           std::memcmp(base + run.site, run.original, run.length) == 0;
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const ShipStepSkipTotals t = ship_step_skip_totals();
    out[0] = t.skipped; out[1] = t.passes; out[2] = t.engine_checked; out[3] = t.in_combat; out[4] = t.hangars;
    out[5] = t.passes_declined; out[6] = t.combat_began; out[7] = t.no_entry;
}
ActivityCounter ship_step_activity{"ship_step_skip", Feature2::ship_step_skip,
                                   {{activity_work, "ship steps skipped (out of combat, no hangar)"},
                                    {activity_other, "passes walked on the workers"},
                                    {activity_other, "engine-checked steps equal"},
                                    {activity_other, "steps run: in combat"},
                                    {activity_other, "steps run: hangars"},
                                    {activity_declined, "pass not offloaded"},
                                    {activity_declined, "combat began before the step"},
                                    {activity_declined, "no usable entry"}},
                                   &read_activity};

void read_refill_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const HangarRefillTotals t = hangar_refill_totals();
    out[0] = t.refilled; out[1] = t.hangars; out[2] = t.passes; out[3] = t.engine_checked; out[4] = t.declined;
    out[5] = t.too_many; out[6] = 0; out[7] = 0;
}
ActivityCounter hangar_refill_activity{"hangar_refill", Feature2::hangar_refill,
                                       {{activity_work, "ship steps skipped: hangars refilled from the workers"},
                                        {activity_other, "hangars refilled"},
                                        {activity_other, "refill passes on the workers"},
                                        {activity_other, "engine-checked ships equal"},
                                        {activity_declined, "refill pass not offloaded"},
                                        {activity_declined, "ship with hangars not refilled"}},
                                       &read_refill_activity};
}

ShipStepState classify_ship_step(const unsigned char* ship, const unsigned char* fleets, const unsigned char* null_fleet) noexcept {
    return state_of(walk(ship, fleets, null_fleet));
}

bool ship_step_skip_routines_match(const unsigned char* base, const ShipStepSkipLayout& l) noexcept {
    for (const Routine* r : {&l.micro, &l.step})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    return run_matches(base, l.prepare, l.micro) && run_matches(base, l.serve, l.micro) &&
           l.loop == l.prepare.site + l.prepare.length && l.step_call == l.serve.site + l.serve.length &&
           l.after_step == l.step_call + 5 && l.ship_count_global_rva && l.ship_list_global_rva &&
           l.fleet_table_global_rva && l.null_fleet_global_rva;
}

void configure_ship_step_skip(unsigned char* base, const ShipStepSkipLayout& layout) noexcept {
    image = base;
    bound = layout;
    pass = Pass{};
}

std::size_t ship_step_skip_specs(unsigned char* base, const ShipStepSkipLayout& l,
                                 MidHookSpec (&specs)[ship_step_skip_runs]) noexcept {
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
    specs[0] = spec(l.prepare, &prepare_run, l.loop, 0);
    specs[1] = spec(l.serve, &serve_run, l.step_call, l.after_step);
    return ship_step_skip_runs;
}

ShipStepSkipTotals ship_step_skip_totals() noexcept {
    ShipStepSkipTotals t;
    t.skipped = skipped.load(); t.passes = passes.load(); t.passes_declined = passes_declined.load();
    t.engine_checked = engine_checked.load(); t.in_combat = combat_steps.load(); t.hangars = hangar_steps.load();
    t.combat_began = combat_began.load(); t.no_entry = no_entry.load(); t.mismatches = mismatches.load();
    return t;
}

bool ship_step_skip_active() noexcept { return site.state() == OffloadState::active; }

bool hangar_refill_routines_match(const unsigned char* base, const HangarRefillLayout& l) noexcept {
    for (const Routine* r : {&l.update, &l.capacity})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    if (!l.hangar_call || base[l.hangar_call] != 0xe8) return false;
    std::int32_t rel;
    std::memcpy(&rel, base + l.hangar_call + 1, sizeof rel);
    return l.hangar_call + 5 + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(rel)) == l.update.rva;
}

void configure_hangar_refill(unsigned char*, const HangarRefillLayout& layout) noexcept {
    refill_bound = layout;
    refill_armed = true;
    refill_pass = RefillPass{};
    refill_pending = none;
}

HangarRefillTotals hangar_refill_totals() noexcept {
    HangarRefillTotals t;
    t.refilled = refilled.load(); t.hangars = refill_hangars.load(); t.passes = refill_passes.load();
    t.declined = refill_declined.load(); t.too_many = refill_too_many.load(); t.engine_checked = refill_checked.load();
    t.mismatches = refill_mismatches.load();
    return t;
}

bool hangar_refill_active() noexcept { return refill_site.state() == OffloadState::active; }

void configure_ship_prefetch(std::atomic<std::uint64_t>* asked) noexcept {
    prefetch_asked = asked;
    asked_through = 0;
    last_fleet_asked = nullptr;
}

void set_ship_prefetch_observer(ShipPrefetchObserver observer) noexcept { prefetch_observer = observer; }

void reset_hangar_refill_for_tests(std::uint32_t first, std::uint32_t every) noexcept {
    refill_first = first;
    refill_every = every;
    refills_begun = 0;
    refill_armed = false;
    refill_pass = RefillPass{};
    refill_pending = none;
    refill_site.reset_for_tests({first, every, false});
    for (auto* counter : {&refilled, &refill_hangars, &refill_passes, &refill_declined, &refill_too_many, &refill_checked,
                          &refill_mismatches})
        counter->store(0);
}

void reset_ship_step_skip_for_tests(std::uint32_t first, std::uint32_t every) noexcept {
    check_first = first;
    check_every = every;
    passes_begun = 0;
    pass = Pass{};
    site.reset_for_tests({first, every, false});
    for (auto* counter : {&skipped, &passes, &passes_declined, &engine_checked, &combat_steps, &hangar_steps,
                          &combat_began, &no_entry, &mismatches})
        counter->store(0);
}
}
