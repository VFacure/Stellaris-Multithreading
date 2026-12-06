#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "tech_scan.hpp"
#include "build_guard.hpp"
#include "feature_activity.hpp"
#include "first_thread.hpp"
#include "offload.hpp"
#include <atomic>
#include <cstring>
#include <initializer_list>
#include <vector>

namespace smt {
namespace {
using namespace tech_scan_shape;
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }
constexpr std::size_t none = static_cast<std::size_t>(-1);
constexpr std::uint32_t direct_call_length = 5;

// --- The pass (the main thread only) --------------------------------------------------------------------------------
unsigned char* image = nullptr;
TechScanLayout bound{};
std::atomic<DWORD> main_thread{0};
OffloadSite site{"tech_scan"};

// One tech's answer, as the workers write it. Every byte is written, so two runs compare byte for byte.
struct Answer {
    const unsigned char* tech;
    std::uint8_t asked;     // the loop will ask the check for this tech
    std::uint8_t passes;    // the check's answer
    std::uint8_t unused[6];
};
static_assert(sizeof(Answer) == 16, "an answer is two words");

struct Pass {
    bool active = false;                            // `answers` holds this call's checks
    bool engine_checked = false;                    // nothing is served: the engine asks every check and it is compared
    std::uintptr_t frame = 0;                       // the scan's rbp: one call of the scan
    const unsigned char* const* entries = nullptr;  // the area's tech list the pass read
    std::size_t count = 0;
    const unsigned char* status = nullptr;          // the technology status (the scan's this)
    const unsigned char* country = nullptr;         // its country: the check's second argument
    std::vector<Answer> answers;                    // by the list's index
    std::size_t pending = none;                     // engine-checked: the index whose check the engine is running
};
Pass pass;
std::uint64_t passes_begun = 0;
std::uint32_t check_first = tech_scan_check_first, check_every = tech_scan_check_every;

std::atomic<std::uint64_t> served{0}, passes{0}, checks{0}, engine_checked{0}, other_caller{0}, declined{0}, no_entry{0},
    mismatches{0};
void count(std::atomic<std::uint64_t>& counter, std::uint64_t by = 1) noexcept {
    counter.fetch_add(by, std::memory_order_relaxed);
}

bool on_main_thread() noexcept { return GetCurrentThreadId() == main_thread.load(std::memory_order_relaxed); }

// What the workers read of the pass, fixed before they start.
struct PassInput {
    const unsigned char* const* entries = nullptr;
    const unsigned char* marks = nullptr;
    const unsigned char* country = nullptr;
    bool reroll = false;
    TechCheck check = nullptr;
};

// On a worker. The engine's own check for one tech, when the loop will ask it; writes only `result`.
void ask(void* context, std::size_t index, void* result) {
    const auto& in = *static_cast<const PassInput*>(context);
    Answer answer{};
    answer.tech = in.entries[index];
    if (answer.tech && tech_scan_asks(answer.tech, in.marks, in.reroll)) {
        answer.asked = 1;
        answer.passes = in.check(answer.tech, in.country, nullptr) != 0;
    }
    std::memcpy(result, &answer, sizeof answer);
}

// On the main thread, in index order: the pass keeps the answer.
void keep(void*, std::size_t index, const void* result) { std::memcpy(&pass.answers[index], result, sizeof(Answer)); }

// fork: one offloaded pass over the area's list, when this call is the daily refresh's on the main thread. Every call
// of the scan that reaches the loop comes through here, so a call that does not fork leaves no pass to serve from.
void begin_pass(const unsigned char* frame, const unsigned char* const* entries, std::int32_t total,
                const unsigned char* marks) noexcept {
    if (!on_main_thread()) { count(other_caller); return; }
    pass.active = false;
    pass.pending = none;
    if (load<std::uintptr_t>(frame + frame_return) != reinterpret_cast<std::uintptr_t>(image + bound.daily_return)) {
        count(other_caller);
        return;
    }
    if (load<std::uint8_t>(image + bound.profiler_flag_global_rva) || !entries || !marks ||
        total < static_cast<std::int32_t>(tech_scan_minimum) || total > static_cast<std::int32_t>(tech_scan_limit)) {
        count(declined);
        return;
    }
    try {
        const auto n = static_cast<std::size_t>(total);
        pass.status = load<const unsigned char*>(frame + frame_status);
        pass.country = load<const unsigned char*>(pass.status + status_country);
        pass.frame = reinterpret_cast<std::uintptr_t>(frame);
        pass.entries = entries;
        pass.count = n;
        pass.answers.assign(n, Answer{});
        pass.engine_checked = passes_begun < check_first || (check_every && passes_begun % check_every == 0);
        ++passes_begun;
        static PassInput input;
        input.entries = entries;
        input.marks = marks;
        input.country = pass.country;
        input.reroll = load<std::uint8_t>(frame + frame_flag) != 0;
        input.check = reinterpret_cast<TechCheck>(image + bound.can_research.rva);
        OffloadItems items;
        items.count = n;
        items.result_size = sizeof(Answer);
        items.context = &input;
        items.compute = &ask;
        items.apply = &keep;
        items.chunk = 2;                         // one check is a trigger evaluation and more
        items.minimum = tech_scan_minimum;
        pass.active = offload_items(site, items);
    } catch (...) {
        pass.active = false;
    }
    if (!pass.active) { count(declined); return; }
    count(passes);
    std::uint64_t asked = 0;
    for (const Answer& answer : pass.answers) asked += answer.asked;
    count(checks, asked);
}

// fork: `movsxd rax,dword ptr [rbp+0x94] ; mov r14,qword ptr [rbp+0x88]`, the loop's set-up. rsi holds the marks.
void fork_run(MidContext& c) noexcept {
    const auto* frame = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbp]);
    const auto total = load<std::int32_t>(frame + frame_list_count);
    const auto* entries = load<const unsigned char* const*>(frame + frame_list_entries);
    c.gpr[MidContext::rax] = static_cast<std::uint64_t>(static_cast<std::int64_t>(total));
    c.gpr[MidContext::r14] = reinterpret_cast<std::uint64_t>(entries);
    c.continuation = 0;
    begin_pass(frame, entries, total, reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rsi]));
}

// serve: `xor r8d,r8d ; mov rdx,qword ptr [rdi+0x10] ; mov rcx,rbx`, the check's arguments. rbx is the tech, rdi the
// status and r14 the tech's place in the list. Continuation 0 is the call; a usable answer skips it to 1 (the check
// passed) or 2 (it did not: the loop's next tech), as the engine's `test al,al ; je` would.
void serve_run(MidContext& c) noexcept {
    const auto* status = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rdi]);
    const auto* tech = reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rbx]);
    const auto* country = load<const unsigned char*>(status + status_country);
    c.gpr[MidContext::r8] = 0;
    c.gpr[MidContext::rdx] = reinterpret_cast<std::uint64_t>(country);
    c.gpr[MidContext::rcx] = reinterpret_cast<std::uint64_t>(tech);
    c.continuation = 0;
    if (!on_main_thread()) return;
    pass.pending = none;
    if (!pass.active) return;
    const auto* at = reinterpret_cast<const unsigned char* const*>(c.gpr[MidContext::r14]);
    if (c.gpr[MidContext::rbp] != pass.frame || status != pass.status || country != pass.country ||
        at < pass.entries || at >= pass.entries + pass.count) {
        count(no_entry);
        return;
    }
    const std::size_t index = static_cast<std::size_t>(at - pass.entries);
    const Answer& answer = pass.answers[index];
    if (answer.tech != tech || !answer.asked) { count(no_entry); return; }
    if (pass.engine_checked || site.state() != OffloadState::active) { pass.pending = index; return; }
    c.gpr[MidContext::rax] = answer.passes;
    c.continuation = answer.passes ? 1 : 2;
    count(served);
}

// check: `test al,al ; je NEXT`, after the engine's own call. On an engine-checked pass its answer must be the pass's.
void check_run(MidContext& c) noexcept {
    const bool passes_now = (c.gpr[MidContext::rax] & 0xff) != 0;
    c.continuation = passes_now ? 0 : 1;
    if (!on_main_thread() || pass.pending == none) return;
    const std::size_t index = pass.pending;
    pass.pending = none;
    if (!pass.active) return;
    if (static_cast<bool>(pass.answers[index].passes) != passes_now) {
        count(mismatches);
        site.leave(OffloadState::failed, OffloadReason::mismatch, index);
        return;
    }
    count(engine_checked);
}

bool run_matches(const unsigned char* base, const MidSite& run, const Routine& routine) noexcept {
    return run.routine.rva == routine.rva && run.length >= mid_hook_min_length && run.length <= mid_hook_max_length &&
           run.site >= routine.rva && run.site + run.length <= routine.rva + routine.size &&
           std::memcmp(base + run.site, run.original, run.length) == 0;
}

// The `call rel32` ending at `after` calls `target`.
bool calls(const unsigned char* base, std::uintptr_t after, std::uintptr_t target) noexcept {
    if (after < direct_call_length || base[after - direct_call_length] != 0xe8) return false;
    return after + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(load<std::int32_t>(base + after - 4))) == target;
}

void read_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const TechScanTotals t = tech_scan_totals();
    out[0] = t.served; out[1] = t.passes; out[2] = t.checks; out[3] = t.engine_checked;
    out[4] = t.other_caller; out[5] = t.declined; out[6] = t.no_entry; out[7] = 0;
}
ActivityCounter tech_scan_activity{"tech_scan", Feature2::tech_scan,
                                   {{activity_work, "research checks answered from the workers"},
                                    {activity_other, "scans whose checks the workers computed"},
                                    {activity_other, "checks computed on the workers"},
                                    {activity_other, "engine-checked research checks equal"},
                                    {activity_declined, "scan not the daily refresh's"},
                                    {activity_declined, "scan not offloaded"},
                                    {activity_declined, "no usable answer"}},
                                   &read_activity};
}

bool tech_scan_asks(const unsigned char* tech, const unsigned char* marks, bool reroll) noexcept {
    if (!reroll && marks[static_cast<std::int64_t>(load<std::int32_t>(tech + tech_index))] == mark_alternative)
        return false;
    return (load<std::uint32_t>(tech + tech_flags) & tech_flag_never) == 0;
}

bool tech_scan_routines_match(const unsigned char* base, const TechScanLayout& l) noexcept {
    for (const Routine* r : {&l.scan, &l.can_research})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    return run_matches(base, l.fork, l.scan) && run_matches(base, l.serve, l.scan) && run_matches(base, l.check, l.scan) &&
           l.fork_resume == l.fork.site + l.fork.length && l.call == l.serve.site + l.serve.length &&
           l.check.site == l.call + direct_call_length && l.passed == l.check.site + l.check.length &&
           calls(base, l.check.site, l.can_research.rva) && l.skipped > l.passed &&
           l.skipped < l.scan.rva + l.scan.size && l.profiler_flag_global_rva && calls(base, l.daily_return, l.scan.rva);
}

void configure_tech_scan(unsigned char* base, const TechScanLayout& layout, std::uint32_t thread) noexcept {
    image = base;
    bound = layout;
    pass = Pass{};
    main_thread.store(thread ? thread : process_first_thread(), std::memory_order_relaxed);
}

std::size_t tech_scan_specs(unsigned char* base, const TechScanLayout& l, MidHookSpec (&specs)[tech_scan_runs]) noexcept {
    const auto spec = [&](const MidSite& run, MidHandler handler, std::initializer_list<std::uintptr_t> resume) {
        MidHookSpec s;
        s.site = base + run.site;
        s.length = run.length;
        s.original = run.original;
        s.handler = handler;
        for (const std::uintptr_t at : resume) s.continuations[s.continuation_count++] = base + at;
        return s;
    };
    specs[0] = spec(l.fork, &fork_run, {l.fork_resume});
    specs[1] = spec(l.serve, &serve_run, {l.call, l.passed, l.skipped});
    specs[2] = spec(l.check, &check_run, {l.passed, l.skipped});
    return tech_scan_runs;
}

TechScanTotals tech_scan_totals() noexcept {
    TechScanTotals t;
    t.served = served.load(); t.passes = passes.load(); t.checks = checks.load();
    t.engine_checked = engine_checked.load(); t.other_caller = other_caller.load(); t.declined = declined.load();
    t.no_entry = no_entry.load(); t.mismatches = mismatches.load();
    return t;
}

bool tech_scan_active() noexcept { return site.state() == OffloadState::active; }

void reset_tech_scan_for_tests(std::uint32_t first, std::uint32_t every) noexcept {
    check_first = first;
    check_every = every;
    passes_begun = 0;
    pass = Pass{};
    site.reset_for_tests({first, every, false});
    for (auto* counter : {&served, &passes, &checks, &engine_checked, &other_caller, &declined, &no_entry, &mismatches})
        counter->store(0);
}
}
