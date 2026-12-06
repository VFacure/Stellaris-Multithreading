#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "mega_scores.hpp"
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
using namespace mega_scores_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }
constexpr std::size_t none = static_cast<std::size_t>(-1);

unsigned char* image = nullptr;
MegaScoresLayout bound{};
// The framework checks the first 64 passes both ways, then one in 64.
OffloadSite site{"mega_scores", {64, 64, true}};

// The engine's three asks. They return a byte; only its zero or non-zero is the answer.
using PossibleCall = std::uint8_t (*)(const void* type, const void* country, const void* system, const void* scope, void* why);
using QueueCall = std::uint8_t (*)(const void* type, const void* country, const void* system, void* why, std::uint8_t skip);
using WeightCall = std::int64_t* (*)(const void* type, std::int64_t* out, const void* country, const void* system);
PossibleCall original_possible = nullptr;
QueueCall original_queue = nullptr;
WeightCall original_weight = nullptr;

// One system's answers, as the workers write them. Every byte is written, so two runs compare byte for byte.
struct Result {
    std::uint8_t possible = 0, queue = 0, reserved[6]{};
    std::int64_t weight = 0;
};
static_assert(sizeof(Result) == 16, "a result is two words");

// What the workers read of a pass, fixed before they start, and the slots they write.
struct PassInput {
    const void* type = nullptr;
    const void* country = nullptr;
    const void* scope = nullptr;
    const void* const* systems = nullptr;
    Result* kept = nullptr;
};

// One searching thread's pass: the engine's workers and the main thread each search for one country at a time. Made
// once per thread that searches and never freed, so the thread-local slot is a plain pointer (the DLL is loaded into
// a running process).
struct Pass {
    bool active = false;                  // `kept` holds this search's answers
    bool engine_checked = false;          // nothing is served: the engine answers and each answer is compared
    const void* type = nullptr;
    const void* country = nullptr;
    const void* scope = nullptr;
    std::vector<const void*> systems;     // by the list's index
    std::vector<Result> kept;
    std::size_t next = 0;                 // the index the next `possible` ask must be for
    std::size_t current = none;           // the index of the last `possible` ask
    PassInput input;
};
thread_local Pass* mine = nullptr;

std::atomic<std::uint64_t> passes_begun{0};
std::atomic<std::uint32_t> check_first{mega_check_first}, check_every{mega_check_every};

std::atomic<std::uint64_t> searches{0}, passes{0}, systems{0}, largest{0}, served{0}, engine_checked{0},
    outside_update{0}, declined{0}, no_entry{0}, mismatches{0}, scope_changed{0};
std::atomic<std::uint64_t> mismatched[3];    // by ask: possible, queue, weight
enum Ask : int { ask_possible, ask_queue, ask_weight };
const char* const ask_names[3] = {"possible", "queue", "weight"};
void count(std::atomic<std::uint64_t>& counter, std::uint64_t by = 1) noexcept {
    counter.fetch_add(by, std::memory_order_relaxed);
}

// On a worker, or on the searching thread when it takes items too or runs a checked pass's serial side: the engine's
// three asks for one system, in the engine's order (queue only when possible, the weight only when both). On the
// searching thread the AI-update caches are suspended, so it evaluates as the workers do. Writes only `result`.
void compute_system(void* context, std::size_t index, void* result) {
    const auto& in = *static_cast<const PassInput*>(context);
    const AiCacheSuspend fresh;
    Result r;
    const void* system = in.systems[index];
    r.possible = original_possible(in.type, in.country, system, in.scope, nullptr) != 0;
    if (r.possible) r.queue = original_queue(in.type, in.country, system, nullptr, 0) != 0;
    if (r.possible && r.queue) original_weight(in.type, &r.weight, in.country, system);
    std::memcpy(result, &r, sizeof r);
}

// In index order on the searching thread, or right after the compute on a worker (lean passes): the slot of its index.
void keep_system(void* context, std::size_t index, const void* result) {
    std::memcpy(&static_cast<PassInput*>(context)->kept[index], result, sizeof(Result));
}

void raise_largest(std::uint64_t n) noexcept {
    std::uint64_t seen = largest.load(std::memory_order_relaxed);
    while (n > seen && !largest.compare_exchange_weak(seen, n, std::memory_order_relaxed)) {}
}

// fork: every listed system's answers, computed on the workers. Always starts a new pass on this thread, so a call
// of the scoring routine can only be served from its own search.
void begin_pass(const void* type, const void* country, const unsigned char* rsp) noexcept {
    count(searches);
    if (!mine) mine = new (std::nothrow) Pass;
    Pass* p = mine;
    if (!p) { count(declined); return; }
    p->active = false;
    p->next = 0;
    p->current = none;
    if (load<std::uint8_t>(image + bound.profiler_flag_global_rva)) { count(declined); return; }
    // Outside a country's AI update the game state the asks read may change while they run: the engine's.
    if (!ai_update_open()) { count(outside_update); return; }
    const auto* entries = load<const unsigned char*>(rsp + list_entries);
    const std::int32_t total = load<std::int32_t>(rsp + list_count);
    if (!entries || !type || !country || total < static_cast<std::int32_t>(mega_minimum) || total > system_limit ||
        site.state() != OffloadState::active) {
        count(declined);
        return;
    }
    const auto n = static_cast<std::size_t>(total);
    try {
        p->systems.resize(n);
        for (std::size_t i = 0; i < n; ++i) p->systems[i] = load<const void*>(entries + i * entry_size);
        p->kept.assign(n, Result{});
        p->type = type;
        p->country = country;
        p->scope = rsp + ship_scope;
        const std::uint64_t k = passes_begun.fetch_add(1, std::memory_order_relaxed);
        const std::uint32_t first = check_first.load(std::memory_order_relaxed);
        const std::uint32_t every = check_every.load(std::memory_order_relaxed);
        p->engine_checked = k < first || (every && k % every == 0);
        unsigned char before[scope_bytes];
        std::memcpy(before, p->scope, scope_bytes);
        p->input = PassInput{type, country, p->scope, p->systems.data(), p->kept.data()};
        OffloadItems items;
        items.count = n;
        items.result_size = sizeof(Result);
        items.context = &p->input;
        items.compute = &compute_system;
        items.apply = &keep_system;
        items.chunk = mega_chunk;
        items.minimum = mega_minimum;
        items.apply_anywhere = true;            // keep_system writes only its index's slot of `kept`, read once active
        p->active = offload_items(site, items);
        if (p->active && std::memcmp(before, p->scope, scope_bytes) != 0) {
            p->active = false;
            count(scope_changed);
            site.leave(OffloadState::failed, OffloadReason::guard_worker_write, 0);
        }
    } catch (...) {
        p->active = false;
    }
    if (p->active) {
        count(passes);
        count(systems, n);
        raise_largest(n);
    } else {
        count(declined);
    }
}

// fork: `mov rcx,[rbp+0x130]`, the type. r12 holds the country; the list and the ship's scope are on the frame.
void fork_run(MidContext& c) noexcept {
    const auto* frame = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbp]);
    const std::uint64_t type = load<std::uint64_t>(frame + frame_type);
    c.gpr[MidContext::rcx] = type;
    c.continuation = 0;
    begin_pass(reinterpret_cast<const void*>(type), reinterpret_cast<const void*>(c.gpr[MidContext::r12]),
               reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rsp]));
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

// An engine-checked answer differed: the line names the type, the system, the ask, the engine's answer, the workers'
// and the engine's again with the AI caches suspended; the feature ends and the engine answers from then on.
void mismatch(Pass& p, std::size_t index, Ask ask, long long engine, long long kept, long long fresh) noexcept {
    count(mismatches);
    count(mismatched[ask]);
    p.active = false;
    char key[48];
    type_key_text(p.type, key);
    const auto* system = static_cast<const unsigned char*>(p.systems[index]);
    char line[400];
    std::snprintf(line, sizeof line,
                  "mega_scores: an engine-checked search (type %s, system %u, %zu of %zu) asked %s: the engine %lld, the "
                  "workers %lld, the engine again with the AI caches suspended %lld; the engine answers for the rest of "
                  "the session",
                  key, system ? load<std::uint32_t>(system + system_id) : 0u, index + 1, p.systems.size(), ask_names[ask], engine,
                  kept, fresh);
    append_dll_log(line);
    site.leave(OffloadState::failed, OffloadReason::mismatch, index);
}

bool serving(const Pass& p) noexcept { return !p.engine_checked && site.state() == OffloadState::active; }

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const MegaScoresTotals t = mega_scores_totals();
    out[0] = t.served; out[1] = t.passes; out[2] = t.systems; out[3] = t.engine_checked;
    out[4] = t.outside_update; out[5] = t.declined; out[6] = t.no_entry; out[7] = t.mismatches;
}
ActivityCounter scores_activity{"mega_scores", Feature2::mega_scores,
                                {{activity_work, "placement asks answered from the workers' pass"},
                                 {activity_other, "passes computed on the workers"},
                                 {activity_other, "systems scored on the workers"},
                                 {activity_other, "engine asks checked equal"},
                                 {activity_declined, "searches outside a country's AI update"},
                                 {activity_declined, "searches not offloaded"},
                                 {activity_declined, "asks that were not the pass's next"},
                                 {activity_other, "mismatches"}},
                                &read_activity};
}

bool mega_possible_entry(const void* type, const void* country, const void* system, const void* scope, void* why) {
    Pass* p = mine;
    if (p && p->active) {
        if (type == p->type && country == p->country && scope == p->scope && !why && p->next < p->systems.size() &&
            p->systems[p->next] == system) {
            const std::size_t index = p->next++;
            p->current = index;
            const Result& r = p->kept[index];
            if (serving(*p)) { count(served); return r.possible != 0; }
            const bool engine = original_possible(type, country, system, scope, why) != 0;
            if (p->engine_checked) {
                if (engine == (r.possible != 0)) {
                    count(engine_checked);
                } else {
                    bool fresh = false;
                    { const AiCacheSuspend hold; fresh = original_possible(type, country, system, scope, why) != 0; }
                    mismatch(*p, index, ask_possible, engine, r.possible, fresh);
                }
            }
            return engine;
        }
        p->active = false;
        count(no_entry);
    }
    return original_possible(type, country, system, scope, why) != 0;
}

bool mega_queue_entry(const void* type, const void* country, const void* system, void* why, std::uint8_t skip_afford) {
    Pass* p = mine;
    if (p && p->active) {
        const std::size_t index = p->current;
        if (index < p->systems.size() && p->systems[index] == system && type == p->type && country == p->country && !why &&
            !skip_afford && p->kept[index].possible) {
            const Result& r = p->kept[index];
            if (serving(*p)) { count(served); return r.queue != 0; }
            const bool engine = original_queue(type, country, system, why, skip_afford) != 0;
            if (p->engine_checked) {
                if (engine == (r.queue != 0)) {
                    count(engine_checked);
                } else {
                    bool fresh = false;
                    { const AiCacheSuspend hold; fresh = original_queue(type, country, system, why, skip_afford) != 0; }
                    mismatch(*p, index, ask_queue, engine, r.queue, fresh);
                }
            }
            return engine;
        }
        p->active = false;
        count(no_entry);
    }
    return original_queue(type, country, system, why, skip_afford) != 0;
}

std::int64_t* mega_weight_entry(const void* type, std::int64_t* out, const void* country, const void* system) {
    Pass* p = mine;
    if (p && p->active) {
        const std::size_t index = p->current;
        if (index < p->systems.size() && p->systems[index] == system && type == p->type && country == p->country &&
            p->kept[index].possible && p->kept[index].queue) {
            const Result& r = p->kept[index];
            if (serving(*p)) {
                *out = r.weight;
                count(served);
                return out;
            }
            original_weight(type, out, country, system);
            if (p->engine_checked) {
                if (*out == r.weight) {
                    count(engine_checked);
                } else {
                    std::int64_t fresh = 0;
                    { const AiCacheSuspend hold; original_weight(type, &fresh, country, system); }
                    mismatch(*p, index, ask_weight, *out, r.weight, fresh);
                }
            }
            return out;
        }
        p->active = false;
        count(no_entry);
    }
    return original_weight(type, out, country, system);
}

bool mega_scores_routines_match(const unsigned char* base, const MegaScoresLayout& l) noexcept {
    for (const Routine* r : {&l.search, &l.score_system, &l.is_possible, &l.can_queue, &l.ai_weight})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    const auto inside = [](std::uintptr_t at, std::size_t length, const Routine& r) {
        return at >= r.rva && at + length <= r.rva + r.size;
    };
    return l.fork.routine.rva == l.search.rva && l.fork.length >= mid_hook_min_length &&
           l.fork.length <= mid_hook_max_length && inside(l.fork.site, l.fork.length, l.search) &&
           std::memcmp(base + l.fork.site, l.fork.original, l.fork.length) == 0 &&
           l.fork_resume == l.fork.site + l.fork.length &&
           inside(l.possible_call, direct_call_length, l.score_system) &&
           inside(l.queue_call, direct_call_length, l.score_system) &&
           inside(l.weight_call, direct_call_length, l.score_system) &&
           is_direct_call(base + l.possible_call, base + l.is_possible.rva) &&
           is_direct_call(base + l.queue_call, base + l.can_queue.rva) &&
           is_direct_call(base + l.weight_call, base + l.ai_weight.rva) && l.profiler_flag_global_rva;
}

void configure_mega_scores(unsigned char* base, const MegaScoresLayout& layout) noexcept {
    image = base;
    bound = layout;
    original_possible = reinterpret_cast<PossibleCall>(base + layout.is_possible.rva);
    original_queue = reinterpret_cast<QueueCall>(base + layout.can_queue.rva);
    original_weight = reinterpret_cast<WeightCall>(base + layout.ai_weight.rva);
}

std::size_t mega_scores_specs(unsigned char* base, const MegaScoresLayout& l,
                              MidHookSpec (&specs)[mega_scores_runs]) noexcept {
    MidHookSpec s;
    s.site = base + l.fork.site;
    s.length = l.fork.length;
    s.original = l.fork.original;
    s.handler = &fork_run;
    s.continuations[0] = base + l.fork_resume;
    s.continuation_count = 1;
    specs[0] = s;
    return mega_scores_runs;
}

std::size_t prepare_mega_scores(unsigned char* base, const MegaScoresLayout& l,
                                CallRedirect (&out)[mega_scores_sites]) noexcept {
    const DirectCallTarget targets[mega_scores_sites] = {
        {base + l.possible_call, base + l.is_possible.rva, reinterpret_cast<const void*>(&mega_possible_entry)},
        {base + l.queue_call, base + l.can_queue.rva, reinterpret_cast<const void*>(&mega_queue_entry)},
        {base + l.weight_call, base + l.ai_weight.rva, reinterpret_cast<const void*>(&mega_weight_entry)}};
    return prepare_direct_call_redirects(targets, mega_scores_sites, out) ? mega_scores_sites : 0;
}

MegaScoresTotals mega_scores_totals() noexcept {
    MegaScoresTotals t;
    t.searches = searches.load(); t.passes = passes.load(); t.systems = systems.load(); t.largest = largest.load();
    t.served = served.load(); t.engine_checked = engine_checked.load(); t.outside_update = outside_update.load();
    t.declined = declined.load(); t.no_entry = no_entry.load(); t.mismatches = mismatches.load();
    t.scope_changed = scope_changed.load();
    for (int k = 0; k < 3; ++k) t.mismatched[k] = mismatched[k].load();
    return t;
}

void mega_scores_report(std::uint32_t days) noexcept {
    static MegaScoresTotals last;     // the report runs on the main thread only
    static std::uint64_t last_ticks = 0;
    const MegaScoresTotals t = mega_scores_totals();
    const std::uint64_t ticks = site.totals().pass_ticks;
    if (t.searches == last.searches) return;
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    const double pass_ms = frequency.QuadPart && days
                               ? static_cast<double>(ticks - last_ticks) * 1000.0 / static_cast<double>(frequency.QuadPart) / days
                               : 0.0;
    char line[512];
    std::snprintf(line, sizeof line,
                  "mega_scores: %llu placement searches (%llu outside an AI update, %llu not offloaded); %llu passes on "
                  "the workers scored %llu systems (at most %llu in one search), the searching threads %.2f ms a game day "
                  "in them; %llu asks answered from them, %llu engine asks checked equal, %llu not the pass's next; "
                  "mismatches %llu (possible %llu, queue %llu, weight %llu); %s",
                  static_cast<unsigned long long>(t.searches - last.searches),
                  static_cast<unsigned long long>(t.outside_update - last.outside_update),
                  static_cast<unsigned long long>(t.declined - last.declined),
                  static_cast<unsigned long long>(t.passes - last.passes),
                  static_cast<unsigned long long>(t.systems - last.systems), static_cast<unsigned long long>(t.largest),
                  pass_ms, static_cast<unsigned long long>(t.served - last.served),
                  static_cast<unsigned long long>(t.engine_checked - last.engine_checked),
                  static_cast<unsigned long long>(t.no_entry - last.no_entry),
                  static_cast<unsigned long long>(t.mismatches - last.mismatches),
                  static_cast<unsigned long long>(t.mismatched[0] - last.mismatched[0]),
                  static_cast<unsigned long long>(t.mismatched[1] - last.mismatched[1]),
                  static_cast<unsigned long long>(t.mismatched[2] - last.mismatched[2]),
                  site.state() == OffloadState::active ? "active" : "the engine's for the rest of the session");
    append_dll_log(line);
    last = t;
    last_ticks = ticks;
}

bool mega_scores_active() noexcept { return site.state() == OffloadState::active; }

void reset_mega_scores_for_tests(std::uint32_t first, std::uint32_t every) noexcept {
    check_first.store(first);
    check_every.store(every);
    passes_begun.store(0);
    if (mine) {
        mine->active = false;
        mine->next = 0;
        mine->current = none;
    }
    site.reset_for_tests({first, every, false});
    for (auto* counter : {&searches, &passes, &systems, &largest, &served, &engine_checked, &outside_update, &declined,
                          &no_entry, &mismatches, &scope_changed, &mismatched[0], &mismatched[1], &mismatched[2]})
        counter->store(0);
}
}
