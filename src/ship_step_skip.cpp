#include "ship_step_skip.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include "offload.hpp"
#include <atomic>
#include <cstring>
#include <vector>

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
struct Walk { bool known = false, combat = false, hangars = false; const unsigned char* fleet = nullptr; };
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
        if (load<std::int32_t>(group + group_hangar_count) > 0) { w.hangars = true; break; }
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
struct Entry { const unsigned char* ship = nullptr; std::uint32_t pass = 0; std::uint8_t known = 0, combat = 0, hangars = 0; };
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
struct Walked { const unsigned char* ship; std::uint8_t known, combat, hangars, unused[5]; };

// On a worker. Reads the ship, its fleet, the fleet's combat part and the ship's groups; writes only `result`. It also
// loads the lines the loop itself reads next (the ship's kind, flags and counter, the fleet's kind), so the main
// thread finds them in the shared cache; their values are not used.
void walk_ship(void* context, std::size_t index, void* result) {
    const auto& in = *static_cast<const PassInput*>(context);
    Walked out{};
    out.ship = in.ships[index];
    const Walk w = walk(out.ship, in.fleets, in.null_fleet);
    out.known = w.known;
    out.combat = w.combat;
    out.hangars = w.hangars;
    if (out.ship && w.fleet) {
        const volatile unsigned char* lines[] = {out.ship + ship_kind, out.ship + ship_flags, out.ship + ship_counter,
                                                 w.fleet + fleet_kind};
        for (const volatile unsigned char* line : lines) (void)*line;
    }
    std::memcpy(result, &out, sizeof out);
}

// On the main thread, in index order: the table's entry for the ship.
void keep_entry(void*, std::size_t index, const void* result) {
    Walked in;
    std::memcpy(&in, result, sizeof in);
    table[index] = {in.ship, pass.number, in.known, in.combat, in.hangars};
}

void begin_pass(std::int64_t loop_count) noexcept {
    pass.active = false;
    pass.count = 0;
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
        return;
    }
    if (entry.combat) { count(combat_steps); return; }
    if (entry.hangars) { count(hangar_steps); return; }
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
