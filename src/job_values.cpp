#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "job_values.hpp"
#include "ai_weight_cache.hpp"
#include "build_guard.hpp"
#include "dll_files.hpp"
#include "feature_activity.hpp"
#include "offload.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <new>
#include <vector>

namespace smt {
namespace {
using namespace job_values_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }
template <class T> void store(unsigned char* p, T v) noexcept { std::memcpy(p, &v, sizeof v); }

unsigned char* image = nullptr;
JobValuesLayout bound{};
// The framework checks the first 64 passes both ways, then one in 64.
OffloadSite site{"job_values", {64, 64, true}};

using ValueCall = void* (*)(const void* type, std::int64_t multiplier, const void* country, const void* planet,
                            const void* scope, unsigned char* record);
using TableInit = void* (*)(unsigned char* table);
using ReducedCall = std::int64_t* (*)(const void* planet, std::int64_t* out);
using ValidCall = std::uint8_t (*)(const void* object);
using FreeCall = void (*)(void* allocator, void* data);
ValueCall original_value = nullptr;
TableInit original_table_init = nullptr;
ReducedCall original_reduced = nullptr;

// One job of a pass: its type and its planet, as the loop will ask them.
struct Item {
    const void* type = nullptr;
    const unsigned char* planet = nullptr;
};

// What the workers read of a pass, fixed before they start, and the records they write. A record is `stride` words:
// 1 when the job was valued, the three counters, the fourth, the flag byte as a word, then the two tables' `length`
// values each.
struct PassInput {
    const void* country = nullptr;
    const Item* items = nullptr;
    std::size_t length = 0;               // the resource tables' length
    std::size_t stride = 0;               // words a record takes
    std::int64_t* kept = nullptr;
};
constexpr std::size_t fixed_words = 6;

// One guard thread's pass: the engine's workers and the main thread each plan for one country at a time. Made once
// per thread that plans and never freed, so the thread-local slot is a plain pointer (the DLL is loaded into a
// running process).
struct Pass {
    bool active = false;                  // `kept` holds this loop's records
    bool engine_checked = false;          // nothing is served: the engine answers and each record is compared
    const void* country = nullptr;
    std::vector<Item> items;              // in the loop's order
    std::vector<std::int64_t> kept;       // `stride` words per item
    std::size_t length = 0, stride = 0;
    std::size_t next = 0;                 // the first item the next call may be for
    PassInput input;
};
thread_local Pass* mine = nullptr;

std::atomic<std::uint64_t> passes_begun{0};
std::atomic<std::uint32_t> check_first{job_check_first}, check_every{job_check_every};

std::atomic<std::uint64_t> loops{0}, passes{0}, jobs{0}, largest{0}, served{0}, engine_checked{0}, outside_update{0},
    declined{0}, passed_over{0}, no_entry{0}, mismatches{0};
void count(std::atomic<std::uint64_t>& counter, std::uint64_t by = 1) noexcept {
    counter.fetch_add(by, std::memory_order_relaxed);
}

// A registry's object for an id, as the guard looks it up: the entry at the id's index when its object carries the
// id, else the registry's null object.
const unsigned char* lookup(std::uintptr_t registry_global, std::uintptr_t null_global, std::size_t id_field,
                            std::uint32_t id) noexcept {
    const auto* registry = load<const unsigned char*>(image + registry_global);
    if (registry) {
        const std::uint32_t index = id & id_mask;
        if (index < load<std::uint32_t>(registry + registry_count)) {
            const auto* entries = load<const unsigned char*>(registry + registry_entries);
            const auto* object = load<const unsigned char*>(entries + 16 * static_cast<std::size_t>(index) + 8);
            if (object && load<std::uint32_t>(object + id_field) == id) return object;
        }
    }
    return load<const unsigned char*>(image + null_global);
}

// A table's header, data and length.
const unsigned char* header_of(const unsigned char* record, std::size_t table) noexcept {
    return load<const unsigned char*>(record + table);
}
std::int32_t length_of(const unsigned char* record, std::size_t table) noexcept {
    const unsigned char* h = header_of(record, table);
    return h ? load<std::int32_t>(h + header_length) : -1;
}
std::int64_t* data_of(const unsigned char* record, std::size_t table) noexcept {
    return load<std::int64_t*>(header_of(record, table) + header_data);
}
// Frees a table's data as the guard does after each call: the length cleared, the allocator's slot 2, then the data
// pointer and the capacity cleared.
void free_table(unsigned char* table) noexcept {
    unsigned char* h = load<unsigned char*>(table);
    void* data = load<void*>(h + header_data);
    if (!data) return;
    store<std::int32_t>(h + header_length, 0);
    void* allocator = load<void*>(h + header_allocator);
    const auto slot = load<FreeCall>(load<const unsigned char*>(static_cast<const unsigned char*>(allocator)) + free_slot);
    slot(allocator, data);
    store<void*>(h + header_data, nullptr);
    store<std::int32_t>(h + header_capacity, 0);
}

// The record's values as words: 1 (valued), the three counters, the fourth, the flag byte, then both tables.
void read_record(const unsigned char* record, std::size_t length, std::int64_t* out) noexcept {
    out[0] = 1;
    out[1] = load<std::int64_t>(record + out_first);
    out[2] = load<std::int64_t>(record + out_second);
    out[3] = load<std::int64_t>(record + out_third);
    out[4] = load<std::int64_t>(record + out_fourth);
    out[5] = load<std::uint8_t>(record + out_flag);
    std::memcpy(out + fixed_words, data_of(record, out_table1), length * sizeof(std::int64_t));
    std::memcpy(out + fixed_words + length, data_of(record, out_table2), length * sizeof(std::int64_t));
}

// On a worker, or on the guard's thread when it takes items too or runs a checked pass's serial side: one job's value
// in a record built as the guard builds it (zeroed, the two tables from the engine's constructor), read out, and the
// tables freed. On the guard's thread the AI-update caches are suspended, so it evaluates as the workers do. Writes
// only `result`.
void compute_job(void* context, std::size_t index, void* result) {
    const auto& in = *static_cast<const PassInput*>(context);
    const Item& item = in.items[index];
    const AiCacheSuspend fresh;
    alignas(16) unsigned char record[out_size + 0x18]{};
    original_table_init(record + out_table1);
    original_table_init(record + out_table2);
    auto* words = static_cast<std::int64_t*>(result);
    const bool fits = length_of(record, out_table1) == static_cast<std::int32_t>(in.length) &&
                      length_of(record, out_table2) == static_cast<std::int32_t>(in.length);
    if (fits) {
        original_value(item.type, multiplier, in.country, item.planet, item.planet + planet_scope, record);
        read_record(record, in.length, words);
    } else {
        // The constructor sized the tables otherwise than the pass expects: the record stays unvalued (its first word
        // 0), the serve takes nothing from it and the call is the engine's.
        std::memset(words, 0, in.stride * sizeof(std::int64_t));
    }
    free_table(record + out_table1);
    free_table(record + out_table2);
}

// In index order on the guard's thread, or right after the compute on a worker (lean passes): the slot of its index.
void keep_job(void* context, std::size_t index, const void* result) {
    const auto& in = *static_cast<PassInput*>(context);
    std::memcpy(in.kept + index * in.stride, result, in.stride * sizeof(std::int64_t));
}

void raise_largest(std::uint64_t n) noexcept {
    std::uint64_t seen = largest.load(std::memory_order_relaxed);
    while (n > seen && !largest.compare_exchange_weak(seen, n, std::memory_order_relaxed)) {}
}

// The loop's planets and jobs, in its order and with its checks: a planet the registry answers (else the null
// planet) that is valid, populated, and, for the raising loop, with lowered jobs; each of its jobs (else the null
// job). False when a count is not trusted.
bool collect(Pass& p, const unsigned char* owner, bool raising) {
    const auto* ids = load<const std::uint32_t*>(owner + country_planets);
    const std::int32_t planets = load<std::int32_t>(owner + country_planet_count);
    if (planets < 0 || planets > planet_limit || (planets && !ids)) return false;
    p.items.clear();
    for (std::int32_t i = 0; i < planets; ++i) {
        const unsigned char* planet = lookup(bound.planet_registry_global_rva, bound.null_planet_global_rva, planet_id,
                                             ids[i]);
        const auto* valid_object = planet + planet_valid;
        const auto valid = load<ValidCall>(load<const unsigned char*>(valid_object) + 8);
        if (!valid(valid_object) || !load<std::int32_t>(planet + planet_populated)) continue;
        if (raising) {
            std::int64_t lowered = 0;
            if (!*original_reduced(planet, &lowered)) continue;
        }
        const auto* job_ids = load<const std::uint32_t*>(planet + planet_jobs);
        const std::int32_t count_jobs = load<std::int32_t>(planet + planet_job_count);
        if (count_jobs < 0 || count_jobs > job_limit || (count_jobs && !job_ids)) return false;
        for (std::int32_t j = 0; j < count_jobs; ++j) {
            const unsigned char* job = lookup(bound.job_registry_global_rva, bound.null_job_global_rva, job_id, job_ids[j]);
            p.items.push_back(Item{load<const void*>(job + job_type), planet});
        }
    }
    return true;
}

// fork: every job's value record the loop will ask for, computed on the workers. Always starts a new pass on this
// thread, so a call can only be served from its own loop.
void begin_pass(const void* country, const unsigned char* owner, bool raising) noexcept {
    count(loops);
    if (!mine) mine = new (std::nothrow) Pass;
    Pass* p = mine;
    if (!p) { count(declined); return; }
    p->active = false;
    p->next = 0;
    if (load<std::uint8_t>(image + bound.profiler_flag_global_rva)) { count(declined); return; }
    // Outside a country's AI update the game state the job routine reads may change while it runs: the engine's.
    if (!ai_update_open()) { count(outside_update); return; }
    const auto* resources = load<const unsigned char*>(image + bound.resource_database_global_rva);
    const std::int32_t length = resources ? load<std::int32_t>(resources + resource_count) : -1;
    if (!country || !owner || length <= 0 || length > resource_limit || site.state() != OffloadState::active) {
        count(declined);
        return;
    }
    try {
        if (!collect(*p, owner, raising) || p->items.size() < job_minimum) { count(declined); return; }
        const std::size_t n = p->items.size();
        p->length = static_cast<std::size_t>(length);
        p->stride = fixed_words + 2 * p->length;
        p->kept.assign(n * p->stride, 0);
        p->country = country;
        const std::uint64_t k = passes_begun.fetch_add(1, std::memory_order_relaxed);
        const std::uint32_t first = check_first.load(std::memory_order_relaxed);
        const std::uint32_t every = check_every.load(std::memory_order_relaxed);
        p->engine_checked = k < first || (every && k % every == 0);
        p->input = PassInput{country, p->items.data(), p->length, p->stride, p->kept.data()};
        OffloadItems items;
        items.count = n;
        items.result_size = p->stride * sizeof(std::int64_t);
        items.context = &p->input;
        items.compute = &compute_job;
        items.apply = &keep_job;
        items.chunk = job_chunk;
        items.minimum = job_minimum;
        items.apply_anywhere = true;            // keep_job writes only its index's words of `kept`, read once active
        p->active = offload_items(site, items);
    } catch (...) {
        p->active = false;
    }
    if (p->active) {
        count(passes);
        count(jobs, p->items.size());
        raise_largest(p->items.size());
    } else {
        count(declined);
    }
}

// fork: `mov rcx,[rax+0x2b40]`, the planets' ids of the country in rax. The country the job routine is asked for is
// on the guard's frame.
template <bool raising> void fork_run(MidContext& c) noexcept {
    const auto* owner = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rax]);
    c.gpr[MidContext::rcx] = load<std::uint64_t>(owner + country_planets);
    c.continuation = 0;
    const auto* frame = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbp]);
    begin_pass(load<const void*>(frame + frame_country), owner, raising);
}

// The type's key for the log: the string at +0x20 (inline below 16 bytes of capacity, else a pointer), cut to fit.
void type_key_text(const void* type, char (&out)[48]) noexcept {
    out[0] = 0;
    if (!type) return;
    const auto* t = static_cast<const unsigned char*>(type);
    const auto size = load<std::uint64_t>(t + type_key + 0x10), capacity = load<std::uint64_t>(t + type_key + 0x18);
    const char* text = capacity >= 16 ? load<const char*>(t + type_key) : reinterpret_cast<const char*>(t + type_key);
    if (!text || size > 4096) return;
    std::size_t n = size < sizeof out - 1 ? size : sizeof out - 1;
    std::memcpy(out, text, n);
    out[n] = 0;
}

const char* field_name(std::size_t word, std::size_t length) noexcept {
    static const char* const fixed[fixed_words] = {"valued", "first counter", "second counter", "third counter",
                                                   "fourth counter", "flag"};
    if (word < fixed_words) return fixed[word];
    return word < fixed_words + length ? "first table" : "second table";
}

// An engine-checked record differed: the line names the job type, the planet, the field, the engine's value, the
// workers' and the engine's again with the AI caches suspended; the feature ends and the engine answers from then on.
void mismatch(Pass& p, std::size_t index, std::size_t word, long long engine, long long kept, long long fresh) noexcept {
    count(mismatches);
    p.active = false;
    char key[48];
    type_key_text(p.items[index].type, key);
    const std::size_t entry = word >= fixed_words ? (word - fixed_words) % (p.length ? p.length : 1) : 0;
    char line[420];
    std::snprintf(line, sizeof line,
                  "job_values: an engine-checked loop (job %s on planet %u, %zu of %zu) gave %s %zu: the engine %lld, "
                  "the workers %lld, the engine again with the AI caches suspended %lld; the engine answers for the rest "
                  "of the session",
                  key, load<std::uint32_t>(p.items[index].planet + planet_id), index + 1, p.items.size(),
                  field_name(word, p.length), entry, engine, kept, fresh);
    append_dll_log(line);
    site.leave(OffloadState::failed, OffloadReason::mismatch, index);
}

bool serving(const Pass& p) noexcept { return !p.engine_checked && site.state() == OffloadState::active; }

// The engine's record for one job, read the same way as the pass's: its change to `record` (the guard zeroes the
// record before each call, so the change is the record itself).
void* engine_change(const void* type, const void* country, const void* planet, const void* scope, unsigned char* record,
                    std::size_t length, std::int64_t* change) {
    std::vector<std::int64_t> before(fixed_words + 2 * length);
    read_record(record, length, before.data());
    void* answer = original_value(type, multiplier, country, planet, scope, record);
    read_record(record, length, change);
    for (std::size_t w = 0; w < before.size(); ++w)
        change[w] = w == 0 ? 1 : w == 5 ? change[w] & ~before[w] :
                    static_cast<std::int64_t>(static_cast<std::uint64_t>(change[w]) - static_cast<std::uint64_t>(before[w]));
    return answer;
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const JobValuesTotals t = job_values_totals();
    out[0] = t.served; out[1] = t.passes; out[2] = t.jobs; out[3] = t.engine_checked;
    out[4] = t.outside_update; out[5] = t.declined; out[6] = t.no_entry; out[7] = t.mismatches;
}
ActivityCounter values_activity{"job_values", Feature2::job_values,
                                {{activity_work, "job values answered from the workers' pass"},
                                 {activity_other, "passes computed on the workers"},
                                 {activity_other, "jobs valued on the workers"},
                                 {activity_other, "engine values checked equal"},
                                 {activity_declined, "loops outside a country's AI update"},
                                 {activity_declined, "loops not offloaded"},
                                 {activity_declined, "calls with no job of the pass ahead"},
                                 {activity_other, "mismatches"}},
                                &read_activity};
}

void* job_value_entry(const void* type, std::int64_t multiplier_asked, const void* country, const void* planet,
                      const void* scope, unsigned char* record) {
    Pass* p = mine;
    if (p && p->active) {
        // The first job at or after the next one with this type and planet: the loop leaves a planet at its first
        // queued command, so it asks an ordered part of the pass's jobs.
        std::size_t index = p->next;
        while (index < p->items.size() && !(p->items[index].type == type && p->items[index].planet == planet)) ++index;
        if (index < p->items.size() && country == p->country && multiplier_asked == multiplier &&
            scope == static_cast<const unsigned char*>(planet) + planet_scope && record &&
            length_of(record, out_table1) == static_cast<std::int32_t>(p->length) &&
            length_of(record, out_table2) == static_cast<std::int32_t>(p->length)) {
            count(passed_over, index - p->next);
            p->next = index + 1;
            const std::int64_t* r = p->kept.data() + index * p->stride;
            if (serving(*p) && r[0] == 1) {
                // The engine adds its values into the guard's record; so does the serve.
                const auto add = [&](std::size_t at, std::int64_t v) {
                    store<std::int64_t>(record + at, static_cast<std::int64_t>(static_cast<std::uint64_t>(load<std::int64_t>(record + at)) +
                                                                               static_cast<std::uint64_t>(v)));
                };
                add(out_first, r[1]);
                add(out_second, r[2]);
                add(out_third, r[3]);
                add(out_fourth, r[4]);
                store<std::uint8_t>(record + out_flag, static_cast<std::uint8_t>(load<std::uint8_t>(record + out_flag) |
                                                                                  static_cast<std::uint8_t>(r[5])));
                std::int64_t* t1 = data_of(record, out_table1);
                std::int64_t* t2 = data_of(record, out_table2);
                for (std::size_t k = 0; k < p->length; ++k) {
                    t1[k] = static_cast<std::int64_t>(static_cast<std::uint64_t>(t1[k]) +
                                                      static_cast<std::uint64_t>(r[fixed_words + k]));
                    t2[k] = static_cast<std::int64_t>(static_cast<std::uint64_t>(t2[k]) +
                                                      static_cast<std::uint64_t>(r[fixed_words + p->length + k]));
                }
                count(served);
                return record;
            }
            std::vector<std::int64_t> change(p->stride);
            void* answer = engine_change(type, country, planet, scope, record, p->length, change.data());
            if (p->engine_checked) {
                std::size_t differs = p->stride;
                for (std::size_t w = 0; w < p->stride && differs == p->stride; ++w)
                    if (change[w] != r[w]) differs = w;
                if (differs == p->stride) {
                    count(engine_checked);
                } else {
                    // The engine again with the caches suspended, into a record of its own.
                    std::vector<std::int64_t> fresh(p->stride, 0);
                    {
                        const AiCacheSuspend hold;
                        alignas(16) unsigned char again[out_size + 0x18]{};
                        original_table_init(again + out_table1);
                        original_table_init(again + out_table2);
                        if (length_of(again, out_table1) == static_cast<std::int32_t>(p->length) &&
                            length_of(again, out_table2) == static_cast<std::int32_t>(p->length)) {
                            original_value(type, multiplier, country, planet, scope, again);
                            read_record(again, p->length, fresh.data());
                        }
                        free_table(again + out_table1);
                        free_table(again + out_table2);
                    }
                    mismatch(*p, index, differs, change[differs], r[differs], fresh[differs]);
                }
            }
            return answer;
        }
        p->active = false;
        count(no_entry);
    }
    return original_value(type, multiplier_asked, country, planet, scope, record);
}

bool job_values_routines_match(const unsigned char* base, const JobValuesLayout& l) noexcept {
    for (const Routine* r : {&l.guard, &l.job_value, &l.table_init, &l.reduced_slots})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    const auto inside = [](std::uintptr_t at, std::size_t length, const Routine& r) {
        return at >= r.rva && at + length <= r.rva + r.size;
    };
    for (const auto* fork : {&l.fork_lower, &l.fork_raise})
        if (fork->routine.rva != l.guard.rva || fork->length < mid_hook_min_length || fork->length > mid_hook_max_length ||
            !inside(fork->site, fork->length, l.guard) || std::memcmp(base + fork->site, fork->original, fork->length) != 0)
            return false;
    return l.lower_resume == l.fork_lower.site + l.fork_lower.length &&
           l.raise_resume == l.fork_raise.site + l.fork_raise.length &&
           inside(l.lower_call, direct_call_length, l.guard) && inside(l.raise_call, direct_call_length, l.guard) &&
           is_direct_call(base + l.lower_call, base + l.job_value.rva) &&
           is_direct_call(base + l.raise_call, base + l.job_value.rva) && l.planet_registry_global_rva &&
           l.null_planet_global_rva && l.job_registry_global_rva && l.null_job_global_rva &&
           l.resource_database_global_rva && l.profiler_flag_global_rva;
}

void configure_job_values(unsigned char* base, const JobValuesLayout& layout) noexcept {
    image = base;
    bound = layout;
    original_value = reinterpret_cast<ValueCall>(base + layout.job_value.rva);
    original_table_init = reinterpret_cast<TableInit>(base + layout.table_init.rva);
    original_reduced = reinterpret_cast<ReducedCall>(base + layout.reduced_slots.rva);
}

std::size_t job_values_specs(unsigned char* base, const JobValuesLayout& l,
                             MidHookSpec (&specs)[job_values_runs]) noexcept {
    MidHookSpec lower;
    lower.site = base + l.fork_lower.site;
    lower.length = l.fork_lower.length;
    lower.original = l.fork_lower.original;
    lower.handler = &fork_run<false>;
    lower.continuations[0] = base + l.lower_resume;
    lower.continuation_count = 1;
    MidHookSpec raise = lower;
    raise.site = base + l.fork_raise.site;
    raise.length = l.fork_raise.length;
    raise.original = l.fork_raise.original;
    raise.handler = &fork_run<true>;
    raise.continuations[0] = base + l.raise_resume;
    specs[0] = lower;
    specs[1] = raise;
    return job_values_runs;
}

std::size_t prepare_job_values(unsigned char* base, const JobValuesLayout& l,
                               CallRedirect (&out)[job_values_sites]) noexcept {
    const DirectCallTarget targets[job_values_sites] = {
        {base + l.lower_call, base + l.job_value.rva, reinterpret_cast<const void*>(&job_value_entry)},
        {base + l.raise_call, base + l.job_value.rva, reinterpret_cast<const void*>(&job_value_entry)}};
    return prepare_direct_call_redirects(targets, job_values_sites, out) ? job_values_sites : 0;
}

JobValuesTotals job_values_totals() noexcept {
    JobValuesTotals t;
    t.loops = loops.load(); t.passes = passes.load(); t.jobs = jobs.load(); t.largest = largest.load();
    t.served = served.load(); t.engine_checked = engine_checked.load(); t.outside_update = outside_update.load();
    t.declined = declined.load(); t.passed_over = passed_over.load(); t.no_entry = no_entry.load();
    t.mismatches = mismatches.load();
    return t;
}

void job_values_report(std::uint32_t days) noexcept {
    static JobValuesTotals last;     // the report runs on the main thread only
    static std::uint64_t last_ticks = 0;
    const JobValuesTotals t = job_values_totals();
    const std::uint64_t ticks = site.totals().pass_ticks;
    if (t.loops == last.loops) return;
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    const double pass_ms = frequency.QuadPart && days
                               ? static_cast<double>(ticks - last_ticks) * 1000.0 / static_cast<double>(frequency.QuadPart) / days
                               : 0.0;
    char line[512];
    std::snprintf(line, sizeof line,
                  "job_values: %llu guard loops (%llu outside an AI update, %llu not offloaded); %llu passes on the "
                  "workers valued %llu jobs (at most %llu in one loop), the guard threads %.2f ms a game day in them; "
                  "%llu values answered from them, %llu engine values checked equal, %llu jobs passed over (a planet "
                  "left at its first command), %llu calls with no job ahead; mismatches %llu; %s",
                  static_cast<unsigned long long>(t.loops - last.loops),
                  static_cast<unsigned long long>(t.outside_update - last.outside_update),
                  static_cast<unsigned long long>(t.declined - last.declined),
                  static_cast<unsigned long long>(t.passes - last.passes),
                  static_cast<unsigned long long>(t.jobs - last.jobs), static_cast<unsigned long long>(t.largest),
                  pass_ms, static_cast<unsigned long long>(t.served - last.served),
                  static_cast<unsigned long long>(t.engine_checked - last.engine_checked),
                  static_cast<unsigned long long>(t.passed_over - last.passed_over),
                  static_cast<unsigned long long>(t.no_entry - last.no_entry),
                  static_cast<unsigned long long>(t.mismatches - last.mismatches),
                  site.state() == OffloadState::active ? "active" : "the engine's for the rest of the session");
    append_dll_log(line);
    last = t;
    last_ticks = ticks;
}

bool job_values_active() noexcept { return site.state() == OffloadState::active; }

void reset_job_values_for_tests(std::uint32_t first, std::uint32_t every) noexcept {
    check_first.store(first);
    check_every.store(every);
    passes_begun.store(0);
    if (mine) {
        mine->active = false;
        mine->next = 0;
    }
    site.reset_for_tests({first, every, false});
    for (auto* counter : {&loops, &passes, &jobs, &largest, &served, &engine_checked, &outside_update, &declined,
                          &passed_over, &no_entry, &mismatches})
        counter->store(0);
}
}
