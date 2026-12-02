#include "script_watch.hpp"
#include "dll_files.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <unordered_map>
#include <vector>

namespace smt {
EventRoutine original_event_trigger = nullptr;
EventRoutine original_event_run = nullptr;

namespace {
enum Kind : int { trigger = 0, run = 1 };

// One thread's counts, keyed by the event's name object (stable for the event's lifetime). Only the owning thread
// writes; the report reads with relaxed loads (a count may be a few runs behind, never torn).
constexpr std::size_t slots = 8192, max_tables = 256, tick_every = 4096;
struct Slot {
    std::atomic<const void*> key{nullptr};
    std::atomic<std::uint64_t> runs[2]{}, ticks[2]{};
};
struct Table {
    Slot slot[slots];
    std::atomic<std::uint64_t> overflow{0};
};
std::atomic<Table*> tables[max_tables];
std::atomic<std::uint32_t> table_count{0};
thread_local Table* mine = nullptr;
thread_local bool no_table = false;
thread_local std::uint64_t child_ticks = 0;   // time of events started inside the current one
thread_local std::uint32_t since_tick = 0;

ScriptWatchSettings settings{};
ScriptWatchWorld world{};
std::atomic<bool> configured{false};
std::atomic<std::uint64_t> reports{0};

void bump(std::atomic<std::uint64_t>& value, std::uint64_t by) noexcept {
    value.store(value.load(std::memory_order_relaxed) + by, std::memory_order_relaxed);
}

Table* table() noexcept {
    if (mine || no_table) return mine;
    const std::uint32_t index = table_count.fetch_add(1, std::memory_order_relaxed);
    if (index >= max_tables) { no_table = true; return nullptr; }
    mine = new (std::nothrow) Table();
    if (!mine) { no_table = true; return nullptr; }
    tables[index].store(mine, std::memory_order_release);
    return mine;
}

void record(const void* key, Kind kind, std::uint64_t self) noexcept {
    Table* t = table();
    if (!t) return;
    std::uint64_t h = reinterpret_cast<std::uintptr_t>(key) * 0x9e3779b97f4a7c15ull;
    for (std::size_t probe = 0; probe < 16; ++probe) {
        Slot& s = t->slot[((h >> 40) + probe) & (slots - 1)];
        const void* have = s.key.load(std::memory_order_relaxed);
        if (have == key || (!have && (s.key.store(key, std::memory_order_release), true))) {
            bump(s.runs[kind], 1);
            bump(s.ticks[kind], self);
            return;
        }
    }
    bump(t->overflow, 1);
}

template <Kind kind>
std::uintptr_t timed(void* event, void* scope, void* r8, void* r9, EventRoutine original, std::ptrdiff_t name_offset) {
    const std::uint64_t outer = child_ticks;
    child_ticks = 0;
    const std::uint64_t start = __rdtsc();
    const std::uintptr_t result = original(event, scope, r8, r9);
    const std::uint64_t spent = __rdtsc() - start;
    const std::uint64_t self = spent > child_ticks ? spent - child_ticks : 0;
    child_ticks = outer + spent;
    record(static_cast<const char*>(event) + name_offset, kind, self);
    if (++since_tick >= tick_every) {
        since_tick = 0;
        script_watch_tick();
    }
    return result;
}

// The report's own state, used only under report_lock.
std::mutex report_lock;
struct Totals { std::uint64_t runs[2]{}, ticks[2]{}; };
std::unordered_map<const void*, Totals> baseline;
std::int64_t window_epoch = -1;
std::int32_t window_first = -1;
std::uint64_t window_tsc = 0;
LARGE_INTEGER window_qpc{};

std::unordered_map<const void*, Totals> current() {
    std::unordered_map<const void*, Totals> out;
    const std::uint32_t n = std::min<std::uint32_t>(table_count.load(std::memory_order_relaxed), max_tables);
    for (std::uint32_t i = 0; i < n; ++i) {
        const Table* t = tables[i].load(std::memory_order_acquire);
        if (!t) continue;
        for (const Slot& s : t->slot) {
            const void* key = s.key.load(std::memory_order_acquire);
            if (!key) continue;
            Totals& total = out[key];
            for (int k = 0; k < 2; ++k) {
                total.runs[k] += s.runs[k].load(std::memory_order_relaxed);
                total.ticks[k] += s.ticks[k].load(std::memory_order_relaxed);
            }
        }
    }
    return out;
}

void emit(const char* line) noexcept {
    if (world.sink) world.sink(line);
    else append_dll_file_line(L"stellaris_mt_script.log", line);
}

void start_window(std::int64_t epoch, std::int32_t day) {
    baseline = current();
    window_epoch = epoch;
    window_first = day;
    window_tsc = __rdtsc();
    QueryPerformanceCounter(&window_qpc);
}

void write_report(std::int32_t last_day) {
    auto now = current();
    LARGE_INTEGER qpc, freq;
    QueryPerformanceCounter(&qpc);
    QueryPerformanceFrequency(&freq);
    const double ms = static_cast<double>(qpc.QuadPart - window_qpc.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
    const double ticks_per_ms = ms > 0 ? static_cast<double>(__rdtsc() - window_tsc) / ms : 0;
    const double days = static_cast<double>(last_day - window_first + 1);
    struct Row { const void* key; double runs[2], ms[2]; };
    std::vector<Row> rows;
    double all_ms = 0, all_runs = 0;
    for (const auto& [key, total] : now) {
        const Totals& before = baseline[key];
        Row row{key, {}, {}};
        bool any = false;
        for (int k = 0; k < 2; ++k) {
            const std::uint64_t r = total.runs[k] - before.runs[k], t = total.ticks[k] - before.ticks[k];
            row.runs[k] = static_cast<double>(r) / days;
            row.ms[k] = ticks_per_ms > 0 ? static_cast<double>(t) / ticks_per_ms / days : 0;
            any = any || r;
        }
        if (!any) continue;
        all_ms += row.ms[0] + row.ms[1];
        all_runs += row.runs[0] + row.runs[1];
        rows.push_back(row);
    }
    char line[512];
    std::snprintf(line, sizeof line, "script_watch: game days %d-%d (%.0f days): %zu events ran, %.0f runs and %.1f ms a day in all",
                  window_first, last_day, days, rows.size(), all_runs, all_ms);
    emit(line);
    // The mod names come from the index the DLL reads at start-up (script_watch_mods.hpp); until it is ready, ids only.
    const bool name_mods = world.mod_of && (!world.mods_ready || world.mods_ready());
    if (world.mod_of && !name_mods) emit("  (the mod names are still being read; the next report names them)");
    const auto list = [&](const char* title, auto better) {
        std::sort(rows.begin(), rows.end(), better);
        std::snprintf(line, sizeof line, "  by %s:", title);
        emit(line);
        for (std::size_t i = 0; i < rows.size() && i < settings.top; ++i) {
            const Row& r = rows[i];
            const std::string id = script_watch_event_name(r.key);
            // The row: rank, id, runs and time; then the mod when the world names it (last, so a tool can append it).
            std::string mod, workshop, owner;
            if (name_mods)
                owner = !id.empty() && world.mod_of(id.c_str(), mod, workshop)
                            ? "  " + mod + (workshop.empty() ? std::string() : " [" + workshop + "]") : "  (mod not known)";
            std::snprintf(line, sizeof line, "  %2zu. %-40s %10.0f runs/day %9.2f ms/day (trigger %.2f ms, run %.2f ms)%s",
                          i + 1, id.empty() ? "(unnamed)" : id.c_str(),
                          r.runs[0] + r.runs[1], r.ms[0] + r.ms[1], r.ms[0], r.ms[1], owner.c_str());
            emit(line);
        }
    };
    list("time per day", [](const Row& a, const Row& b) { return a.ms[0] + a.ms[1] > b.ms[0] + b.ms[1]; });
    list("runs per day", [](const Row& a, const Row& b) { return a.runs[0] + a.runs[1] > b.runs[0] + b.runs[1]; });
    reports.fetch_add(1, std::memory_order_relaxed);
}
}

std::string script_watch_event_name(const void* name_object) noexcept {
    // MSVC std::string: the characters (or a pointer to them when capacity >= 16), size at +0x10, capacity at +0x18.
    const auto* bytes = static_cast<const unsigned char*>(name_object);
    std::uint64_t size, capacity;
    std::memcpy(&size, bytes + 0x10, 8);
    std::memcpy(&capacity, bytes + 0x18, 8);
    if (size == 0 || size > 200 || capacity < size || capacity < 15) return {};
    const char* text = reinterpret_cast<const char*>(bytes);
    if (capacity >= 16) std::memcpy(&text, bytes, 8);
    std::string out(text, static_cast<std::size_t>(size));
    for (const char c : out)
        if (c < 0x20 || c > 0x7e) return {};
    return out;
}

bool script_watch_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& w = build.script_watch;
    const auto matches = [&](const Routine& r) { return r.size && expected_code(base + r.rva, r.size, r.sha256); };
    return matches(w.event_trigger) && matches(w.event_run) && w.trigger_name_offset == 0x20 && w.run_name_offset == -0x58;
}

std::uintptr_t event_trigger_entry(void* event, void* scope, void* r8, void* r9) {
    return timed<trigger>(event, scope, r8, r9, original_event_trigger, world.trigger_name_offset);
}

std::uintptr_t event_run_entry(void* event, void* scope, void* r8, void* r9) {
    return timed<run>(event, scope, r8, r9, original_event_run, world.run_name_offset);
}

void configure_script_watch(const ScriptWatchSettings& s, const ScriptWatchWorld& w) noexcept {
    const std::lock_guard lock(report_lock);
    settings = s;
    world = w;
    const std::uint32_t n = std::min<std::uint32_t>(table_count.load(), max_tables);
    for (std::uint32_t i = 0; i < n; ++i)
        if (Table* t = tables[i].load()) {
            for (Slot& slot : t->slot) {
                slot.key.store(nullptr);
                for (int k = 0; k < 2; ++k) slot.runs[k].store(0), slot.ticks[k].store(0);
            }
            t->overflow.store(0);
        }
    baseline.clear();
    window_epoch = -1;
    window_first = -1;
    reports.store(0);
    configured.store(true, std::memory_order_release);
}

void script_watch_tick() noexcept {
    if (!configured.load(std::memory_order_acquire) || !world.day_key) return;
    std::unique_lock lock(report_lock, std::try_to_lock);
    if (!lock.owns_lock()) return;
    const std::int64_t key = world.day_key(world.context);
    if (!key) return;
    const std::int64_t epoch = key >> 32;
    const auto day = static_cast<std::int32_t>((key & 0xffffffff) - 1);
    try {
        if (epoch != window_epoch || window_first < 0 || day < window_first) {
            start_window(epoch, day);   // a new game or a load: nothing before it is reported
            return;
        }
        if (day - window_first < static_cast<std::int32_t>(settings.every_days)) return;
        write_report(day - 1);
        start_window(epoch, day);
    } catch (...) {
        // out of memory while reporting: skip this window, keep counting
    }
}

ScriptWatchTotals script_watch_totals() noexcept {
    ScriptWatchTotals out{};
    const std::uint32_t n = std::min<std::uint32_t>(table_count.load(), max_tables);
    std::unordered_map<const void*, bool> seen;
    for (std::uint32_t i = 0; i < n; ++i) {
        const Table* t = tables[i].load();
        if (!t) continue;
        out.overflow_runs += t->overflow.load();
        for (const Slot& s : t->slot) {
            const void* key = s.key.load();
            if (!key) continue;
            seen[key] = true;
            out.trigger_runs += s.runs[trigger].load();
            out.run_runs += s.runs[run].load();
        }
    }
    out.events = seen.size();
    out.reports = reports.load();
    return out;
}
}
