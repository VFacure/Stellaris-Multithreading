#include "phase_clock.hpp"
#include "feature_activity.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

namespace smt {
namespace {
constexpr std::size_t ring_days = 128;
constexpr std::size_t stack_limit = 64;
constexpr double paused_day_us = 10e6;
constexpr double nominal_ticks_per_us = 3000.0;  // only until QueryPerformanceCounter has moved

struct Row { std::int32_t day; std::uint64_t total, cpu, tick, clock, outside; };

// Set by configure_phase_clock, then read-only.
const char* const* names = nullptr;
const char* const* subsystems = nullptr;
std::size_t count = 0, tick_phase = 0;
ClockDayReader read_day = nullptr;
ClockLineSink line_sink = nullptr;
ClockFileSink file_sink = nullptr;
std::atomic<bool> armed[phase_clock_max_phases]{};
std::uint64_t tsc_start = 0;
LONGLONG qpc_start = 0, qpc_frequency = 1;

std::atomic<DWORD> main_thread{0};

// The main thread's state; nothing else touches it.
std::uint32_t stack[stack_limit]{};
std::size_t depth = 0, overflow = 0, tick_open = 0;
std::uint64_t last = 0;
std::int32_t current_day = -1;
std::uint64_t day_start = 0;
ULONG64 day_cpu_start = 0;
std::uint64_t acc_ticks[phase_clock_max_phases]{};
std::uint32_t acc_calls[phase_clock_max_phases]{};
std::uint64_t acc_tick = 0, acc_clock = 0, acc_outside = 0;

// Closed days: written by the main thread, read by the flusher after `written` is published.
Row rows[ring_days]{};
std::uint64_t row_ticks[ring_days][phase_clock_max_phases]{};
std::uint32_t row_calls[ring_days][phase_clock_max_phases]{};
std::atomic<std::uint64_t> written{0};
std::atomic<std::uint64_t> paused_days{0}, unbalanced{0};

// The flusher's state.
std::uint64_t flushed = 0, dropped = 0;
std::uint32_t window_count = 0;
std::int32_t window_first = 0, window_last = 0;
std::uint64_t window_total = 0, window_cpu = 0, window_tick = 0, window_clock = 0, window_outside = 0;
std::uint64_t window_ticks[phase_clock_max_phases]{};
std::uint64_t window_calls[phase_clock_max_phases]{};

double ticks_per_us_now() noexcept {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const std::uint64_t tsc = __rdtsc();
    const double us = static_cast<double>(now.QuadPart - qpc_start) * 1e6 / static_cast<double>(qpc_frequency);
    return us > 1000.0 ? static_cast<double>(tsc - tsc_start) / us : nominal_ticks_per_us;
}

// The time since the previous event goes to the open span on top, or outside; and to the tick while it is open.
inline void book(std::uint64_t now) noexcept {
    const std::uint64_t span = now - last;
    if (depth) acc_ticks[stack[depth - 1]] += span;
    else acc_outside += span;
    if (tick_open) acc_tick += span;
}

void close_day(std::uint64_t now, std::int32_t next) noexcept {
    ULONG64 cpu = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cpu);
    if (current_day >= 0) {
        const std::uint64_t total = now - day_start;
        if (static_cast<double>(total) > paused_day_us * ticks_per_us_now()) {
            paused_days.fetch_add(1, std::memory_order_relaxed);
        } else {
            const std::uint64_t n = written.load(std::memory_order_relaxed);
            const std::size_t at = static_cast<std::size_t>(n % ring_days);
            rows[at] = Row{current_day, total, cpu - day_cpu_start, acc_tick, acc_clock, acc_outside};
            std::memcpy(row_ticks[at], acc_ticks, sizeof acc_ticks);
            std::memcpy(row_calls[at], acc_calls, sizeof acc_calls);
            written.store(n + 1, std::memory_order_release);
            if (n + 1 - flushed >= phase_clock_flush_days) phase_clock_flush();
        }
    }
    current_day = next;
    day_start = now;
    day_cpu_start = cpu;
    std::memset(acc_ticks, 0, sizeof acc_ticks);
    std::memset(acc_calls, 0, sizeof acc_calls);
    acc_tick = acc_clock = acc_outside = 0;
}

void enter(std::uint32_t phase) noexcept {
    if (phase >= count) return;
    const DWORD self = GetCurrentThreadId();
    DWORD main = main_thread.load(std::memory_order_relaxed);
    if (self != main) {
        // The main thread is the one that first enters the tick; booking starts there.
        if (main || phase != tick_phase || !main_thread.compare_exchange_strong(main, self)) return;
        last = __rdtsc();
    }
    const std::uint64_t t0 = __rdtsc();
    book(t0);
    if (phase == tick_phase && read_day) {
        const std::int32_t day = read_day();
        if (day >= 0 && day != current_day) close_day(t0, day);
    }
    if (depth < stack_limit) {
        stack[depth++] = phase;
        if (phase == tick_phase) ++tick_open;
        ++acc_calls[phase];
    } else {
        ++overflow;
    }
    const std::uint64_t t1 = __rdtsc();
    acc_clock += t1 - t0;
    last = t1;
}

void leave(std::uint32_t phase) noexcept {
    if (phase >= count || GetCurrentThreadId() != main_thread.load(std::memory_order_relaxed)) return;
    const std::uint64_t t0 = __rdtsc();
    book(t0);
    if (overflow) {
        --overflow;
    } else {
        // Normally the top. A span an exception left open (it unwound through the relay) is dropped with it.
        std::size_t at = depth;
        while (at && stack[at - 1] != phase) --at;
        if (at) {
            for (std::size_t k = at - 1; k < depth; ++k)
                if (stack[k] == tick_phase) --tick_open;
            if (depth != at) unbalanced.fetch_add(depth - at, std::memory_order_relaxed);
            depth = at - 1;
        } else {
            unbalanced.fetch_add(1, std::memory_order_relaxed);
        }
    }
    const std::uint64_t t1 = __rdtsc();
    acc_clock += t1 - t0;
    last = t1;
}

void put(char* line, std::size_t size, std::size_t& at, const char* format, ...) noexcept {
    if (at >= size) return;
    va_list args;
    va_start(args, format);
    const int n = std::vsnprintf(line + at, size - at, format, args);
    va_end(args);
    if (n > 0) at = std::min(size - 1, at + static_cast<std::size_t>(n));
}

void window_line(double per_ms) noexcept {
    if (!line_sink || !window_count) return;
    const double days = window_count;
    const auto ms = [&](std::uint64_t ticks) { return static_cast<double>(ticks) / per_ms / days; };
    const double wall = ms(window_total), cpu = ms(window_cpu), tick = ms(window_tick), clock = ms(window_clock),
                 outside = ms(window_outside);
    char line[3072];
    std::size_t at = 0;
    put(line, sizeof line, at, "clock days %d-%d (%u): wall %.2f ms/day = CPU %.2f + waiting %.2f; clock %.2f (%.2f%% of wall); "
                               "tick %.2f; outside %.2f; phases:", window_first, window_last, window_count, wall, cpu,
        std::max(0.0, wall - cpu), clock, wall > 0 ? 100.0 * clock / wall : 0.0, tick, outside);
    std::size_t order[phase_clock_max_phases];
    std::size_t listed = 0;
    for (std::size_t p = 0; p < count; ++p)
        if (armed[p].load(std::memory_order_relaxed) && window_calls[p]) order[listed++] = p;
    std::sort(order, order + listed, [](std::size_t a, std::size_t b) { return window_ticks[a] > window_ticks[b]; });
    for (std::size_t k = 0; k < listed; ++k)
        put(line, sizeof line, at, "%s %s %.2f", k ? "," : "", names[order[k]], ms(window_ticks[order[k]]));
    line_sink(line);
}
}

bool configure_phase_clock(const char* const* phase_names, const char* const* phase_subsystems, std::size_t phase_total,
                           std::size_t tick, ClockDayReader day, ClockFileSink file, ClockLineSink log) noexcept {
    if (!phase_names || !phase_subsystems || !phase_total || phase_total > phase_clock_max_phases || tick >= phase_total ||
        !file)
        return false;
    // The CSV's own columns: a phase of the same name would repeat one.
    const char* reserved[] = {"outside", "total", "cpu", "wait", "clock", "day"};
    for (std::size_t p = 0; p < phase_total; ++p) {
        const char* bad = "=;,\r\n";
        for (const char* name : reserved)
            if (phase_names[p] && !std::strcmp(phase_names[p], name)) return false;
        if (!phase_names[p] || !*phase_names[p] || !phase_subsystems[p] || std::strpbrk(phase_names[p], bad) ||
            std::strpbrk(phase_subsystems[p], "=;\r\n"))
            return false;
    }
    names = phase_names;
    subsystems = phase_subsystems;
    count = phase_total;
    tick_phase = tick;
    read_day = day;
    line_sink = log;
    file_sink = file;
    for (auto& a : armed) a.store(false, std::memory_order_relaxed);
    main_thread.store(0, std::memory_order_relaxed);
    depth = overflow = tick_open = 0;
    current_day = -1;
    std::memset(acc_ticks, 0, sizeof acc_ticks);
    std::memset(acc_calls, 0, sizeof acc_calls);
    acc_tick = acc_clock = acc_outside = 0;
    written.store(0, std::memory_order_relaxed);
    paused_days.store(0, std::memory_order_relaxed);
    unbalanced.store(0, std::memory_order_relaxed);
    flushed = dropped = 0;
    window_count = 0;
    LARGE_INTEGER frequency{}, now{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    qpc_frequency = frequency.QuadPart ? frequency.QuadPart : 1;
    qpc_start = now.QuadPart;
    tsc_start = __rdtsc();
    try {
        std::string line = "# phase_clock 1; phases: ";
        for (std::size_t p = 0; p < count; ++p) ((line += p ? ";" : "") += names[p]) += "=", line += subsystems[p];
        file_sink(line.c_str(), true);
        line = "day";
        for (std::size_t p = 0; p < count; ++p) ((line += ",") += names[p]) += "_us";
        line += ",outside_us,total_us,cpu_us,wait_us,clock_us";
        for (std::size_t p = 0; p < count; ++p) ((line += ",") += names[p]) += "_calls";
        file_sink(line.c_str(), false);
    } catch (...) {
        return false;
    }
    return true;
}

std::size_t phase_count() noexcept { return count; }

std::size_t phase_index(const char* name) noexcept {
    for (std::size_t p = 0; name && p < count; ++p)
        if (!std::strcmp(names[p], name)) return p;
    return count;
}

void mark_phase_armed(std::size_t phase) noexcept {
    if (phase < count) armed[phase].store(true, std::memory_order_relaxed);
}

void write_phase_thunk(unsigned char* at, const PhaseSlot* slot) noexcept {
    const void* relay = reinterpret_cast<const void*>(&smt_phase_relay);
    at[0] = 0x49; at[1] = 0xbb;              // mov r11, imm64
    std::memcpy(at + 2, &slot, 8);
    at[10] = 0xff; at[11] = 0x25;            // jmp qword ptr [rip]
    std::memset(at + 12, 0, 4);
    std::memcpy(at + 16, &relay, 8);
}

void phase_clock_flush() noexcept {
    if (!count) return;
    const std::uint64_t n = written.load(std::memory_order_acquire);
    if (n > flushed + ring_days) {
        dropped += n - ring_days - flushed;
        flushed = n - ring_days;
    }
    if (flushed == n) return;
    const double per_us = ticks_per_us_now();
    for (; flushed < n; ++flushed) {
        const std::size_t at = static_cast<std::size_t>(flushed % ring_days);
        const Row& r = rows[at];
        const auto us = [&](std::uint64_t ticks) { return static_cast<double>(ticks) / per_us; };
        try {
            char cell[64];
            std::snprintf(cell, sizeof cell, "%d", r.day);
            std::string line = cell;
            for (std::size_t p = 0; p < count; ++p) {
                line += ",";
                if (!armed[p].load(std::memory_order_relaxed)) continue;
                std::snprintf(cell, sizeof cell, "%.1f", us(row_ticks[at][p]));
                line += cell;
            }
            const double total = us(r.total), cpu = us(r.cpu);
            std::snprintf(cell, sizeof cell, ",%.1f,%.1f,%.1f,%.1f,%.1f", us(r.outside), total, cpu, std::max(0.0, total - cpu),
                          us(r.clock));
            line += cell;
            for (std::size_t p = 0; p < count; ++p) {
                line += ",";
                if (!armed[p].load(std::memory_order_relaxed)) continue;
                std::snprintf(cell, sizeof cell, "%u", row_calls[at][p]);
                line += cell;
            }
            file_sink(line.c_str(), false);
        } catch (...) {
        }
        if (!window_count) {
            window_first = r.day;
            window_total = window_cpu = window_tick = window_clock = window_outside = 0;
            std::memset(window_ticks, 0, sizeof window_ticks);
            std::memset(window_calls, 0, sizeof window_calls);
        }
        window_last = r.day;
        ++window_count;
        window_total += r.total;
        window_cpu += r.cpu;
        window_tick += r.tick;
        window_clock += r.clock;
        window_outside += r.outside;
        for (std::size_t p = 0; p < count; ++p) {
            window_ticks[p] += row_ticks[at][p];
            window_calls[p] += row_calls[at][p];
        }
        if (window_count == phase_clock_window_days) {
            window_line(per_us * 1000.0);
            window_count = 0;
        }
    }
}

void phase_enter_index(std::uint32_t phase) noexcept { enter(phase); }
void phase_leave_index(std::uint32_t phase) noexcept { leave(phase); }

bool phase_clock_last_day(PhaseDay& out) noexcept {
    const std::uint64_t n = written.load(std::memory_order_acquire);
    if (!n) return false;
    const std::size_t at = static_cast<std::size_t>((n - 1) % ring_days);
    const Row& r = rows[at];
    out = PhaseDay{r.day, r.total, r.cpu, r.tick, r.clock, r.outside, row_ticks[at], row_calls[at]};
    return true;
}

double phase_clock_ticks_per_us() noexcept { return ticks_per_us_now(); }

namespace {
// The activity summary (feature_activity.hpp): the game days the clock timed, and those it left out.
void read_phase_clock_activity(std::uint64_t (&t)[activity_slots]) noexcept {
    t[0] = written.load(std::memory_order_relaxed);
    t[1] = paused_days.load(std::memory_order_relaxed);
}
ActivityCounter phase_clock_activity{"phase_clock", Feature2::phase_clock,
                                     {{activity_work, "game days timed"},
                                      {activity_other, "days not timed (paused or loading)"}},
                                     &read_phase_clock_activity};
}
}

extern "C" void smt_phase_enter(const smt::PhaseSlot* slot) noexcept { smt::phase_enter_index(slot->phase); }
extern "C" void smt_phase_leave(const smt::PhaseSlot* slot) noexcept { smt::phase_leave_index(slot->phase); }
