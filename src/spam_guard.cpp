#include "spam_guard.hpp"
#include "engine_caller.hpp"
#include "build_guard.hpp"
#include "dll_files.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <iterator>
#include <cstdio>
#include <cstring>
#include <utility>
#include "feature_activity.hpp"

namespace smt {
namespace {
struct Slot {
    SpamOperation op{};
    bool used = false;
    const void* entry_resume = nullptr;
    const void* pass_resume = nullptr;
    SpamRoutine entry_original = nullptr;
    SpamRoutine pass_original = nullptr;
    bool is_loop = false;
    SpamLoop loop{};
};

// One scope of one operation. Records are never removed, only reset all together when the game epoch moves.
struct Record {
    std::uint64_t scope = 0;
    std::uint32_t op = 0;
    bool used = false, cut = false, has_inputs = false;
    std::int32_t day = -1, last_run_day = -1, observed_day = -1;
    std::uint32_t units_today = 0;
    std::uint64_t inputs_after = 0;
};

struct Window {
    SpamTotals counts{};
    std::uint64_t cut_scopes[8]{};
    std::size_t cut_count = 0;
    std::uint32_t events = 0;
};

// A governed call in flight on this thread: the pass hook reads it.
struct Call {
    SpamArgs args{};
    std::uint32_t budget = 0, passes = 0;
    bool reached = false, stopped = false;
};

Slot slots[spam_operation_capacity];
Record records[spam_scope_capacity];
Window windows[spam_operation_capacity];
SpamTotals totals[spam_operation_capacity];
SpamGuardSettings settings{};
SpamWorld world{};
std::uint64_t table_epoch = 0;
std::int32_t window_start = -1;
bool table_full_reported = false;
SRWLOCK lock = SRWLOCK_INIT;
thread_local Call* current[spam_operation_capacity];

// A retry loop's call in flight on this thread, known from the loop's own counter.
struct LoopCall {
    std::uint64_t generation = 0, scope = 0, epoch = 0;
    std::int32_t day = 0;
    std::uint32_t tries = 0, budget = 0;
    bool open = false;
};
thread_local LoopCall loop_calls[spam_operation_capacity];
std::uint64_t generation = 1;  // a configure_spam_guard forgets every thread's open loop call

std::uint32_t threshold_of(const SpamOperation& op) noexcept { return std::max(settings.threshold, op.threshold_floor); }

struct Locked {
    Locked() { AcquireSRWLockExclusive(&lock); }
    ~Locked() { ReleaseSRWLockExclusive(&lock); }
};

void emit(const char* line) noexcept {
    if (world.sink) world.sink(line); else append_dll_log(line);
}

void local_time(char (&out)[24]) noexcept {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    std::snprintf(out, sizeof out, "%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
}

std::uint64_t mix(std::uint64_t op, std::uint64_t scope) noexcept {
    std::uint64_t h = (scope + 0x9e3779b97f4a7c15ull) ^ (op * 0xff51afd7ed558ccdull);
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    return h ^ (h >> 29);
}

// The record of (op, scope), made on first sight; nullptr when the table is full (that scope runs ungoverned).
Record* find(std::size_t op, std::uint64_t scope) noexcept {
    std::size_t at = mix(op, scope) % spam_scope_capacity;
    for (std::size_t probe = 0; probe < spam_scope_capacity; ++probe, at = (at + 1) % spam_scope_capacity) {
        Record& r = records[at];
        if (!r.used) {
            r = Record{};
            r.used = true;
            r.op = static_cast<std::uint32_t>(op);
            r.scope = scope;
            return &r;
        }
        if (r.op == op && r.scope == scope) return &r;
    }
    if (!table_full_reported) {
        table_full_reported = true;
        emit("spam_guard: the scope table is full; further scopes run ungoverned until the next load");
    }
    return nullptr;
}

void add(SpamTotals& to, std::uint64_t SpamTotals::*field, std::uint64_t value, std::size_t op) noexcept {
    to.*field += value;
    windows[op].counts.*field += value;
}

void event(std::size_t op, std::int32_t day, std::uint64_t scope, const char* what) noexcept {
    Window& w = windows[op];
    if (!settings.detect || w.events >= spam_event_lines) return;
    ++w.events;
    char when[24];
    local_time(when);
    char line[256];
    if (slots[op].is_loop)  // a retry loop's scope is the call site that calls it
        std::snprintf(line, sizeof line, "spam_guard %s %s day %d: call site 0x%llx %s", slots[op].op.name, when, day,
                      static_cast<unsigned long long>(scope), what);
    else
        std::snprintf(line, sizeof line, "spam_guard %s %s day %d: scope %llu %s", slots[op].op.name, when, day,
                      static_cast<unsigned long long>(scope), what);
    emit(line);
}

// With `cut = off` a scope over the threshold is only reported, once a day.
void observe(std::size_t op, Record& r, std::int32_t day, std::uint32_t units) noexcept {
    if (r.observed_day == day) return;
    r.observed_day = day;
    char what[160];
    std::snprintf(what, sizeof what, "is spamming: %u %s today without reaching its goal; observed, not cut (cut = off)",
                  units, slots[op].op.counts_passes ? (slots[op].is_loop ? "tries" : "passes") : "runs");
    event(op, day, r.scope, what);
}

void close_window(std::int32_t last_day) noexcept {
    char when[24];
    local_time(when);
    for (std::size_t i = 0; i < spam_operation_capacity; ++i) {
        if (!slots[i].used) continue;
        Window& w = windows[i];
        char line[512];
        if (spam_window_line(slots[i].op.name, w.counts, w.cut_scopes, w.cut_count, slots[i].op.counts_passes, when,
                             window_start, last_day, line, sizeof line))
            emit(line);
        w = Window{};
    }
}

// A new game state (a load, a new game) forgets every scope; a 30-day window closes into the log.
void roll(std::uint64_t epoch, std::int32_t day) noexcept {
    if (epoch != table_epoch) {
        for (Record& r : records) r = Record{};
        for (Window& w : windows) w = Window{};
        table_epoch = epoch;
        window_start = day;
        table_full_reported = false;
        return;
    }
    if (window_start < 0 || day < window_start) window_start = day;
    if (day - window_start >= spam_window_days) {
        close_window(day - 1);
        window_start = day;
    }
}

void trip(std::size_t op, Record& r, std::int32_t day, std::uint32_t units) noexcept {
    r.cut = true;
    add(totals[op], &SpamTotals::trips, 1, op);
    Window& w = windows[op];
    if (w.cut_count < std::size(w.cut_scopes) &&
        std::find(w.cut_scopes, w.cut_scopes + w.cut_count, r.scope) == w.cut_scopes + w.cut_count)
        w.cut_scopes[w.cut_count++] = r.scope;
    const SpamOperation& o = slots[op].op;
    char what[160];
    if (slots[op].is_loop)
        std::snprintf(what, sizeof what, "tripped after %u tries today in calls that ran out; cut to %u tries a call", units,
                      settings.budget);
    else if (o.reduction == SpamReduction::pass_budget)
        std::snprintf(what, sizeof what, "tripped after %u passes without reaching its goal; cut to %u passes a day", units,
                      settings.budget);
    else if (o.reduction == SpamReduction::every_n_days)
        std::snprintf(what, sizeof what, "tripped after %u runs without reaching its goal; cut to one run every %u days",
                      units, settings.every_days);
    else
        std::snprintf(what, sizeof what, "tripped after %u runs without reaching its goal; skipped", units);
    event(op, day, r.scope, what);
}

void lift(std::size_t op, Record& r, std::int32_t day, const char* why) noexcept {
    r.cut = false;
    add(totals[op], &SpamTotals::lifted, 1, op);
    char what[96];
    std::snprintf(what, sizeof what, "cut lifted: %s", why);
    event(op, day, r.scope, what);
}

template<std::size_t I> __attribute__((noinline)) std::uintptr_t entry_detour(std::uintptr_t a, std::uintptr_t b,
                                                                             std::uintptr_t c, std::uintptr_t d) {
    if (smt::engine_caller(__builtin_return_address(0)) != slots[I].entry_resume) return slots[I].entry_original(a, b, c, d);
    return spam_govern_call(I, SpamArgs{a, b, c, d});
}
template<std::size_t I> __attribute__((noinline)) std::uintptr_t pass_detour(std::uintptr_t a, std::uintptr_t b,
                                                                            std::uintptr_t c, std::uintptr_t d) {
    const std::uintptr_t result = slots[I].pass_original(a, b, c, d);
    if (smt::engine_caller(__builtin_return_address(0)) != slots[I].pass_resume) return result;
    return spam_govern_pass(I, result);
}
template<std::size_t... I> constexpr auto entry_table(std::index_sequence<I...>) { return std::array<SpamRoutine, sizeof...(I)>{&entry_detour<I>...}; }
template<std::size_t... I> constexpr auto pass_table(std::index_sequence<I...>) { return std::array<SpamRoutine, sizeof...(I)>{&pass_detour<I>...}; }
constexpr auto entry_detours = entry_table(std::make_index_sequence<spam_operation_capacity>{});
constexpr auto pass_detours = pass_table(std::make_index_sequence<spam_operation_capacity>{});
}

void configure_spam_guard(const SpamGuardSettings& s, const SpamWorld& w) noexcept {
    Locked guard;
    settings = s;
    world = w;
    for (Slot& slot : slots) slot = Slot{};
    for (Record& r : records) r = Record{};
    for (Window& win : windows) win = Window{};
    for (SpamTotals& t : totals) t = SpamTotals{};
    table_epoch = 0;
    window_start = -1;
    table_full_reported = false;
    ++generation;
}

std::size_t add_spam_operation(const SpamOperation& op, const void* entry_resume, const void* pass_resume) noexcept {
    if (!op.name || !op.applies || !op.scope || !op.inputs || !op.goal || !entry_resume) return spam_operation_capacity;
    if (op.counts_passes && (!op.pass_goal || !op.stop || !pass_resume)) return spam_operation_capacity;
    if (op.reduction == SpamReduction::pass_budget && !op.counts_passes) return spam_operation_capacity;
    Locked guard;
    for (std::size_t i = 0; i < spam_operation_capacity; ++i) {
        if (slots[i].used) continue;
        slots[i].op = op;
        slots[i].used = true;
        slots[i].entry_resume = entry_resume;
        slots[i].pass_resume = pass_resume;
        return i;
    }
    return spam_operation_capacity;
}

SpamRoutine spam_entry_detour(std::size_t index) noexcept { return index < spam_operation_capacity ? entry_detours[index] : nullptr; }
SpamRoutine spam_pass_detour(std::size_t index) noexcept { return index < spam_operation_capacity ? pass_detours[index] : nullptr; }
SpamRoutine* spam_entry_original(std::size_t index) noexcept { return index < spam_operation_capacity ? &slots[index].entry_original : nullptr; }
SpamRoutine* spam_pass_original(std::size_t index) noexcept { return index < spam_operation_capacity ? &slots[index].pass_original : nullptr; }

std::uintptr_t spam_govern_call(std::size_t index, const SpamArgs& args) {
    const Slot& slot = slots[index];
    const SpamOperation& op = slot.op;
    const auto engine = [&] { return slot.entry_original(args.a, args.b, args.c, args.d); };
    // A nested call of the same operation, or a call the declaration does not describe, is the engine's.
    if (current[index] || !op.applies(args)) return engine();
    const std::int64_t key = world.day_key ? world.day_key(world.context) : 0;
    if (key <= 0 || (world.allowed && !world.allowed(world.context))) return engine();
    const std::uint64_t epoch = static_cast<std::uint64_t>(key) >> 32;
    // A day key is (epoch << 32) | (day + 1), game_epoch.hpp.
    const std::int32_t day = static_cast<std::int32_t>(key & 0xffffffff) - 1;
    const std::uint64_t scope = op.scope(args);
    const std::uint64_t inputs = op.inputs(args);

    std::uint32_t budget = 0xffffffffu;
    bool skip = false;
    {
        Locked guard;
        roll(epoch, day);
        add(totals[index], &SpamTotals::calls, 1, index);
        if (Record* r = find(index, scope)) {
            if (r->day != day) {
                r->day = day;
                r->units_today = 0;
            }
            if (r->cut && r->has_inputs && r->inputs_after != inputs) lift(index, *r, day, "its inputs changed");
            const std::uint32_t threshold = threshold_of(op);
            if (!r->cut) {
                budget = !settings.cut ? 0xffffffffu : r->units_today < threshold ? threshold - r->units_today : 1;
            } else if (op.reduction == SpamReduction::pass_budget) {
                budget = settings.budget;
            } else if (op.reduction == SpamReduction::every_n_days &&
                       (r->last_run_day < 0 || day - r->last_run_day >= static_cast<std::int32_t>(settings.every_days))) {
                budget = 0xffffffffu;
            } else {
                skip = true;
                add(totals[index], &SpamTotals::skipped, 1, index);
                add(totals[index], &SpamTotals::held_back, op.counts_passes ? op.engine_limit : 1, index);
            }
        }
    }
    if (skip) return op.skip_result;

    Call call;
    call.args = args;
    call.budget = op.counts_passes ? budget : 0xffffffffu;
    current[index] = &call;
    const std::uintptr_t result = engine();
    current[index] = nullptr;
    const bool reached = (op.counts_passes && call.reached) || op.goal(args);
    const std::uint64_t after = op.inputs(args);
    const std::uint32_t units = op.counts_passes ? call.passes : 1;
    {
        Locked guard;
        add(totals[index], &SpamTotals::units, units, index);
        Record* r = table_epoch == epoch ? find(index, scope) : nullptr;
        if (r) {
            const bool was_cut = r->cut;
            r->units_today += units;
            if (reached) {
                add(totals[index], &SpamTotals::goal_calls, 1, index);
                totals[index].max_goal_units = std::max<std::uint64_t>(totals[index].max_goal_units, units);
                windows[index].counts.max_goal_units = std::max<std::uint64_t>(windows[index].counts.max_goal_units, units);
                if (was_cut) lift(index, *r, day, "it reached its goal");
            } else if (!was_cut && !settings.cut && r->units_today >= threshold_of(op)) {
                observe(index, *r, day, r->units_today);
            } else if (!was_cut && (op.counts_passes ? call.stopped : r->units_today >= threshold_of(op))) {
                trip(index, *r, day, r->units_today);
                if (op.engine_limit > units) add(totals[index], &SpamTotals::held_back, op.engine_limit - units, index);
            } else if (was_cut) {
                add(totals[index], &SpamTotals::cut_calls, 1, index);
                add(totals[index], &SpamTotals::cut_units, units, index);
                if (op.counts_passes && op.engine_limit > units)
                    add(totals[index], &SpamTotals::held_back, op.engine_limit - units, index);
            }
            r->inputs_after = after;
            r->has_inputs = true;
            r->last_run_day = day;
        }
    }
    return result;
}

std::uintptr_t spam_govern_pass(std::size_t index, std::uintptr_t result) noexcept {
    Call* call = current[index];
    if (!call) return result;                       // a pass of a call the guard does not govern
    ++call->passes;
    const SpamOperation& op = slots[index].op;
    if (op.pass_goal(call->args, result)) {
        call->reached = true;
        return result;
    }
    if (call->passes >= call->budget) {             // end the loop the engine's own way
        call->stopped = true;
        return op.stop(call->args);
    }
    return result;
}

SpamTotals spam_totals(std::size_t index) noexcept {
    Locked guard;
    return index < spam_operation_capacity ? totals[index] : SpamTotals{};
}

bool spam_scope_cut(std::size_t index, std::uint64_t scope) noexcept {
    Locked guard;
    for (const Record& r : records)
        if (r.used && r.op == index && r.scope == scope) return r.cut;
    return false;
}

int spam_window_line(const char* name, const SpamTotals& w, const std::uint64_t* cut_scopes, std::size_t cut_count,
                     bool counts_passes, const char* local_time_text, std::int32_t first_day, std::int32_t last_day,
                     char* out, std::size_t size) noexcept {
    if (!out || !size || !name) return 0;
    const char* unit = counts_passes ? "passes" : "runs";
    char scopes[160] = "none";
    std::size_t used = 0;
    for (std::size_t i = 0; i < cut_count && used + 24 < sizeof scopes; ++i)
        used += static_cast<std::size_t>(std::snprintf(scopes + used, sizeof scopes - used, "%s%llu", i ? " " : "",
                                                       static_cast<unsigned long long>(cut_scopes[i])));
    const int n = std::snprintf(
        out, size,
        "spam_guard %s %s days %d-%d (%d): calls %llu, %s %llu (goal reached in %llu calls, at most %llu %s), trips %llu, "
        "cut calls %llu (%llu %s), skipped %llu, lifted %llu, up to %llu %s held back; cut: %s",
        name, local_time_text ? local_time_text : "-", first_day, last_day, last_day - first_day + 1,
        static_cast<unsigned long long>(w.calls), unit, static_cast<unsigned long long>(w.units),
        static_cast<unsigned long long>(w.goal_calls), static_cast<unsigned long long>(w.max_goal_units), unit,
        static_cast<unsigned long long>(w.trips), static_cast<unsigned long long>(w.cut_calls),
        static_cast<unsigned long long>(w.cut_units), unit, static_cast<unsigned long long>(w.skipped),
        static_cast<unsigned long long>(w.lifted), static_cast<unsigned long long>(w.held_back), unit, scopes);
    return n > 0 && static_cast<std::size_t>(n) < size ? n : 0;
}

// ---- Retry loops ---------------------------------------------------------------------------------------------------
namespace {
// Ends the loop call on this thread: `reached` it ended before its bound, `stopped` the guard ended it, else it ran out.
void finish_loop_call(std::size_t index, LoopCall& call, bool reached, bool stopped) noexcept {
    call.open = false;
    if (call.generation != generation) return;
    const Slot& slot = slots[index];
    const std::uint32_t tries = call.tries, bound = slot.loop.bound;
    Locked guard;
    add(totals[index], &SpamTotals::units, tries, index);
    Record* r = table_epoch == call.epoch ? find(index, call.scope) : nullptr;
    if (reached) {
        add(totals[index], &SpamTotals::goal_calls, 1, index);
        totals[index].max_goal_units = std::max<std::uint64_t>(totals[index].max_goal_units, tries);
        windows[index].counts.max_goal_units = std::max<std::uint64_t>(windows[index].counts.max_goal_units, tries);
        if (r && r->cut) lift(index, *r, call.day, "a call reached its goal");
        return;
    }
    if (stopped) {
        add(totals[index], &SpamTotals::cut_calls, 1, index);
        add(totals[index], &SpamTotals::cut_units, tries, index);
        if (bound > tries) add(totals[index], &SpamTotals::held_back, bound - tries, index);
    }
    if (!r) return;
    if (r->day != call.day) {
        r->day = call.day;
        r->units_today = 0;
    }
    r->units_today += tries;
    r->last_run_day = call.day;
    if (r->cut || r->units_today < threshold_of(slot.op)) return;
    if (settings.cut) trip(index, *r, call.day, r->units_today);
    else observe(index, *r, call.day, r->units_today);
}

std::uint64_t parity_flag(std::uint32_t value) noexcept {
    return (__builtin_popcount(value & 0xff) & 1) ? 0 : 0x4;
}
// The flags `cmp a, b` sets on 32-bit operands (CF, PF, AF, ZF, SF, OF), merged into rflags.
std::uint64_t cmp32_flags(std::uint64_t rflags, std::uint32_t a, std::uint32_t b) noexcept {
    const std::uint32_t r = a - b;
    // The six status flags cmp writes: CF 0x1, PF 0x4, AF 0x10, ZF 0x40, SF 0x80, OF 0x800.
    std::uint64_t f = rflags & ~0x8d5ull;
    if (a < b) f |= 0x1;
    f |= parity_flag(r);
    if ((a ^ b ^ r) & 0x10) f |= 0x10;
    if (r == 0) f |= 0x40;
    if (r & 0x80000000u) f |= 0x80;
    if ((a ^ b) & (a ^ r) & 0x80000000u) f |= 0x800;
    return f;
}
// The flags `test a, a` sets (CF and OF clear; AF is left as it was, the instruction leaves it undefined).
std::uint64_t test32_flags(std::uint64_t rflags, std::uint32_t a) noexcept {
    // The five flags test writes: CF 0x1, PF 0x4, ZF 0x40, SF 0x80, OF 0x800 (CF and OF cleared).
    std::uint64_t f = rflags & ~0x8c5ull;
    f |= parity_flag(a);
    if (a == 0) f |= 0x40;
    if (a & 0x80000000u) f |= 0x80;
    return f;
}

template<std::size_t I> void loop_handler(MidContext& c) noexcept {
    const SpamLoop& loop = slots[I].loop;
    std::uint64_t* g = c.gpr;
    const std::uint32_t bound = loop.bound;
    switch (loop.kind) {
    case SpamLoopKind::name_pick: {         // inc ebx; cmp ebx, bound; jl again
        const std::uint32_t ebx = static_cast<std::uint32_t>(g[MidContext::rbx]) + 1;
        g[MidContext::rbx] = ebx;
        const bool natural = static_cast<std::int32_t>(ebx) >= static_cast<std::int32_t>(bound);
        const bool stop = spam_govern_try(I, ebx, natural, c);
        c.rflags = cmp32_flags(c.rflags, stop ? bound : ebx, bound);
        c.continuation = natural || stop ? 1 : 0;
        break;
    }
    case SpamLoopKind::name_unique: {       // inc r15d; cmp r15d, bound; mov rbx, [rbp+0x60]
        const std::uint32_t r15 = static_cast<std::uint32_t>(g[MidContext::r15]) + 1;
        g[MidContext::r15] = r15;
        const bool natural = static_cast<std::int32_t>(r15) >= static_cast<std::int32_t>(bound);
        const bool stop = spam_govern_try(I, r15, natural, c);
        c.rflags = cmp32_flags(c.rflags, stop ? bound : r15, bound);
        g[MidContext::rbx] = *reinterpret_cast<const std::uint64_t*>(g[MidContext::rbp] + 0x60);
        c.continuation = 0;
        break;
    }
    case SpamLoopKind::species_name: {      // cmp r15d, bound; lea rax, [lea_target]
        const std::uint32_t r15 = static_cast<std::uint32_t>(g[MidContext::r15]);
        const bool natural = static_cast<std::int32_t>(r15) >= static_cast<std::int32_t>(bound);
        const bool stop = spam_govern_try(I, r15, natural, c);
        c.rflags = cmp32_flags(c.rflags, stop ? bound : r15, bound);
        g[MidContext::rax] = reinterpret_cast<std::uintptr_t>(loop.lea_target);
        c.continuation = 0;
        break;
    }
    case SpamLoopKind::species_traits: {    // test ebx, ebx; jle done (ebx counts the tries left)
        const std::int32_t left = static_cast<std::int32_t>(g[MidContext::rbx]);
        const bool natural = left <= 0;
        const std::uint32_t tries = natural ? bound : static_cast<std::uint32_t>(left) >= bound ? 0 : bound - left;
        const bool stop = spam_govern_try(I, tries, natural, c);
        c.rflags = test32_flags(c.rflags, stop ? 0 : static_cast<std::uint32_t>(left));
        c.continuation = natural || stop ? 1 : 0;
        break;
    }
    }
}
template<std::size_t... I> constexpr auto loop_table(std::index_sequence<I...>) { return std::array<MidHandler, sizeof...(I)>{&loop_handler<I>...}; }
constexpr auto loop_handlers = loop_table(std::make_index_sequence<spam_operation_capacity>{});

bool loop_applies(const SpamArgs&) noexcept { return true; }
std::uint64_t loop_scope(const SpamArgs&) noexcept { return 0; }
std::uint64_t loop_inputs(const SpamArgs&) noexcept { return 0; }
bool loop_goal(const SpamArgs&) noexcept { return false; }
bool loop_pass_goal(const SpamArgs&, std::uintptr_t) noexcept { return false; }
std::uintptr_t loop_stop(const SpamArgs&) noexcept { return 0; }
}

const char* spam_loop_name(SpamLoopKind kind) noexcept {
    switch (kind) {
    case SpamLoopKind::name_pick: return "name_pick";
    case SpamLoopKind::name_unique: return "name_unique";
    case SpamLoopKind::species_name: return "species_name";
    case SpamLoopKind::species_traits: return "species_traits";
    }
    return nullptr;
}

std::uint32_t spam_loop_continuation_count(SpamLoopKind kind) noexcept {
    return kind == SpamLoopKind::name_pick || kind == SpamLoopKind::species_traits ? 2 : 1;
}

std::size_t add_spam_loop(const SpamLoop& loop) noexcept {
    const char* name = spam_loop_name(loop.kind);
    if (!name || !loop.site || !loop.bound || loop.bound > 0x7fffffffu) return spam_operation_capacity;
    if (loop.kind == SpamLoopKind::species_name && !loop.lea_target) return spam_operation_capacity;
    SpamOperation op{};
    op.name = name;
    op.reduction = SpamReduction::pass_budget;
    op.engine_limit = loop.bound;
    op.counts_passes = true;
    op.applies = &loop_applies;
    op.scope = &loop_scope;
    op.inputs = &loop_inputs;
    op.goal = &loop_goal;
    op.pass_goal = &loop_pass_goal;
    op.stop = &loop_stop;
    op.threshold_floor = loop.bound * 10;   // ten calls a day that run out, from one call site
    Locked guard;
    for (std::size_t i = 0; i < spam_operation_capacity; ++i) {
        if (slots[i].used) continue;
        slots[i] = Slot{};
        slots[i].op = op;
        slots[i].used = true;
        slots[i].is_loop = true;
        slots[i].loop = loop;
        if (!slots[i].loop.caller) slots[i].loop.caller = &spam_loop_caller;
        return i;
    }
    return spam_operation_capacity;
}

MidHandler spam_loop_handler(std::size_t index) noexcept {
    return index < spam_operation_capacity ? loop_handlers[index] : nullptr;
}

bool spam_govern_try(std::size_t index, std::uint32_t tries, bool exhausted, const MidContext& context) noexcept {
    if (index >= spam_operation_capacity || !slots[index].is_loop) return false;
    const Slot& slot = slots[index];
    LoopCall& call = loop_calls[index];
    if (call.open && call.generation != generation) call.open = false;
    // The counter restarted: a new call. The one before it on this thread did not run out, so it reached its goal.
    if (!call.open || tries <= call.tries) {
        if (call.open) finish_loop_call(index, call, true, false);
        const std::int64_t key = world.day_key ? world.day_key(world.context) : 0;
        if (key <= 0 || (world.allowed && !world.allowed(world.context))) return false;
        call = LoopCall{};
        call.generation = generation;
        call.epoch = static_cast<std::uint64_t>(key) >> 32;
        // A day key is (epoch << 32) | (day + 1), game_epoch.hpp.
        call.day = static_cast<std::int32_t>(key & 0xffffffff) - 1;
        call.scope = slot.loop.caller(context, slot.loop.site);
        call.budget = 0xffffffffu;
        call.open = true;
        Locked guard;
        roll(call.epoch, call.day);
        add(totals[index], &SpamTotals::calls, 1, index);
        if (Record* r = find(index, call.scope); r && r->cut && settings.cut) call.budget = settings.budget;
    }
    call.tries = tries;
    if (exhausted) {
        finish_loop_call(index, call, false, false);
        return false;
    }
    if (tries >= call.budget) {
        finish_loop_call(index, call, false, true);
        return true;
    }
    return false;
}

std::uint64_t spam_loop_caller(const MidContext& c, const unsigned char* site) noexcept {
    DWORD64 image = 0;
    PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(site), &image, nullptr);
    if (!function) return 0;
    CONTEXT context{};
    context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    DWORD64* registers[] = {&context.Rax, &context.Rcx, &context.Rdx, &context.Rbx, &context.Rsp, &context.Rbp, &context.Rsi,
                            &context.Rdi, &context.R8, &context.R9, &context.R10, &context.R11, &context.R12, &context.R13,
                            &context.R14, &context.R15};
    for (std::size_t i = 0; i < 16; ++i) *registers[i] = c.gpr[i];
    context.Rip = reinterpret_cast<DWORD64>(site);
    void* handler_data = nullptr;
    DWORD64 frame = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, function, &context, &handler_data, &frame, nullptr);
    return context.Rip >= image ? context.Rip - image : context.Rip;
}

bool spam_loops_match(const unsigned char* base, const SpamGuardLayout& layout) noexcept {
    if (layout.loop_count > spam_loop_capacity) return false;
    for (std::size_t i = 0; i < layout.loop_count; ++i) {
        const SpamLoopLayout& l = layout.loops[i];
        const Routine& r = l.run.routine;
        if (l.kind >= spam_loop_kind_count || !l.bound || !r.size || !r.sha256) return false;
        if (l.run.length < mid_hook_min_length || l.run.length > mid_hook_max_length) return false;
        if (l.run.site < r.rva || l.run.site + l.run.length > r.rva + r.size) return false;
        if (!expected_code(base + r.rva, r.size, r.sha256)) return false;
        if (std::memcmp(base + l.run.site, l.run.original, l.run.length) != 0) return false;
        if ((static_cast<SpamLoopKind>(l.kind) == SpamLoopKind::species_name) != (l.lea_target != 0)) return false;
    }
    return true;
}

std::size_t spam_loop_specs(unsigned char* base, const SpamGuardLayout& layout, MidHookSpec* out) noexcept {
    std::size_t count = 0;
    for (std::size_t i = 0; i < layout.loop_count && i < spam_loop_capacity; ++i) {
        const SpamLoopLayout& l = layout.loops[i];
        SpamLoop loop{};
        loop.kind = static_cast<SpamLoopKind>(l.kind);
        loop.site = base + l.run.site;
        loop.lea_target = l.lea_target ? base + l.lea_target : nullptr;
        loop.bound = l.bound;
        const std::size_t index = add_spam_loop(loop);
        if (index >= spam_operation_capacity) return spam_loop_capacity + 1;
        MidHookSpec& spec = out[count++];
        spec = MidHookSpec{};
        spec.site = base + l.run.site;
        spec.length = l.run.length;
        spec.original = l.run.original;
        spec.handler = spam_loop_handler(index);
        switch (loop.kind) {
        case SpamLoopKind::name_pick:
            spec.continuations[0] = base + l.again;
            spec.continuations[1] = base + l.done;
            break;
        case SpamLoopKind::species_traits:
            spec.continuations[0] = base + l.run.site + l.run.length;
            spec.continuations[1] = base + l.done;
            break;
        default:
            spec.continuations[0] = base + l.run.site + l.run.length;
            break;
        }
        spec.continuation_count = spam_loop_continuation_count(loop.kind);
    }
    return count;
}

// ---- The ethics repair --------------------------------------------------------------------------------------------
namespace {
struct EthicsView {
    const std::int32_t* cap = nullptr;
    std::size_t container = 0, list = 0, count = 0, cost = 0, id = 0;
} ethics;

std::int32_t ethics_count(std::uintptr_t container) noexcept {
    return *reinterpret_cast<const std::int32_t*>(container + ethics.count);
}
const std::uintptr_t* ethics_list(std::uintptr_t container) noexcept {
    return *reinterpret_cast<const std::uintptr_t* const*>(container + ethics.list);
}
std::int32_t ethics_points(std::uintptr_t container) noexcept {
    std::int32_t sum = 0;
    const std::uintptr_t* list = ethics_list(container);
    for (std::int32_t i = 0, n = ethics_count(container); i < n; ++i)
        sum += *reinterpret_cast<const std::int32_t*>(list[i] + ethics.cost);
    return sum;
}
// rcx is the country's ethics container and rdx the country (phase 12 passes country + container_offset and country).
bool ethics_applies(const SpamArgs& a) noexcept { return a.a && a.b && a.a == a.b + ethics.container && ethics.cap; }
std::uint64_t ethics_scope(const SpamArgs& a) noexcept { return *reinterpret_cast<const std::uint32_t*>(a.b + ethics.id); }
// The cap and the ethics the country holds, in order: what the repair reads besides script weights.
std::uint64_t ethics_inputs(const SpamArgs& a) noexcept {
    std::uint64_t h = 0xcbf29ce484222325ull;
    const auto fold = [&](std::uint64_t v) { h = (h ^ v) * 0x100000001b3ull; };
    fold(static_cast<std::uint32_t>(*ethics.cap));
    const std::int32_t n = ethics_count(a.a);
    fold(static_cast<std::uint32_t>(n));
    const std::uintptr_t* list = ethics_list(a.a);
    for (std::int32_t i = 0; i < n; ++i) fold(list[i]);
    return h;
}
bool ethics_goal(const SpamArgs& a) noexcept { return ethics_points(a.a) == *ethics.cap; }
bool ethics_pass_goal(const SpamArgs&, std::uintptr_t recount) noexcept { return static_cast<std::int32_t>(recount) == *ethics.cap; }
// The repair loops while the recount differs from the cap in ebp; returning the cap ends it at the back edge.
std::uintptr_t ethics_stop(const SpamArgs&) noexcept { return static_cast<std::uint32_t>(*ethics.cap); }

bool direct_call(const unsigned char* base, std::uintptr_t site, std::uintptr_t target) noexcept {
    if (base[site] != 0xe8) return false;
    std::int32_t rel;
    std::memcpy(&rel, base + site + 1, 4);
    return static_cast<std::int64_t>(site + 5) + rel == static_cast<std::int64_t>(target);
}
}

bool ethics_repair_routines_match(const unsigned char* base, const EthicsRepairLayout& l) noexcept {
    const Routine* routines[] = {&l.caller, &l.entry, &l.pass};
    for (const Routine* r : routines)
        if (!r->size || !r->sha256 || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    if (!l.cap_rva || !l.container_offset || !l.count_offset || !l.cost_offset || !l.country_id_offset || !l.pass_limit)
        return false;
    if (l.entry_resume != l.entry_site + 5 || l.pass_resume != l.pass_site + 5) return false;
    if (l.entry_site < l.caller.rva || l.entry_site + 5 > l.caller.rva + l.caller.size) return false;
    if (l.pass_site < l.entry.rva || l.pass_site + 5 > l.entry.rva + l.entry.size) return false;
    return direct_call(base, l.entry_site, l.entry.rva) && direct_call(base, l.pass_site, l.pass.rva);
}

SpamOperation ethics_repair_operation(const EthicsRepairLayout& l, const std::int32_t* cap) noexcept {
    ethics = EthicsView{cap, l.container_offset, l.list_offset, l.count_offset, l.cost_offset, l.country_id_offset};
    SpamOperation op{};
    op.name = "ethics_repair";
    op.reduction = SpamReduction::pass_budget;
    op.engine_limit = l.pass_limit;
    op.counts_passes = true;
    op.applies = &ethics_applies;
    op.scope = &ethics_scope;
    op.inputs = &ethics_inputs;
    op.goal = &ethics_goal;
    op.pass_goal = &ethics_pass_goal;
    op.stop = &ethics_stop;
    op.skip_result = 0;
    return op;
}
}

// The 30-day activity summary (feature_activity.hpp): every guarded operation's totals added up. The guard's job is to
// watch; a trip is the rare case it exists for.
namespace smt {
namespace {
void read_spam_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    for (std::size_t i = 0; i < spam_operation_capacity; ++i) {
        const SpamTotals t = spam_totals(i);
        out[0] += t.calls;
        out[1] += t.trips;
        out[2] += t.cut_calls;
        out[3] += t.skipped;
        out[4] += t.held_back;
    }
}
ActivityCounter spam_activity{"spam_guard", Feature2::spam_guard,
                              {{activity_work, "guarded calls watched"}, {activity_work, "trips"},
                               {activity_work, "cut calls"}, {activity_work, "runs skipped"},
                               {activity_other, "passes held back"}},
                              &read_spam_activity};
}
}
