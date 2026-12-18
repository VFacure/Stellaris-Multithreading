#include "planet_icon_resources.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include "offload.hpp"
#include <atomic>
#include <cstring>
#include <vector>

namespace smt {
namespace {
using namespace planet_icon_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }
template <class T> void store(unsigned char* p, T v) noexcept { std::memcpy(p, &v, sizeof v); }
constexpr std::size_t tables = 3;
constexpr std::size_t frame_tables[tables] = {frame_first, frame_second, frame_third};

// --- The pass (the main thread only, except where a member says otherwise) ----------------------------------------
unsigned char* image = nullptr;
PlanetIconResourcesLayout bound{};
OffloadSite site{"planet_icon_resources"};

// A planet the pass computed or the loop asked for: the object, its id.
struct Planet { const unsigned char* object = nullptr; std::uint32_t id = 0; };
std::vector<Planet> asked;      // the planets whose icon reached the call since the last fork
std::vector<Planet> wanted;     // the fork's copy of `asked`

// One planet's result, as the workers write it: a header, then the three tables' amounts. Every byte is written or
// left zero, so two runs compare byte for byte.
struct ResultHeader { std::uint32_t valid = 0, countries = 0; };
std::size_t result_size(std::int32_t countries) noexcept {
    return sizeof(ResultHeader) + tables * static_cast<std::size_t>(countries) * sizeof(std::int64_t);
}

struct Pass {
    bool active = false;                        // `kept` holds this pass's tables
    bool engine_checked = false;                // nothing is served: the engine computes and the check compares
    const unsigned char* viewer = nullptr;      // the viewing country the tables were computed for
    std::int32_t countries = 0;                 // the country count they were computed for
    std::vector<Planet> planets;                // the pass's planets, by item index
    std::vector<unsigned char> kept;            // their results, by item index
    std::size_t stride = 0;                     // bytes per result
    std::size_t pending = static_cast<std::size_t>(-1);  // engine-checked: the item the engine is computing now
};
Pass pass;
std::uint64_t passes_begun = 0;
std::uint32_t check_first = planet_check_first, check_every = planet_check_every;

std::atomic<std::uint64_t> served{0}, passes{0}, planets_computed{0}, passes_declined{0}, engine_checked{0}, no_entry{0},
    mismatches{0};
void count(std::atomic<std::uint64_t>& counter, std::uint64_t by = 1) noexcept {
    counter.fetch_add(by, std::memory_order_relaxed);
}

// The engine's object lookup: the table's slot for the id's index, when it holds an object with that id.
const unsigned char* lookup(const unsigned char* objects, std::uint32_t id) noexcept {
    if (!objects) return nullptr;
    const std::uint32_t index = id & slot_mask;
    if (index >= load<std::uint32_t>(objects + table_capacity)) return nullptr;
    const unsigned char* object = load<const unsigned char*>(load<const unsigned char*>(objects + table_slots) + index * slot_size + slot_object);
    return object && load<std::uint32_t>(object + planet_id) == id ? object : nullptr;
}

const unsigned char* planet_table() noexcept { return load<const unsigned char*>(image + bound.planet_table_global_rva); }
std::int32_t country_total() noexcept {
    const unsigned char* countries = load<const unsigned char*>(image + bound.country_table_global_rva);
    return countries ? load<std::int32_t>(countries + country_count) : 0;
}

// What the workers read of the pass, fixed before they start.
struct PassInput {
    const Planet* planets = nullptr;
    const unsigned char* viewer = nullptr;
    const unsigned char* allocator_vtable = nullptr;
    std::int32_t countries = 0;
};

// Makes one table as the resources routine does, over `data` (countries amounts, zeroed).
void make_table(unsigned char* table, std::int64_t* data, std::int32_t countries, const unsigned char* allocator) noexcept {
    std::memset(table, 0, table_size);
    store<unsigned char*>(table + header_pointer, table + header_data);
    store<std::int64_t*>(table + header_data, data);
    store<std::int32_t>(table + header_count, countries);
    store<std::int32_t>(table + header_capacity, countries);
    store<unsigned char*>(table + allocator_pointer, table + allocator_vtable);
    store<const unsigned char*>(table + allocator_vtable, allocator);
    store<std::int64_t*>(table + allocator_data, data);
    store<std::int32_t>(table + allocator_count, countries);
}
// The table still holds what make_table gave it: the call only added to its amounts.
bool table_intact(const unsigned char* table, const std::int64_t* data, std::int32_t countries) noexcept {
    return load<const unsigned char*>(table + header_pointer) == table + header_data &&
           load<const std::int64_t*>(table + header_data) == data && load<std::int32_t>(table + header_count) == countries &&
           load<std::int32_t>(table + header_capacity) == countries;
}

using ResourcesCall = std::uint64_t (*)(const unsigned char* self, const unsigned char* viewer, unsigned char* first,
                                        unsigned char* second, unsigned char* third);

// On a worker. Calls the planet's resource virtual into three fresh tables; writes only `result`.
void compute_tables(void* context, std::size_t index, void* result) {
    const auto& in = *static_cast<const PassInput*>(context);
    auto* out = static_cast<unsigned char*>(result);
    auto* data = reinterpret_cast<std::int64_t*>(out + sizeof(ResultHeader));
    const std::size_t n = static_cast<std::size_t>(in.countries);
    alignas(16) unsigned char made[tables][table_size];
    for (std::size_t t = 0; t < tables; ++t) make_table(made[t], data + t * n, in.countries, in.allocator_vtable);
    const unsigned char* self = in.planets[index].object + planet_resources;
    const auto call = load<ResourcesCall>(load<const unsigned char*>(self) + resources_slot);
    call(self, in.viewer, made[0], made[1], made[2]);
    ResultHeader header;
    header.valid = 1;
    header.countries = static_cast<std::uint32_t>(in.countries);
    for (std::size_t t = 0; t < tables; ++t)
        if (!table_intact(made[t], data + t * n, in.countries)) header.valid = 0;
    if (!header.valid) std::memset(data, 0, tables * n * sizeof(std::int64_t));
    std::memcpy(out, &header, sizeof header);
}

// On the main thread, in index order: the pass keeps the result.
void keep_tables(void*, std::size_t index, const void* result) {
    std::memcpy(pass.kept.data() + index * pass.stride, result, pass.stride);
}

bool same_planet(const Planet& a, const unsigned char* object, std::uint32_t id) noexcept {
    return a.object == object && a.id == id;
}

// fork: the planets of this loop the previous loop asked for, computed on the workers.
void begin_pass(const unsigned char* list, std::int64_t entries) noexcept {
    pass.active = false;
    pass.pending = static_cast<std::size_t>(-1);
    wanted.swap(asked);
    asked.clear();
    try {
        pass.planets.clear();
        const unsigned char* icons = load<const unsigned char*>(list + list_entries);
        const unsigned char* objects = planet_table();
        const auto* icon_vtable = image + bound.entry_vtable_rva;
        for (std::int64_t i = 0; icons && objects && i < entries; ++i) {
            const unsigned char* icon = load<const unsigned char*>(icons + i * 8);
            if (!icon || !load<std::uint8_t>(icon + entry_shown) || load<const unsigned char*>(icon) != icon_vtable) continue;
            const std::uint32_t id = load<std::uint32_t>(icon + entry_planet_id);
            const unsigned char* planet = lookup(objects, id);
            if (!planet) continue;
            bool want = false, twice = false;
            for (const Planet& p : wanted) want = want || same_planet(p, planet, id);
            for (const Planet& p : pass.planets) twice = twice || same_planet(p, planet, id);
            if (want && !twice) pass.planets.push_back({planet, id});
        }
        const std::int32_t countries = country_total();
        if (pass.planets.empty() || countries <= 0 || countries > country_limit) { count(passes_declined); return; }
        using ViewerGetter = const unsigned char* (*)(const unsigned char* holder);
        const auto getter = reinterpret_cast<ViewerGetter>(image + bound.viewer_getter_rva);
        pass.viewer = getter(load<const unsigned char*>(image + bound.viewer_global_rva));
        pass.countries = countries;
        pass.stride = result_size(countries);
        pass.kept.assign(pass.planets.size() * pass.stride, 0);
        pass.engine_checked = passes_begun < check_first || (check_every && passes_begun % check_every == 0);
        ++passes_begun;
        static PassInput input;
        input.planets = pass.planets.data();
        input.viewer = pass.viewer;
        input.allocator_vtable = image + bound.table_allocator_vtable_rva;
        input.countries = countries;
        OffloadItems items;
        items.count = pass.planets.size();
        items.result_size = pass.stride;
        items.context = &input;
        items.compute = &compute_tables;
        items.apply = &keep_tables;
        items.chunk = 1;
        // A planet is tens of microseconds of work: below four the fork's wake-up eats the gain, and a site that
        // loses its checked passes steps aside for the session.
        items.minimum = 4;
        pass.active = offload_items(site, items);
    } catch (...) {
        pass.active = false;
    }
    if (pass.active) {
        count(passes);
        count(planets_computed, pass.planets.size());
    } else {
        count(passes_declined);
    }
}

// The pass's usable result for the planet the routine is about to ask for, or none.
std::size_t entry_of(const unsigned char* planet, const unsigned char* viewer) noexcept {
    if (!pass.active || viewer != pass.viewer || country_total() != pass.countries) return static_cast<std::size_t>(-1);
    const std::uint32_t id = load<std::uint32_t>(planet + planet_id);
    for (std::size_t i = 0; i < pass.planets.size(); ++i) {
        if (!same_planet(pass.planets[i], planet, id)) continue;
        ResultHeader header;
        std::memcpy(&header, pass.kept.data() + i * pass.stride, sizeof header);
        return header.valid ? i : static_cast<std::size_t>(-1);
    }
    return static_cast<std::size_t>(-1);
}
const std::int64_t* amounts(std::size_t item) noexcept {
    return reinterpret_cast<const std::int64_t*>(pass.kept.data() + item * pass.stride + sizeof(ResultHeader));
}
// The routine's three tables, when each still has the country count the pass computed for: their amounts. A table's
// first field points at its header, which starts with the data pointer and the two counts.
bool frame_amounts(const unsigned char* frame, std::int64_t* (&out)[tables]) noexcept {
    for (std::size_t t = 0; t < tables; ++t) {
        const unsigned char* table = frame + frame_tables[t];
        const unsigned char* header = load<const unsigned char*>(table + header_pointer);
        if (!header) return false;
        out[t] = load<std::int64_t*>(header);
        if (!out[t] || load<std::int32_t>(header + (header_count - header_data)) != pass.countries ||
            load<std::int32_t>(header + (header_capacity - header_data)) != pass.countries)
            return false;
    }
    return true;
}

// fork: `movsxd rbx,[rbp+count] ; test rbx,rbx ; jle exit`, then the offloaded pass.
void fork_run(MidContext& c) noexcept {
    const auto* list = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbp]);
    const std::int64_t entries = load<std::int32_t>(list + list_count);
    c.gpr[MidContext::rbx] = static_cast<std::uint64_t>(entries);
    pass.active = false;
    if (entries <= 0) { c.continuation = 1; return; }
    begin_pass(list, entries);
    c.continuation = 0;
}

// end: `inc rsi ; cmp rsi,rbx ; jl loop`; the last step ends the pass.
void end_run(MidContext& c) noexcept {
    const auto next = static_cast<std::int64_t>(c.gpr[MidContext::rsi] + 1);
    c.gpr[MidContext::rsi] = static_cast<std::uint64_t>(next);
    if (next < static_cast<std::int64_t>(c.gpr[MidContext::rbx])) { c.continuation = 0; return; }
    pass.active = false;
    c.continuation = 1;
}

// serve: r13 is the planet, the layout's viewer register (r14 on 4.6.0 and 4.6.1, r15 on 4.6.2) the viewing country, rbp
// the routine's frame; rax already holds the subobject's vtable. A usable result fills the routine's three tables and
// skips the call.
void serve_run(MidContext& c) noexcept {
    const auto* planet = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::r13]);
    const auto* viewer = reinterpret_cast<const unsigned char*>(c.gpr[bound.viewer_register]);
    const auto* frame = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbp]);
    // The replaced run: `lea r8,[rbp+first] ; mov rdx,VIEWER ; lea rcx,[r13+subobject]`.
    c.gpr[MidContext::r8] = c.gpr[MidContext::rbp] + frame_first;
    c.gpr[MidContext::rdx] = c.gpr[bound.viewer_register];
    c.gpr[MidContext::rcx] = c.gpr[MidContext::r13] + planet_resources;
    c.continuation = 0;
    pass.pending = static_cast<std::size_t>(-1);
    const std::uint32_t id = load<std::uint32_t>(planet + planet_id);
    if (lookup(planet_table(), id) == planet) {
        bool known = false;
        for (const Planet& p : asked) known = known || same_planet(p, planet, id);
        if (!known) {
            try { asked.push_back({planet, id}); } catch (...) {}
        }
    }
    if (!pass.active) return;
    const std::size_t item = entry_of(planet, viewer);
    std::int64_t* into[tables];
    if (item == static_cast<std::size_t>(-1) || !frame_amounts(frame, into)) { count(no_entry); return; }
    if (pass.engine_checked || site.state() != OffloadState::active) { pass.pending = item; return; }
    const std::size_t n = static_cast<std::size_t>(pass.countries);
    for (std::size_t t = 0; t < tables; ++t) std::memcpy(into[t], amounts(item) + t * n, n * sizeof(std::int64_t));
    count(served);
    c.continuation = 1;
}

// check: `lea rdx,[rbp] ; mov rcx,VIEWER`. After an engine-checked call the routine's tables must equal the pass's.
void check_run(MidContext& c) noexcept {
    c.gpr[MidContext::rdx] = c.gpr[MidContext::rbp];
    c.gpr[MidContext::rcx] = c.gpr[bound.viewer_register];
    c.continuation = 0;
    const std::size_t item = pass.pending;
    pass.pending = static_cast<std::size_t>(-1);
    if (!pass.active || item == static_cast<std::size_t>(-1)) return;
    std::int64_t* engine[tables];
    const std::size_t n = static_cast<std::size_t>(pass.countries);
    bool same = frame_amounts(reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbp]), engine);
    for (std::size_t t = 0; same && t < tables; ++t)
        same = std::memcmp(engine[t], amounts(item) + t * n, n * sizeof(std::int64_t)) == 0;
    if (same) {
        count(engine_checked);
    } else {
        count(mismatches);
        site.leave(OffloadState::failed, OffloadReason::mismatch, pass.planets[item].id);
    }
}

bool run_matches(const unsigned char* base, const MidSite& run, const Routine& routine) noexcept {
    return run.routine.rva == routine.rva && run.length >= mid_hook_min_length && run.length <= mid_hook_max_length &&
           run.site >= routine.rva && run.site + run.length <= routine.rva + routine.size &&
           std::memcmp(base + run.site, run.original, run.length) == 0;
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const PlanetIconResourcesTotals t = planet_icon_resources_totals();
    out[0] = t.served; out[1] = t.passes; out[2] = t.planets; out[3] = t.engine_checked;
    out[4] = t.passes_declined; out[5] = t.no_entry;
}
ActivityCounter planet_activity{"planet_icon_resources", Feature2::planet_icon_resources,
                                {{activity_work, "planet tables taken from the workers' pass"},
                                 {activity_other, "passes computed on the workers"},
                                 {activity_other, "planet tables computed on the workers"},
                                 {activity_other, "engine tables checked equal"},
                                 {activity_declined, "pass not offloaded"},
                                 {activity_declined, "no usable result"}},
                                &read_activity};
}

bool planet_icon_resources_routines_match(const unsigned char* base, const PlanetIconResourcesLayout& l) noexcept {
    for (const Routine* r : {&l.helper, &l.resources})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    return run_matches(base, l.fork, l.helper) && run_matches(base, l.end, l.helper) &&
           run_matches(base, l.serve, l.resources) && run_matches(base, l.check, l.resources) &&
           l.loop == l.fork.site + l.fork.length && l.exit == l.end.site + l.end.length &&
           l.end_loop > l.fork.site && l.end_loop < l.end.site && l.call == l.serve.site + l.serve.length &&
           l.after_call == l.check.site && l.check_resume == l.check.site + l.check.length && l.after_call > l.call &&
           l.entry_vtable_rva && l.planet_table_global_rva && l.viewer_global_rva && l.viewer_getter_rva &&
           l.country_table_global_rva && l.table_allocator_vtable_rva &&
           (l.viewer_register == MidContext::r14 || l.viewer_register == MidContext::r15);   // the reviewed shapes'
}

void configure_planet_icon_resources(unsigned char* base, const PlanetIconResourcesLayout& layout) noexcept {
    image = base;
    bound = layout;
    pass.active = false;
    pass.pending = static_cast<std::size_t>(-1);
}

std::size_t planet_icon_resources_specs(unsigned char* base, const PlanetIconResourcesLayout& l,
                                        MidHookSpec (&specs)[planet_icon_resources_runs]) noexcept {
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
    specs[0] = spec(l.fork, &fork_run, l.loop, l.exit);
    specs[1] = spec(l.end, &end_run, l.end_loop, l.exit);
    specs[2] = spec(l.serve, &serve_run, l.call, l.after_call);
    specs[3] = spec(l.check, &check_run, l.check_resume, 0);
    return planet_icon_resources_runs;
}

PlanetIconResourcesTotals planet_icon_resources_totals() noexcept {
    PlanetIconResourcesTotals t;
    t.served = served.load(); t.passes = passes.load(); t.planets = planets_computed.load();
    t.passes_declined = passes_declined.load(); t.engine_checked = engine_checked.load(); t.no_entry = no_entry.load();
    t.mismatches = mismatches.load();
    return t;
}

bool planet_icon_resources_active() noexcept { return site.state() == OffloadState::active; }

void reset_planet_icon_resources_for_tests(std::uint32_t first, std::uint32_t every) noexcept {
    check_first = first;
    check_every = every;
    passes_begun = 0;
    pass.active = false;
    pass.pending = static_cast<std::size_t>(-1);
    pass.planets.clear();
    pass.kept.clear();
    asked.clear();
    wanted.clear();
    site.reset_for_tests({first, every, false});
    for (auto* counter : {&served, &passes, &planets_computed, &passes_declined, &engine_checked, &no_entry, &mismatches})
        counter->store(0);
}
}
