#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include "pass_grain.hpp"
#include "dll_files.hpp"
#include "engine_caller.hpp"
#include "feature_activity.hpp"
#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace smt {
EngineSplit original_engine_split = nullptr;
EngineTaskWait original_engine_task_wait = nullptr;
namespace {
template <class T> T load(const unsigned char* at) noexcept { T v; std::memcpy(&v, at, sizeof v); return v; }
template <class T> void store(unsigned char* at, T v) noexcept { std::memcpy(at, &v, sizeof v); }

// Written by configure_pass_grain before the hooks are enabled, then only read.
unsigned char* image = nullptr;
PassGrainDay read_day = nullptr;
std::atomic<DWORD> main_thread{0};
double ms_per_tick = 0;
constexpr std::size_t allowed_capacity = 128;
std::uintptr_t allowed[allowed_capacity];   // the proven sites' return addresses, sorted
std::size_t allowed_count = 0;

// The activity summary (feature_activity.hpp). Counted on every thread that splits.
enum Slot : std::size_t { made_finer, control_day, not_proven, not_chunked, already_fine };
ActivityCounter activity{"pass_grain", Feature2::pass_grain,
                         {{activity_work, "splits made finer"},
                          {activity_other, "splits left to the engine on control days"},
                          {activity_declined, "splits at a site not proven"},
                          {activity_declined, "splits not chunked by the thread count"},
                          {activity_declined, "splits already as fine"}}};

// The main thread's waits, booked per pass and kind of day (0: the engine's chunks, 1: finer). Written only by the main
// thread; the report reads them.
struct Pass {
    std::atomic<std::uint32_t> routine{0};
    std::atomic<std::uint64_t> ticks[2]{}, waits[2]{};
};
Pass passes[pass_grain_site_capacity + 1];     // the last one holds the passes beyond the capacity
std::atomic<std::size_t> pass_count{0};
std::atomic<std::uint32_t> days[2]{};
// The main thread's map from a wait's return address to its pass: open addressing, never removed (the engine has a
// few hundred wait call sites). When full, a new site's routine is looked up on every call.
struct Return { std::uintptr_t address; std::size_t pass; };
constexpr std::size_t return_slots = 1024;
Return returns[return_slots];
std::size_t return_count = 0;
std::int32_t last_day = INT_MIN;

// The report's own state: the totals at the start of its window. Touched only by the report.
std::uint64_t base_ticks[pass_grain_site_capacity + 1][2]{}, base_waits[pass_grain_site_capacity + 1][2]{};
std::uint32_t base_days[2]{};
std::int32_t window_first = -1;
char line[720] = {};

int kind_of(std::int32_t day) noexcept {
    return pass_grain_control_day(day, pass_grain_control_every) ? 0 : 1;
}

bool on_main_thread() noexcept {
    return GetCurrentThreadId() == main_thread.load(std::memory_order_relaxed);
}

bool proven(std::uintptr_t return_address) noexcept {
    return std::binary_search(allowed, allowed + allowed_count, return_address);
}

// The process's first thread: the one the game loop runs on (its WinMain).
DWORD first_thread() noexcept {
    const DWORD process = GetCurrentProcessId();
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof entry;
    DWORD best = 0;
    ULONGLONG earliest = ~0ull;
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != process) continue;
        HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID);
        if (!thread) continue;
        FILETIME created{}, exited{}, kernel{}, user{};
        if (GetThreadTimes(thread, &created, &exited, &kernel, &user)) {
            const ULONGLONG at = (static_cast<ULONGLONG>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
            if (at < earliest) { earliest = at; best = entry.th32ThreadID; }
        }
        CloseHandle(thread);
    }
    CloseHandle(snapshot);
    return best;
}

// The routine a return address lies in, as an RVA: the primary entry of its unwind chain. The call site (return
// address less 5) when the image has no unwind entry for it.
std::uint32_t routine_of(std::uintptr_t address) noexcept {
    const auto fallback = static_cast<std::uint32_t>(address - reinterpret_cast<std::uintptr_t>(image) - 5);
    DWORD64 base = 0;
    const RUNTIME_FUNCTION* f = RtlLookupFunctionEntry(address, &base, nullptr);
    if (!f || base != reinterpret_cast<DWORD64>(image)) return fallback;
    for (int depth = 0; depth < 8; ++depth) {
        const unsigned char* info = image + f->UnwindData;
        if (!((info[0] >> 3) & UNW_FLAG_CHAININFO)) break;
        const unsigned codes = (info[2] + 1u) & ~1u;
        f = reinterpret_cast<const RUNTIME_FUNCTION*>(info + 4 + 2 * codes);
    }
    return f->BeginAddress;
}

std::size_t pass_for(std::uintptr_t return_address) noexcept {
    std::size_t at = static_cast<std::size_t>((return_address * 0x9e3779b97f4a7c15ull) >> 54) & (return_slots - 1);
    for (std::size_t probe = 0; probe < return_slots; ++probe, at = (at + 1) & (return_slots - 1)) {
        if (returns[at].address == return_address) return returns[at].pass;
        if (!returns[at].address) break;
    }
    const std::uint32_t routine = routine_of(return_address);
    const std::size_t known = pass_count.load(std::memory_order_relaxed);
    std::size_t pass = pass_grain_site_capacity;
    for (std::size_t i = 0; i < known; ++i)
        if (passes[i].routine.load(std::memory_order_relaxed) == routine) { pass = i; break; }
    if (pass == pass_grain_site_capacity && known < pass_grain_site_capacity) {
        pass = known;
        passes[pass].routine.store(routine, std::memory_order_relaxed);
        pass_count.store(known + 1, std::memory_order_release);
    }
    if (return_count < return_slots / 2 && !returns[at].address) {
        returns[at] = {return_address, pass};
        ++return_count;
    }
    return pass;
}

void add(std::atomic<std::uint64_t>& cell, std::uint64_t n) noexcept {
    cell.store(cell.load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
}

void note_day(std::int32_t day) noexcept {
    if (day < 0 || day == last_day) return;
    last_day = day;
    auto& d = days[kind_of(day)];
    d.store(d.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    if (window_first < 0) window_first = day;
}

void shape(unsigned char* d, std::uintptr_t return_address) noexcept {
    const std::int32_t day = read_day ? read_day() : -1;
    if (on_main_thread()) note_day(day);
    if (!proven(return_address)) { activity.add(not_proven); return; }
    const auto mode = load<std::int32_t>(d + split_shape::mode);
    if (mode < 0 || mode > 2) { activity.add(not_chunked); return; }
    if (pass_grain_control_day(day, pass_grain_control_every)) { activity.add(control_day); return; }
    const auto grain = load<std::int32_t>(d + split_shape::grain);
    const std::int32_t finer = pass_grain_finer(load<std::int32_t>(d + split_shape::begin),
                                                load<std::int32_t>(d + split_shape::end),
                                                load<std::int32_t>(d + split_shape::threads), grain, mode,
                                                pass_grain_chunks);
    if (finer >= grain) { activity.add(already_fine); return; }
    store<std::int32_t>(d + split_shape::grain, finer);
    activity.add(made_finer);
}
}

std::int32_t pass_grain_finer(std::int32_t begin, std::int32_t end, std::int32_t threads, std::int32_t grain,
                              std::int32_t mode, std::int32_t chunks) noexcept {
    if (mode < 0 || mode > 2 || end <= begin || threads < 2 || grain <= 1 || chunks < 1) return grain;
    const std::int64_t items = static_cast<std::int64_t>(end) - begin;
    std::int64_t finer = items / (static_cast<std::int64_t>(threads) * chunks);
    if (finer < 1) finer = 1;
    return finer < grain ? static_cast<std::int32_t>(finer) : grain;
}

bool pass_grain_control_day(std::int32_t day, std::int32_t every) noexcept {
    return day >= 0 && every > 0 && day % every == 0;
}

void configure_pass_grain(unsigned char* base, const PassGrainLayout& layout, PassGrainDay day,
                          std::uint32_t thread) noexcept {
    image = base;
    read_day = day;
    allowed_count = 0;
    for (std::size_t i = 0; i < layout.site_count && allowed_count < allowed_capacity; ++i)
        allowed[allowed_count++] = reinterpret_cast<std::uintptr_t>(base) + layout.sites[i] + 5;
    std::sort(allowed, allowed + allowed_count);
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    ms_per_tick = frequency.QuadPart ? 1000.0 / static_cast<double>(frequency.QuadPart) : 0;
    main_thread.store(thread ? thread : first_thread(), std::memory_order_relaxed);
}

void* engine_split_entry(void* out, std::int32_t begin, std::int32_t end, std::int32_t mode, void* unused,
                         const void* pool) {
    void* d = original_engine_split(out, begin, end, mode, unused, pool);
    if (d) shape(static_cast<unsigned char*>(d), reinterpret_cast<std::uintptr_t>(engine_caller(__builtin_return_address(0))));
    return d;
}

void engine_task_wait_entry(void* handle) {
    if (!on_main_thread() || !read_day) { original_engine_task_wait(handle); return; }
    // The wait's own first test: no task, or one already done, returns at once.
    const auto* task = load<const unsigned char*>(static_cast<const unsigned char*>(handle) + wait_shape::handle_task);
    if (!task || static_cast<unsigned char>(task[wait_shape::task_state] - wait_shape::done) <= 1) {
        original_engine_task_wait(handle);
        return;
    }
    const std::int32_t day = read_day();
    if (day < 0) { original_engine_task_wait(handle); return; }
    const auto return_address = reinterpret_cast<std::uintptr_t>(engine_caller(__builtin_return_address(0)));
    LARGE_INTEGER before{}, after{};
    QueryPerformanceCounter(&before);
    original_engine_task_wait(handle);
    QueryPerformanceCounter(&after);
    note_day(day);
    Pass& p = passes[pass_for(return_address)];
    const int kind = kind_of(day);
    add(p.ticks[kind], static_cast<std::uint64_t>(after.QuadPart - before.QuadPart));
    add(p.waits[kind], 1);
}

PassGrainWindow pass_grain_window() noexcept {
    PassGrainWindow w{};
    const std::uint32_t d[2] = {days[0].load(std::memory_order_relaxed) - base_days[0],
                                days[1].load(std::memory_order_relaxed) - base_days[1]};
    w.engine_days = d[0];
    w.finer_days = d[1];
    const std::size_t known = pass_count.load(std::memory_order_acquire);
    PassGrainPass all[pass_grain_site_capacity + 1];
    std::size_t used = 0;
    for (std::size_t i = 0; i <= pass_grain_site_capacity; ++i) {
        if (i < pass_grain_site_capacity && i >= known) continue;
        PassGrainPass p{};
        p.routine = i < pass_grain_site_capacity ? passes[i].routine.load(std::memory_order_relaxed) : 0;
        const std::uint64_t t0 = passes[i].ticks[0].load(std::memory_order_relaxed) - base_ticks[i][0];
        const std::uint64_t t1 = passes[i].ticks[1].load(std::memory_order_relaxed) - base_ticks[i][1];
        p.engine_waits = passes[i].waits[0].load(std::memory_order_relaxed) - base_waits[i][0];
        p.finer_waits = passes[i].waits[1].load(std::memory_order_relaxed) - base_waits[i][1];
        if (!p.engine_waits && !p.finer_waits) continue;
        p.engine_ms = d[0] ? static_cast<double>(t0) * ms_per_tick / d[0] : 0;
        p.finer_ms = d[1] ? static_cast<double>(t1) * ms_per_tick / d[1] : 0;
        w.engine_ms += p.engine_ms;
        w.finer_ms += p.finer_ms;
        all[used++] = p;
    }
    w.passes = used;
    std::sort(all, all + used, [](const PassGrainPass& a, const PassGrainPass& b) {
        return a.engine_ms + a.finer_ms > b.engine_ms + b.finer_ms;
    });
    w.shown = std::min<std::size_t>(used, std::size(w.top));
    std::copy(all, all + w.shown, w.top);
    return w;
}

void pass_grain_report() noexcept {
    const PassGrainWindow w = pass_grain_window();
    if (!w.engine_days && !w.finer_days) return;
    int at = std::snprintf(line, sizeof line,
                           "pass_grain: from game day %d, %u days with the engine's chunks and %u with finer ones; the "
                           "main thread waited for the workers' last tasks %.2f ms a game day with the engine's chunks "
                           "and %.2f with finer ones; by pass (engine, finer):",
                           window_first, w.engine_days, w.finer_days, w.engine_ms, w.finer_ms);
    for (std::size_t i = 0; i < w.shown && at > 0 && static_cast<std::size_t>(at) < sizeof line; ++i) {
        const PassGrainPass& p = w.top[i];
        char name[24];
        if (p.routine) std::snprintf(name, sizeof name, "%#x", p.routine);
        else std::snprintf(name, sizeof name, "the rest");
        at += std::snprintf(line + at, sizeof line - at, "%s %s %.2f, %.2f", i ? ";" : "", name, p.engine_ms, p.finer_ms);
    }
    append_dll_log(line);
    // The next window starts here.
    for (std::size_t i = 0; i <= pass_grain_site_capacity; ++i)
        for (int k = 0; k < 2; ++k) {
            base_ticks[i][k] = passes[i].ticks[k].load(std::memory_order_relaxed);
            base_waits[i][k] = passes[i].waits[k].load(std::memory_order_relaxed);
        }
    for (int k = 0; k < 2; ++k) base_days[k] = days[k].load(std::memory_order_relaxed);
    window_first = -1;
}

const char* pass_grain_line() noexcept { return line; }

void reset_pass_grain_for_tests() noexcept {
    for (auto& p : passes) {
        p.routine.store(0);
        for (int k = 0; k < 2; ++k) { p.ticks[k].store(0); p.waits[k].store(0); }
    }
    pass_count.store(0);
    days[0].store(0);
    days[1].store(0);
    std::memset(returns, 0, sizeof returns);
    return_count = 0;
    last_day = INT_MIN;
    std::memset(base_ticks, 0, sizeof base_ticks);
    std::memset(base_waits, 0, sizeof base_waits);
    base_days[0] = base_days[1] = 0;
    window_first = -1;
    line[0] = 0;
}
}
