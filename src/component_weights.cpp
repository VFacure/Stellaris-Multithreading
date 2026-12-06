#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "component_weights.hpp"
#include "ai_weight_cache.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include "first_thread.hpp"
#include "offload.hpp"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

namespace smt {
namespace {
using namespace component_weights_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }
template <class T> void store(unsigned char* p, T v) noexcept { std::memcpy(p, &v, sizeof v); }
constexpr std::size_t none = static_cast<std::size_t>(-1);
constexpr int walk_frames = 96;                 // a deeper stack is not proven outside an engine pass

// --- The pass (the main thread only) --------------------------------------------------------------------------------
unsigned char* image = nullptr;
ComponentWeightsLayout bound{};
std::atomic<DWORD> main_thread{0};
OffloadSite site{"component_weights"};

// One distinct candidate's weight, as the workers write it. Every byte is written, so two runs compare byte for byte.
struct Result { std::uint32_t valid = 0, reserved = 0; std::int64_t weight = 0; };

struct Pass {
    bool active = false;                          // `kept` holds this pass's weights
    bool engine_checked = false;                  // nothing is served: the engine computes and the check compares
    std::uintptr_t frame = 0;                     // the search's rbp: one call of the search
    const unsigned char* list = nullptr;          // the list the pass computed
    const void* scope = nullptr;                  // the scope the weights were computed with
    std::vector<const unsigned char*> candidates; // the list's candidates, by index
    std::vector<std::uint32_t> slot_of;           // index -> distinct candidate
    std::vector<const unsigned char*> distinct;   // the items: each candidate once
    std::vector<Result> kept;                     // by distinct candidate
    std::size_t pending = none;                   // engine-checked: the index the engine is computing now
};
Pass pass;
std::uint64_t passes_begun = 0;
std::uint32_t check_first = component_check_first, check_every = component_check_every;

std::atomic<std::uint64_t> served{0}, passes{0}, weights{0}, engine_checked{0}, other_thread{0}, in_engine_pass{0},
    declined{0}, no_entry{0}, mismatches{0}, scope_changed{0};
void count(std::atomic<std::uint64_t>& counter, std::uint64_t by = 1) noexcept {
    counter.fetch_add(by, std::memory_order_relaxed);
}

bool on_main_thread() noexcept { return GetCurrentThreadId() == main_thread.load(std::memory_order_relaxed); }

// True when a return address on this thread's stack lies in the engine's parallel-for: the main thread is taking part in
// an engine pass, whose tasks the engine's workers are running beside it. The walk unwinds frame by frame itself, because
// RtlCaptureStackBackTrace stops at code registered at runtime, such as the mid-routine hook's own stub this runs under.
// Anything the walk cannot prove counts as inside: a frame without unwind data, a stack pointer outside this thread's
// stack, or a stack deeper than the walk.
bool inside_engine_pass() noexcept {
    CONTEXT context;
    RtlCaptureContext(&context);
    const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    const auto stack_low = reinterpret_cast<std::uintptr_t>(tib->StackLimit);
    const auto stack_high = reinterpret_cast<std::uintptr_t>(tib->StackBase);
    const auto low = reinterpret_cast<std::uintptr_t>(image) + bound.parallel_for.rva;
    const auto high = low + bound.parallel_for.size;
    for (int i = 0; i < walk_frames; ++i) {
        DWORD64 base = 0;
        PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context.Rip, &base, nullptr);
        if (!entry) return true;
        void* handler_data = nullptr;
        DWORD64 establisher = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, entry, &context, &handler_data, &establisher, nullptr);
        const auto at = static_cast<std::uintptr_t>(context.Rip);
        if (!at) return false;                  // past the thread's first frame: the whole stack was walked
        if (context.Rsp < stack_low || context.Rsp >= stack_high) return true;
        if (at > low && at <= high) return true;
    }
    return true;
}

using WeightCall = std::int64_t* (*)(const unsigned char* candidate, std::int64_t* out, const void* scope);

// What the workers read of the pass, fixed before they start.
struct PassInput {
    const unsigned char* const* candidates = nullptr;
    const void* scope = nullptr;
    WeightCall call = nullptr;
};

// On a worker. The engine's own weight routine for one candidate; writes only `result`.
void compute_weight(void* context, std::size_t index, void* result) {
    const auto& in = *static_cast<const PassInput*>(context);
    Result r;
    in.call(in.candidates[index], &r.weight, in.scope);
    r.valid = 1;
    std::memcpy(result, &r, sizeof r);
}

// On the main thread, in index order: the pass keeps the weight.
void keep_weight(void*, std::size_t index, const void* result) {
    std::memcpy(&pass.kept[index], result, sizeof(Result));
}

// fork: every distinct candidate of the list, computed on the workers with the search's scope.
void begin_pass(const unsigned char* list, const void* scope, std::uintptr_t frame) noexcept {
    pass.active = false;
    pass.pending = none;
    if (load<std::uint8_t>(image + bound.profiler_flag_global_rva)) { count(declined); return; }
    // Inside a country's AI update the main thread is running one of the AI dispatcher's items while the engine's
    // workers run the others, and the AI-update caches answer on this thread but not on the pool's: the engine's.
    if (ai_update_open() || inside_engine_pass()) { count(in_engine_pass); return; }
    const std::int32_t total = load<std::int32_t>(list + list_count);
    const unsigned char* entries = load<const unsigned char*>(list + list_entries);
    if (!scope || !entries || total < static_cast<std::int32_t>(component_minimum) || total > candidate_limit) {
        count(declined);
        return;
    }
    try {
        const auto n = static_cast<std::size_t>(total);
        pass.candidates.resize(n);
        for (std::size_t i = 0; i < n; ++i) pass.candidates[i] = load<const unsigned char*>(entries + i * 8);
        pass.distinct.assign(pass.candidates.begin(), pass.candidates.end());
        std::sort(pass.distinct.begin(), pass.distinct.end());
        pass.distinct.erase(std::unique(pass.distinct.begin(), pass.distinct.end()), pass.distinct.end());
        pass.slot_of.resize(n);
        for (std::size_t i = 0; i < n; ++i)
            pass.slot_of[i] = static_cast<std::uint32_t>(
                std::lower_bound(pass.distinct.begin(), pass.distinct.end(), pass.candidates[i]) - pass.distinct.begin());
        pass.kept.assign(pass.distinct.size(), Result{});
        pass.list = list;
        pass.scope = scope;
        pass.frame = frame;
        pass.engine_checked = passes_begun < check_first || (check_every && passes_begun % check_every == 0);
        ++passes_begun;
        unsigned char header[scope_header];
        std::memcpy(header, scope, scope_header);
        static PassInput input;
        input.candidates = pass.distinct.data();
        input.scope = scope;
        input.call = reinterpret_cast<WeightCall>(image + bound.weight.rva);
        OffloadItems items;
        items.count = pass.distinct.size();
        items.result_size = sizeof(Result);
        items.context = &input;
        items.compute = &compute_weight;
        items.apply = &keep_weight;
        items.chunk = 1;                        // one weight is a whole script evaluation
        items.minimum = component_minimum;
        items.apply_anywhere = true;            // keep_weight writes only its candidate's slot of `kept`, read once active
        pass.active = offload_items(site, items);
        if (pass.active && std::memcmp(header, scope, scope_header) != 0) {
            pass.active = false;
            count(scope_changed);
            site.leave(OffloadState::failed, OffloadReason::guard_worker_write, 0);
        }
    } catch (...) {
        pass.active = false;
    }
    if (pass.active) {
        count(passes);
        count(weights, pass.distinct.size());
    } else {
        count(declined);
    }
}

// fork: `mov rbx,[rbp+0xb8] ; mov rsi,[rbp+0xb0]`. r12 holds the list.
void fork_run(MidContext& c) noexcept {
    const auto frame = c.gpr[MidContext::rbp];
    const auto* f = reinterpret_cast<const unsigned char*>(frame);
    c.gpr[MidContext::rbx] = load<std::uint64_t>(f + frame_fourth);
    c.gpr[MidContext::rsi] = load<std::uint64_t>(f + frame_scope);
    c.continuation = 0;
    if (!on_main_thread()) { count(other_thread); return; }
    begin_pass(reinterpret_cast<const unsigned char*>(c.gpr[MidContext::r12]),
               reinterpret_cast<const void*>(c.gpr[MidContext::rsi]), frame);
}

// serve: `mov r12,[rax+rcx*8] ; mov rcx,r12 ; mov [rbp+0x30],r12`. rax holds the list's entries, rcx the index, r12
// the list, rsi the scope. A usable result writes the weight where the call would and skips the call.
void serve_run(MidContext& c) noexcept {
    const auto index = static_cast<std::int64_t>(c.gpr[MidContext::rcx]);
    const auto* list = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::r12]);
    auto* frame = reinterpret_cast<unsigned char*>(c.gpr[MidContext::rbp]);
    const auto* candidate = load<const unsigned char*>(reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rax]) + index * 8);
    c.gpr[MidContext::r12] = reinterpret_cast<std::uint64_t>(candidate);
    c.gpr[MidContext::rcx] = reinterpret_cast<std::uint64_t>(candidate);
    store<const unsigned char*>(frame + frame_candidate, candidate);
    c.continuation = 0;
    if (!on_main_thread()) return;
    pass.pending = none;
    if (!pass.active) return;
    if (reinterpret_cast<std::uintptr_t>(frame) != pass.frame || list != pass.list ||
        reinterpret_cast<const void*>(c.gpr[MidContext::rsi]) != pass.scope || index < 0 ||
        static_cast<std::size_t>(index) >= pass.candidates.size() || pass.candidates[index] != candidate) {
        count(no_entry);
        return;
    }
    const Result& r = pass.kept[pass.slot_of[index]];
    if (!r.valid) { count(no_entry); return; }
    if (pass.engine_checked || site.state() != OffloadState::active) { pass.pending = static_cast<std::size_t>(index); return; }
    store<std::int64_t>(frame + frame_weight, r.weight);
    count(served);
    c.continuation = 1;
}

// check: `cmp qword ptr [rbp+0x20],0 ; jle skip`. After an engine-checked call the weight must equal the pass's.
void check_run(MidContext& c) noexcept {
    const auto* frame = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbp]);
    const std::int64_t weight = load<std::int64_t>(frame + frame_weight);
    c.continuation = weight <= 0 ? 1 : 0;
    if (!on_main_thread() || pass.pending == none) return;
    const std::size_t index = pass.pending;
    pass.pending = none;
    if (!pass.active) return;
    if (pass.kept[pass.slot_of[index]].weight == weight) {
        count(engine_checked);
    } else {
        count(mismatches);
        site.leave(OffloadState::failed, OffloadReason::mismatch, index);
    }
}

bool run_matches(const unsigned char* base, const MidSite& run, const Routine& routine) noexcept {
    return run.routine.rva == routine.rva && run.length >= mid_hook_min_length && run.length <= mid_hook_max_length &&
           run.site >= routine.rva && run.site + run.length <= routine.rva + routine.size &&
           std::memcmp(base + run.site, run.original, run.length) == 0;
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const ComponentWeightsTotals t = component_weights_totals();
    out[0] = t.served; out[1] = t.passes; out[2] = t.weights; out[3] = t.engine_checked;
    out[4] = t.other_thread; out[5] = t.in_engine_pass; out[6] = t.declined; out[7] = t.no_entry;
}
ActivityCounter weights_activity{"component_weights", Feature2::component_weights,
                                 {{activity_work, "component weights taken from the workers' pass"},
                                  {activity_other, "passes computed on the workers"},
                                  {activity_other, "weights computed on the workers"},
                                  {activity_other, "engine weights checked equal"},
                                  {activity_declined, "searches on another thread"},
                                  {activity_declined, "searches inside an engine pass or an AI update"},
                                  {activity_declined, "searches not offloaded"},
                                  {activity_declined, "no usable result"}},
                                 &read_activity};
}

bool component_weights_routines_match(const unsigned char* base, const ComponentWeightsLayout& l) noexcept {
    for (const Routine* r : {&l.best, &l.weight, &l.parallel_for})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    return run_matches(base, l.fork, l.best) && run_matches(base, l.serve, l.best) && run_matches(base, l.check, l.best) &&
           l.fork_resume == l.fork.site + l.fork.length && l.weight_call == l.serve.site + l.serve.length &&
           l.after_call == l.weight_call + 5 && l.after_call == l.check.site &&
           l.check_next == l.check.site + l.check.length && l.check_skip > l.check_next &&
           l.check_skip < l.best.rva + l.best.size && l.profiler_flag_global_rva;
}

void configure_component_weights(unsigned char* base, const ComponentWeightsLayout& layout, std::uint32_t thread) noexcept {
    image = base;
    bound = layout;
    pass.active = false;
    pass.pending = none;
    main_thread.store(thread ? thread : process_first_thread(), std::memory_order_relaxed);
}

std::size_t component_weights_specs(unsigned char* base, const ComponentWeightsLayout& l,
                                    MidHookSpec (&specs)[component_weights_runs]) noexcept {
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
    specs[0] = spec(l.fork, &fork_run, l.fork_resume, 0);
    specs[1] = spec(l.serve, &serve_run, l.weight_call, l.after_call);
    specs[2] = spec(l.check, &check_run, l.check_next, l.check_skip);
    return component_weights_runs;
}

ComponentWeightsTotals component_weights_totals() noexcept {
    ComponentWeightsTotals t;
    t.served = served.load(); t.passes = passes.load(); t.weights = weights.load();
    t.engine_checked = engine_checked.load(); t.other_thread = other_thread.load(); t.in_engine_pass = in_engine_pass.load();
    t.declined = declined.load(); t.no_entry = no_entry.load(); t.mismatches = mismatches.load();
    t.scope_changed = scope_changed.load();
    return t;
}

bool component_weights_active() noexcept { return site.state() == OffloadState::active; }

void reset_component_weights_for_tests(std::uint32_t first, std::uint32_t every) noexcept {
    check_first = first;
    check_every = every;
    passes_begun = 0;
    pass.active = false;
    pass.pending = none;
    site.reset_for_tests({first, every, false});
    for (auto* counter : {&served, &passes, &weights, &engine_checked, &other_thread, &in_engine_pass, &declined, &no_entry,
                          &mismatches, &scope_changed})
        counter->store(0);
}
}
