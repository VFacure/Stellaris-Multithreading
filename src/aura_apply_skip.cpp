#include "aura_apply_skip.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include "offload.hpp"
#include <atomic>
#include <cstring>
#include <vector>

namespace smt {
namespace {
using namespace aura_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }

// The fleet's slot in the dispatcher's table, by the fleet's id, as the dispatcher's loop computes it.
const unsigned char* slot_of(const unsigned char* fleet, const unsigned char* table) noexcept {
    return table + static_cast<std::size_t>(load<std::uint32_t>(fleet + fleet_id) & slot_mask) * slot_size;
}

// --- The pass (the main thread only, except where a member says otherwise) ----------------------------------------
unsigned char* image = nullptr;
AuraApplySkipLayout bound{};
OffloadSite site{"aura_apply_skip"};

struct Entry { const unsigned char* fleet = nullptr; std::uint32_t pass = 0; std::uint8_t matches = 0; };
std::vector<Entry> table;

struct Pass {
    bool active = false;
    bool engine_checked = false;
    std::uint32_t number = 0;
    std::size_t count = 0;
    const unsigned char* const* list = nullptr;   // the loop's list when the workers ran
};
Pass pass;
std::uint64_t passes_begun = 0;
std::uint32_t check_first = aura_check_first, check_every = aura_check_every;

std::atomic<std::uint64_t> skipped{0}, passes{0}, passes_declined{0}, engine_checked{0}, changed{0}, no_entry{0},
    mismatches{0};
void count(std::atomic<std::uint64_t>& counter) noexcept { counter.fetch_add(1, std::memory_order_relaxed); }

AuraHash engine_hash() noexcept { return reinterpret_cast<AuraHash>(image + bound.hash.rva); }

struct PassInput {
    const unsigned char* const* fleets = nullptr;
    const unsigned char* slots = nullptr;
    AuraHash hash = nullptr;
};
struct Compared { const unsigned char* fleet; std::uint8_t matches, unused[7]; };

// On a worker. Reads the fleet's stored values and its slot, runs the engine's hash; writes only `result`.
void compare_fleet(void* context, std::size_t index, void* result) {
    const auto& in = *static_cast<const PassInput*>(context);
    Compared out{};
    out.fleet = in.fleets[index];
    if (out.fleet) out.matches = aura_slot_matches(out.fleet, slot_of(out.fleet, in.slots), in.hash);
    std::memcpy(result, &out, sizeof out);
}

// On the main thread, in index order.
void keep_entry(void*, std::size_t index, const void* result) {
    Compared in;
    std::memcpy(&in, result, sizeof in);
    table[index] = {in.fleet, pass.number, in.matches};
}

void begin_pass(const unsigned char* const* list, std::int64_t fleets) noexcept {
    pass.active = false;
    pass.count = 0;
    pass.list = list;
    // A table entry carries the number of the pass that wrote it, and a zeroed entry was written by no pass, so the
    // number never takes 0 when it wraps.
    if (++pass.number == 0) pass.number = 1;
    pass.engine_checked = passes_begun < check_first || (check_every && passes_begun % check_every == 0);
    ++passes_begun;
    static PassInput input;
    input.fleets = list;
    input.slots = load<const unsigned char*>(image + bound.result_table_global_rva);
    input.hash = engine_hash();
    bool offloaded = false;
    if (list && input.slots && fleets > 0) {
        try {
            // The table only grows. An entry left from an earlier, longer pass is never read: the serve takes an entry
            // only when it carries this pass's number and this fleet.
            if (table.size() < static_cast<std::size_t>(fleets)) table.resize(static_cast<std::size_t>(fleets));
            OffloadItems items;
            items.count = static_cast<std::size_t>(fleets);
            items.result_size = sizeof(Compared);
            items.context = &input;
            items.compute = &compare_fleet;
            items.apply = &keep_entry;
            items.chunk = 32;
            items.minimum = 128;
            offloaded = offload_items(site, items);
        } catch (...) {}
    }
    pass.active = offloaded;
    if (offloaded) pass.count = static_cast<std::size_t>(fleets);
    count(offloaded ? passes : passes_declined);
}

// prepare: `movsxd rax,[count] ; mov rbx,[list]`, the loop's set-up; then the offloaded pass.
void prepare_run(MidContext& c) noexcept {
    const std::int32_t fleets = load<std::int32_t>(image + bound.list_count_global_rva);
    const auto* list = load<const unsigned char* const*>(image + bound.list_global_rva);
    c.gpr[MidContext::rax] = static_cast<std::uint64_t>(static_cast<std::int64_t>(fleets));
    c.gpr[MidContext::rbx] = reinterpret_cast<std::uint64_t>(list);
    c.continuation = 0;
    begin_pass(list, fleets);
}

// serve: `mov eax,[rcx+0x30] ; and eax,0xffffff ; imul rdx,rax,0x98`, right before the apply call. rcx is the fleet
// and rbx its place in the loop's list. Continuation 0 is the apply call (after the slot's base is added), 1 the
// instruction after the call.
void serve_run(MidContext& c) noexcept {
    const auto* fleet = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rcx]);
    const std::uint64_t index32 = load<std::uint32_t>(fleet + fleet_id) & slot_mask;
    c.gpr[MidContext::rax] = index32;
    c.gpr[MidContext::rdx] = index32 * slot_size;
    c.continuation = 0;
    const auto* at = reinterpret_cast<const unsigned char* const*>(c.gpr[MidContext::rbx]);
    // The loop's place in its list says which entry is this fleet's. A place outside the list the workers read (the
    // serial side changed the list, or no pass ran) has no entry: the engine applies.
    if (!pass.active || at < pass.list || at >= pass.list + pass.count) { count(no_entry); return; }
    const std::size_t index = static_cast<std::size_t>(at - pass.list);
    const Entry& entry = table[index];
    // An entry of an earlier pass, or of another fleet at this place, does not answer for this fleet.
    if (entry.pass != pass.number || entry.fleet != fleet) { count(no_entry); return; }
    // An engine-checked pass skips nothing. It compares again on this thread, now, with the engine's own hash, and a
    // different answer ends the feature: the workers' answer was wrong or went stale before the call.
    if (pass.engine_checked) {
        const unsigned char* slots = load<const unsigned char*>(image + bound.result_table_global_rva);
        if (aura_slot_matches(fleet, slot_of(fleet, slots), engine_hash()) != static_cast<bool>(entry.matches)) {
            count(mismatches);
            site.leave(OffloadState::failed, OffloadReason::mismatch, index);
        } else {
            count(engine_checked);
        }
        return;
    }
    // The fleet's auras changed since the engine last applied them: the engine applies.
    if (!entry.matches) { count(changed); return; }
    if (site.state() != OffloadState::active) { count(no_entry); return; }
    count(skipped);
    // Skip the call: resume at the instruction after it. The apply would have left the fleet as it is.
    c.continuation = 1;
}

bool run_matches(const unsigned char* base, const MidSite& run, const Routine& routine) noexcept {
    return run.routine.rva == routine.rva && run.length >= mid_hook_min_length && run.length <= mid_hook_max_length &&
           run.site >= routine.rva && run.site + run.length <= routine.rva + routine.size &&
           std::memcmp(base + run.site, run.original, run.length) == 0;
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const AuraApplySkipTotals t = aura_apply_skip_totals();
    out[0] = t.skipped; out[1] = t.passes; out[2] = t.engine_checked; out[3] = t.changed;
    out[4] = t.passes_declined; out[5] = t.no_entry; out[6] = 0; out[7] = 0;
}
ActivityCounter aura_activity{"aura_apply_skip", Feature2::aura_apply_skip,
                              {{activity_work, "aura applies skipped (the fleet's auras unchanged)"},
                               {activity_other, "passes compared on the workers"},
                               {activity_other, "engine-checked applies equal"},
                               {activity_other, "applies run: auras changed"},
                               {activity_declined, "pass not offloaded"},
                               {activity_declined, "no usable entry"}},
                              &read_activity};
}

bool aura_slot_matches(const unsigned char* fleet, const unsigned char* slot, AuraHash hash) noexcept {
    // The apply leaves a fleet unchanged when each of its three aura lists has the slot's count and the hash the engine
    // stored for it (the engine's own hash over the slot's data), and its last value is the slot's.
    for (int k = 0; k < 3; ++k) {
        const std::uint32_t count = load<std::uint32_t>(slot + slot_count[k]);
        if (load<std::uint32_t>(fleet + fleet_count[k]) != count) return false;
        const std::uint32_t h = hash(0, load<const void*>(slot + slot_data[k]), count * 4u);
        if (load<std::uint32_t>(fleet + fleet_hash[k]) != h) return false;
    }
    return load<std::uint32_t>(fleet + fleet_value) == load<std::uint32_t>(slot + slot_value);
}

bool aura_apply_skip_routines_match(const unsigned char* base, const AuraApplySkipLayout& l) noexcept {
    for (const Routine* r : {&l.dispatcher, &l.apply, &l.hash, &l.inner})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    return run_matches(base, l.prepare, l.dispatcher) && run_matches(base, l.serve, l.dispatcher) &&
           l.loop == l.prepare.site + l.prepare.length && l.apply_call == l.serve.site + l.serve.length &&
           l.after_apply == l.apply_call + 12 && l.list_count_global_rva && l.list_global_rva && l.result_table_global_rva;
}

void configure_aura_apply_skip(unsigned char* base, const AuraApplySkipLayout& layout) noexcept {
    image = base;
    bound = layout;
    pass = Pass{};
}

std::size_t aura_apply_skip_specs(unsigned char* base, const AuraApplySkipLayout& l,
                                  MidHookSpec (&specs)[aura_apply_skip_runs]) noexcept {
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
    specs[1] = spec(l.serve, &serve_run, l.apply_call, l.after_apply);
    return aura_apply_skip_runs;
}

AuraApplySkipTotals aura_apply_skip_totals() noexcept {
    AuraApplySkipTotals t;
    t.skipped = skipped.load(); t.passes = passes.load(); t.passes_declined = passes_declined.load();
    t.engine_checked = engine_checked.load(); t.changed = changed.load(); t.no_entry = no_entry.load();
    t.mismatches = mismatches.load();
    return t;
}

bool aura_apply_skip_active() noexcept { return site.state() == OffloadState::active; }

void reset_aura_apply_skip_for_tests(std::uint32_t first, std::uint32_t every) noexcept {
    check_first = first;
    check_every = every;
    passes_begun = 0;
    pass = Pass{};
    site.reset_for_tests({first, every, false});
    for (auto* counter : {&skipped, &passes, &passes_declined, &engine_checked, &changed, &no_entry, &mismatches})
        counter->store(0);
}
}
