#include "script_watch.hpp"
#include "dll_files.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "script_mark.hpp"
#include "script_sampler.hpp"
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
#include "feature_activity.hpp"

namespace smt {
EventRoutine original_event_trigger = nullptr;
EventRoutine original_event_run = nullptr;
WatchScriptedTrigger original_watch_scripted_trigger = nullptr;
WatchOnActionRunner original_watch_on_action = nullptr;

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
    std::uintptr_t result;
    {
        ScriptMarkScope mark(static_cast<const char*>(event) + name_offset,
                             kind == trigger ? ScriptKind::event_trigger : ScriptKind::event_run);
        result = original(event, scope, r8, r9);
    }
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

// The sampler's counts at the window's start (script_sampler.hpp).
std::unordered_map<std::uint64_t, std::uint64_t> sample_base;
std::uint64_t sample_base_none = 0, sample_base_total = 0;

void take_sample_base() {
    const ScriptSample s = script_sample_snapshot();
    sample_base.clear();
    for (const ScriptTicks& o : s.objects) sample_base[o.word] = o.ticks;
    sample_base_none = s.none;
    sample_base_total = s.total;
}

// True when [at, at + bytes) lies in committed, readable memory: a marked object may have been freed since (a game
// loaded over it), so its name is read only after this check.
bool readable(const void* at, std::size_t bytes) noexcept {
    const auto* p = static_cast<const unsigned char*>(at);
    while (bytes) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(p, &info, sizeof info) || info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !(info.Protect & 0xEE))   // 0xEE: any readable protection
            return false;
        const auto* end = static_cast<const unsigned char*>(info.BaseAddress) + info.RegionSize;
        const std::size_t here = static_cast<std::size_t>(end - p);
        if (here >= bytes) return true;
        p = end;
        bytes -= here;
    }
    return true;
}

// The id of a marked object: its MSVC std::string read only where the memory is readable.
std::string marked_name(const void* object, ScriptKind kind) {
    std::ptrdiff_t offset = 0;
    if (kind == ScriptKind::scripted_trigger) offset = world.scripted_trigger_name_offset;
    else if (kind == ScriptKind::on_action) offset = world.on_action_name_offset;
    else if (kind != ScriptKind::event_trigger && kind != ScriptKind::event_run) return {};
    if (kind != ScriptKind::event_trigger && kind != ScriptKind::event_run && !offset) return {};
    const auto* name = static_cast<const unsigned char*>(object) + offset;
    if (!readable(name, 0x20)) return {};
    std::uint64_t size, capacity;
    std::memcpy(&size, name + 0x10, 8);
    std::memcpy(&capacity, name + 0x18, 8);
    if (capacity >= 16) {
        const unsigned char* text;
        std::memcpy(&text, name, 8);
        if (size > 200 || !readable(text, static_cast<std::size_t>(size))) return {};
    }
    return script_watch_event_name(name);
}

const char* kind_word(ScriptKind kind) {
    switch (kind) {
        case ScriptKind::event_trigger: return "event trigger";
        case ScriptKind::event_run: return "event";
        case ScriptKind::scripted_trigger: return "scripted trigger";
        case ScriptKind::on_action: return "on_action";
        default: return "script";
    }
}

void write_sampled(double days) {
    const ScriptSample s = script_sample_snapshot();
    if (s.total <= sample_base_total || days <= 0) return;
    const double ms_per_tick = static_cast<double>(s.period_us) / 1000.0;
    const auto per_day = [&](std::uint64_t ticks) { return static_cast<double>(ticks) * ms_per_tick / days; };
    // Rows by kind and name: one scripted trigger has a call site per use, all named alike.
    struct Row { ScriptKind kind; std::string name; std::uint64_t ticks; };
    std::vector<Row> rows;
    std::unordered_map<std::string, std::size_t> at;
    std::uint64_t by_kind[static_cast<int>(ScriptKind::count)] = {};
    for (const ScriptTicks& o : s.objects) {
        const auto base = sample_base.find(o.word);
        const std::uint64_t ticks = o.ticks - (base == sample_base.end() ? 0 : base->second);
        if (!ticks) continue;
        const ScriptKind kind = script_mark_kind(o.word);
        by_kind[static_cast<int>(kind) < static_cast<int>(ScriptKind::count) ? static_cast<int>(kind) : 0] += ticks;
        std::string name = marked_name(script_mark_object(o.word), kind);
        if (name.empty()) name = "(unnamed)";
        const std::string key = std::string(kind_word(kind)) + "\x1f" + name;
        const auto [it, fresh] = at.try_emplace(key, rows.size());
        if (fresh) rows.push_back({kind, name, ticks});
        else rows[it->second].ticks += ticks;
    }
    const std::uint64_t total = s.total - sample_base_total, none = s.none - sample_base_none;
    char line[512];
    std::snprintf(line, sizeof line,
                  "  sampled main thread (every %.0f us): %.1f ms a day inside watched script (events %.1f, scripted "
                  "triggers %.1f, on_actions %.1f), %.1f ms a day outside it; scripted effects count in their caller",
                  static_cast<double>(s.period_us), per_day(total - none),
                  per_day(by_kind[static_cast<int>(ScriptKind::event_trigger)] + by_kind[static_cast<int>(ScriptKind::event_run)]),
                  per_day(by_kind[static_cast<int>(ScriptKind::scripted_trigger)]),
                  per_day(by_kind[static_cast<int>(ScriptKind::on_action)]), per_day(none));
    emit(line);
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.ticks > b.ticks; });
    const bool name_mods = world.mods_ready ? world.mods_ready() : true;
    for (std::size_t i = 0; i < rows.size() && i < settings.top; ++i) {
        const Row& r = rows[i];
        std::string mod, workshop, owner;
        if (name_mods && r.name != "(unnamed)") {
            bool known = false;
            if (r.kind == ScriptKind::event_trigger || r.kind == ScriptKind::event_run)
                known = world.mod_of && world.mod_of(r.name.c_str(), mod, workshop);
            else if (world.object_mod_of)
                known = world.object_mod_of(r.kind == ScriptKind::scripted_trigger ? "scripted_trigger" : "on_action",
                                            r.name.c_str(), mod, workshop);
            if (world.mod_of || world.object_mod_of)
                owner = known ? "  " + mod + (workshop.empty() ? std::string() : " [" + workshop + "]") : "  (mod not known)";
        }
        std::snprintf(line, sizeof line, "  %2zu. %-16s %-40s %9.2f ms/day sampled%s", i + 1, kind_word(r.kind),
                      r.name.c_str(), per_day(r.ticks), owner.c_str());
        emit(line);
    }
}

void start_window(std::int64_t epoch, std::int32_t day) {
    baseline = current();
    take_sample_base();
    window_epoch = epoch;
    window_first = day;
    window_tsc = __rdtsc();
    QueryPerformanceCounter(&window_qpc);
}

void write_report(std::int32_t last_day) {
    if (!world.sink) rotate_dll_file(L"stellaris_mt_script.log", L"stellaris_mt_script.previous.log", script_log_limit);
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
            // Read through the same guard as the sampled rows: the name only where its memory is readable.
            const std::string id = marked_name(r.key, ScriptKind::event_trigger);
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
    write_sampled(days);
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
    return matches(w.event_trigger) && matches(w.event_run) && w.trigger_name_offset == 0x20 && w.run_name_offset == -0x58 &&
           w.scripted_trigger_name_offset == 0x50 && w.on_action_name_offset == 0x20;
}

bool watch_scripted_trigger_entry(const void* trigger, void* scope) {
    ScriptMarkScope mark(trigger, ScriptKind::scripted_trigger);
    return original_watch_scripted_trigger(trigger, scope);
}

bool watch_on_action_entry(void* unused, void* on_action, void* scope, std::uint32_t mode, void* extra) {
    ScriptMarkScope mark(on_action, ScriptKind::on_action);
    return original_watch_on_action(unused, on_action, scope, mode, extra);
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

// The 30-day activity summary (feature_activity.hpp): the watch's own totals.
namespace smt {
namespace {
void read_script_watch_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    const ScriptWatchTotals t = script_watch_totals();
    out[0] = t.trigger_runs;
    out[1] = t.run_runs;
    out[2] = t.reports;
    out[3] = t.overflow_runs;
}
ActivityCounter script_watch_activity{"script_watch", Feature2::script_watch,
                                      {{activity_work, "trigger checks timed"}, {activity_work, "event runs timed"},
                                       {activity_work, "reports written"},
                                       {activity_declined, "runs not named (every table slot taken)"}},
                                      &read_script_watch_activity};
}
}
