#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "ai_item_order.hpp"
#include "build_guard.hpp"
#include "dll_files.hpp"
#include "feature_activity.hpp"
#include "first_thread.hpp"
#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstring>

namespace smt {
AiDispatch original_ai_dispatch = nullptr;
namespace {
template <class T> T load(const unsigned char* at) noexcept { T v; std::memcpy(&v, at, sizeof v); return v; }

// Written by configure_ai_item_order before the hook is enabled, then only read.
unsigned char* image = nullptr;
AiItemOrderLayout bound{};
AiItemDay read_day = nullptr;
AiItemAllowed allowed = nullptr;
std::size_t country_offset = 0;
std::atomic<DWORD> main_thread{0};
double ms_per_tick = 0, us_per_tick = 0;

// The activity summary (feature_activity.hpp). Counted on the main thread.
enum Slot : std::size_t { ordered_slot, control_slot, timed_slot, other_path, other_caller, other_size };
ActivityCounter activity{"ai_item_order", Feature2::ai_item_order,
                         {{activity_work, "AI dispatches started costliest first"},
                          {activity_other, "AI dispatches in the engine's order on control days"},
                          {activity_other, "AI items timed"},
                          {activity_declined, "dispatches on another path (debug flag, task threads off, tick rate)"},
                          {activity_declined, "dispatches on another thread or in a multiplayer session"},
                          {activity_declined, "dispatches of fewer than two items, more than the capacity, or no day"}}};

// Each AI's cost on each weekday (microseconds) and the day it was measured. Main thread only; open addressing by the
// AI object's address, never removed; emptied when full or when the day goes backwards (a loaded save).
struct Past {
    const void* ai;
    std::uint32_t us[7];
    std::int32_t day[7];
};
Past history[ai_item_history];
std::size_t history_used = 0;
std::int32_t last_day = INT_MIN;

void forget() noexcept {
    std::memset(history, 0, sizeof history);
    history_used = 0;
}

Past* find(const void* ai, bool insert) noexcept {
    std::size_t at = static_cast<std::size_t>((reinterpret_cast<std::uintptr_t>(ai) * 0x9e3779b97f4a7c15ull) >> 40) &
                     (ai_item_history - 1);
    for (std::size_t probe = 0; probe < ai_item_history; ++probe, at = (at + 1) & (ai_item_history - 1)) {
        if (history[at].ai == ai) return &history[at];
        if (!history[at].ai) {
            if (!insert) return nullptr;
            if (history_used >= ai_item_history * 3 / 4) {
                forget();
                return find(ai, true);
            }
            history[at].ai = ai;
            for (std::int32_t& d : history[at].day) d = INT_MIN;
            ++history_used;
            return &history[at];
        }
    }
    return nullptr;
}

std::uint64_t predict(const void* ai, std::int32_t day) noexcept {
    const Past* p = find(ai, false);
    if (!p) return 0;
    const int w = day % 7;
    const std::int32_t then = p->day[w];
    return then != INT_MIN && then < day && then >= day - ai_item_memory_days ? p->us[w] : 0;
}

void remember(const void* ai, std::int32_t day, std::uint32_t us) noexcept {
    if (Past* p = find(ai, true)) {
        p->us[day % 7] = us;
        p->day[day % 7] = day;
    }
}

// One dispatch: the copy handed to the engine and each item's times. Written by the main thread before the dispatch
// opens (the release store of `open_count`); during it each item's times are written once, by the thread that ran it.
const void* copy[ai_item_capacity];
std::int32_t order[ai_item_capacity];
std::uint64_t predicted[ai_item_capacity];
std::atomic<std::int64_t> began[ai_item_capacity], ended[ai_item_capacity];
std::atomic<std::int32_t> open_count{0};

struct Closer {
    ~Closer() { open_count.store(0, std::memory_order_release); }
};

// The window, under its lock: the fold writes it on the main thread, the report reads it on the report's thread.
SRWLOCK window_lock = SRWLOCK_INIT;
struct Totals {
    std::uint32_t days[2]{};
    std::int64_t dispatch[2]{}, items[2]{}, longest[2]{}, longest_start[2]{};
    AiItemLong top[ai_item_window_top];
    std::size_t shown = 0;
    std::int32_t first_day = -1, counted_day = INT_MIN;
};
Totals window;
char line[720] = {};

bool on_main_thread() noexcept { return GetCurrentThreadId() == main_thread.load(std::memory_order_relaxed); }

bool runner_path() noexcept {
    return load<unsigned char>(image + bound.debug_flag_rva) == 0 &&
           load<unsigned char>(image + bound.task_threads_flag_rva) != 0 &&
           load<std::int32_t>(image + bound.ticks_per_turn_rva) == 1;
}

std::uint32_t country_of(const void* ai) noexcept {
    if (!ai || !country_offset) return 0;
    return load<std::uint32_t>(static_cast<const unsigned char*>(ai) + country_offset) & 0xffffffu;
}

void fold(std::int32_t day, int kind, std::int32_t count, std::int64_t t0, std::int64_t t1) noexcept {
    std::int64_t sum = 0, longest = 0, longest_start = 0;
    const void* longest_ai = nullptr;
    std::uint64_t timed = 0;
    for (std::int32_t k = 0; k < count; ++k) {
        const std::int64_t e = ended[k].load(std::memory_order_acquire);
        const std::int64_t b = began[k].load(std::memory_order_relaxed);
        if (!e || e < b) continue;
        const std::int64_t cost = e - b;
        ++timed;
        sum += cost;
        const double us = static_cast<double>(cost) * us_per_tick;
        remember(copy[k], day, us >= 4e9 ? 0xffffffffu : static_cast<std::uint32_t>(us));
        if (cost > longest) {
            longest = cost;
            longest_start = std::max<std::int64_t>(b - t0, 0);
            longest_ai = copy[k];
        }
    }
    activity.add(timed_slot, timed);
    AcquireSRWLockExclusive(&window_lock);
    if (window.first_day < 0) window.first_day = day;
    if (window.counted_day != day) {
        window.counted_day = day;
        ++window.days[kind];
    }
    window.dispatch[kind] += t1 - t0;
    window.items[kind] += sum;
    window.longest[kind] += longest;
    window.longest_start[kind] += longest_start;
    if (longest_ai) {
        const AiItemLong item{country_of(longest_ai), day, static_cast<double>(longest) * ms_per_tick, kind == 1};
        std::size_t at = window.shown;
        if (at < ai_item_window_top) ++window.shown;
        else if (item.ms > window.top[ai_item_window_top - 1].ms) at = ai_item_window_top - 1;
        else at = ai_item_window_top;
        if (at < ai_item_window_top) {
            window.top[at] = item;
            for (; at > 0 && window.top[at].ms > window.top[at - 1].ms; --at) std::swap(window.top[at], window.top[at - 1]);
        }
    }
    ReleaseSRWLockExclusive(&window_lock);
}
}

void ai_item_order_permutation(const std::uint64_t* cost, std::int32_t count, std::int32_t* out) noexcept {
    for (std::int32_t k = 0; k < count; ++k) {
        // Insertion sort: stable, no allocation; the lists are a few dozen items.
        std::int32_t at = k;
        while (at > 0 && cost[out[at - 1]] < cost[k]) {
            out[at] = out[at - 1];
            --at;
        }
        out[at] = k;
    }
}

bool ai_item_order_control_day(std::int32_t day) noexcept {
    return day >= 0 && day % ai_item_order_control_every == 0;
}

bool ai_item_order_routines_match(const unsigned char* base, const AiItemOrderLayout& layout) noexcept {
    for (const Routine* r : {&layout.dispatcher, &layout.runner, &layout.body})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    return layout.debug_flag_rva && layout.task_threads_flag_rva && layout.ticks_per_turn_rva;
}

void configure_ai_item_order(unsigned char* base, const AiItemOrderLayout& layout, AiItemDay day,
                             AiItemAllowed allowed_now, std::size_t country, std::uint32_t thread) noexcept {
    image = base;
    bound = layout;
    read_day = day;
    allowed = allowed_now;
    country_offset = country;
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    ms_per_tick = frequency.QuadPart ? 1000.0 / static_cast<double>(frequency.QuadPart) : 0;
    us_per_tick = ms_per_tick * 1000.0;
    main_thread.store(thread ? thread : process_first_thread(), std::memory_order_relaxed);
}

void ai_dispatch_entry(void** items, std::int32_t count) {
    if (!image || !read_day || !runner_path()) {
        activity.add(other_path);
        original_ai_dispatch(items, count);
        return;
    }
    if (!on_main_thread() || (allowed && !allowed())) {
        activity.add(other_caller);
        original_ai_dispatch(items, count);
        return;
    }
    const std::int32_t day = read_day();
    if (!items || count < 2 || count > static_cast<std::int32_t>(ai_item_capacity) || day < 0) {
        activity.add(other_size);
        original_ai_dispatch(items, count);
        return;
    }
    if (day < last_day) forget();
    last_day = day;
    const int kind = ai_item_order_control_day(day) ? 0 : 1;
    if (kind) {
        for (std::int32_t i = 0; i < count; ++i) predicted[i] = predict(items[i], day);
        ai_item_order_permutation(predicted, count, order);
    } else {
        for (std::int32_t i = 0; i < count; ++i) order[i] = i;
    }
    for (std::int32_t k = 0; k < count; ++k) {
        copy[k] = items[order[k]];
        began[k].store(0, std::memory_order_relaxed);
        ended[k].store(0, std::memory_order_relaxed);
    }
    activity.add(kind ? ordered_slot : control_slot);
    LARGE_INTEGER t0{}, t1{};
    {
        Closer closer;
        open_count.store(count, std::memory_order_release);
        QueryPerformanceCounter(&t0);
        // A control day runs the engine's own list; the copy, in its order, only finds each item's times.
        original_ai_dispatch(kind ? const_cast<void**>(copy) : items, count);
        QueryPerformanceCounter(&t1);
    }
    fold(day, kind, count, t0.QuadPart, t1.QuadPart);
}

void ai_item_timed(void* ai, std::int64_t start, std::int64_t end) noexcept {
    const std::int32_t n = open_count.load(std::memory_order_acquire);
    for (std::int32_t k = 0; k < n; ++k)
        if (copy[k] == ai) {
            began[k].store(start, std::memory_order_relaxed);
            ended[k].store(end, std::memory_order_release);
            return;
        }
}

AiItemOrderWindow ai_item_order_window() noexcept {
    AiItemOrderWindow w{};
    AcquireSRWLockShared(&window_lock);
    for (int k = 0; k < 2; ++k) {
        w.days[k] = window.days[k];
        const double per = window.days[k] ? ms_per_tick / window.days[k] : 0;
        w.dispatch_ms[k] = static_cast<double>(window.dispatch[k]) * per;
        w.items_ms[k] = static_cast<double>(window.items[k]) * per;
        w.longest_ms[k] = static_cast<double>(window.longest[k]) * per;
        w.longest_start_ms[k] = static_cast<double>(window.longest_start[k]) * per;
    }
    w.shown = window.shown;
    std::copy(window.top, window.top + window.shown, w.top);
    ReleaseSRWLockShared(&window_lock);
    return w;
}

void ai_item_order_report() noexcept {
    const AiItemOrderWindow w = ai_item_order_window();
    if (!w.days[0] && !w.days[1]) return;
    std::int32_t first = 0;
    AcquireSRWLockShared(&window_lock);
    first = window.first_day;
    ReleaseSRWLockShared(&window_lock);
    int at = std::snprintf(line, sizeof line,
                           "ai_item_order: from game day %d, %u days in the engine's order and %u costliest first; the "
                           "AI dispatch took %.2f and %.2f ms a game day; its items %.2f and %.2f on every thread; the "
                           "longest item %.2f and %.2f, starting %.2f and %.2f ms after the dispatch began; the longest "
                           "items:",
                           first, w.days[0], w.days[1], w.dispatch_ms[0], w.dispatch_ms[1], w.items_ms[0],
                           w.items_ms[1], w.longest_ms[0], w.longest_ms[1], w.longest_start_ms[0],
                           w.longest_start_ms[1]);
    for (std::size_t i = 0; i < w.shown && at > 0 && static_cast<std::size_t>(at) < sizeof line; ++i)
        at += std::snprintf(line + at, sizeof line - at, "%s country %u %.1f ms (day %d, weekday %d, %s)", i ? ";" : "",
                            w.top[i].country, w.top[i].ms, w.top[i].day, w.top[i].day % 7,
                            w.top[i].ordered ? "ordered" : "engine's order");
    append_dll_log(line);
    AcquireSRWLockExclusive(&window_lock);
    window = Totals{};
    ReleaseSRWLockExclusive(&window_lock);
}

const char* ai_item_order_line() noexcept { return line; }

std::uint64_t ai_item_order_predicted(const void* ai, std::int32_t day) noexcept { return day < 0 ? 0 : predict(ai, day); }

void reset_ai_item_order_for_tests() noexcept {
    forget();
    last_day = INT_MIN;
    AcquireSRWLockExclusive(&window_lock);
    window = Totals{};
    ReleaseSRWLockExclusive(&window_lock);
    line[0] = 0;
    open_count.store(0);
}
}
