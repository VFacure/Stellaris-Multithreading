#include "frame_day_batch.hpp"
#include "build_guard.hpp"
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace smt {
TickRunner original_tick_runner = nullptr;

namespace {
template<class T> T read(const unsigned char* at) noexcept { T v; std::memcpy(&v, at, sizeof v); return v; }

std::uint64_t qpc() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<std::uint64_t>(now.QuadPart);
}

// Written by configure_frame_day_batch before the hook is enabled; read-only afterwards.
FrameDayBatchLayout layout{};
TickBatchLayout ticks{};
FrameDayWorld world{};
FrameClock clock_now = &qpc;
std::uint64_t frequency = 0;
std::atomic<std::uint64_t> rounds{0}, frames{0};
// The tick runner is called from the idler frame only, on the main thread; a nested call (none is known) passes through.
thread_local bool inside = false;
// GUI pass counts: written by the hook on the main thread only.
FrameDayStats pass_stats{};
void (*pass_sink)(const char* line) = nullptr;

// Appends one line to stellaris_mt.log beside this DLL (the loader's log, closed by the time the game runs).
void append_to_log(const char* line) noexcept {
    HMODULE module = nullptr;
    wchar_t path[MAX_PATH];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&append_to_log), &module))
        return;
    const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return;
    wchar_t* name = path;
    for (DWORD i = 0; i < length; ++i)
        if (path[i] == L'\\' || path[i] == L'/') name = path + i + 1;
    static constexpr wchar_t file_name[] = L"stellaris_mt.log";
    if (static_cast<std::size_t>(name - path) + sizeof file_name / sizeof file_name[0] > MAX_PATH) return;
    std::memcpy(name, file_name, sizeof file_name);
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    char text[200];
    const int n = std::snprintf(text, sizeof text, "%s\r\n", line);
    DWORD written = 0;
    if (n > 0 && static_cast<std::size_t>(n) < sizeof text) WriteFile(file, text, static_cast<DWORD>(n), &written, nullptr);
    CloseHandle(file);
}

void report(const FrameDayWindow& window) noexcept {
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char when[24];
    std::snprintf(when, sizeof when, "%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    char line[192];
    if (!frame_day_format(window, when, line, sizeof line)) return;
    if (pass_sink) pass_sink(line); else append_to_log(line);
}

bool slot_holds(const unsigned char* base, std::uintptr_t vtable_rva, std::uint32_t slot, std::uintptr_t rva) noexcept {
    return read<std::uintptr_t>(base + vtable_rva + slot) == reinterpret_cast<std::uintptr_t>(base + rva);
}
}

bool frame_day_batch_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& l = build.frame_day_batch;
    const auto& t = build.tick_batch;
    const Routine* routines[] = {&l.tick_runner, &l.idler_frame, &l.per_frame, &l.after_run};
    for (const Routine* r : routines)
        if (!r->size || !r->sha256) return false;
    if (!t.check_tick.size || !t.game_state_global_rva || !t.turn_times_rva || !t.ticks_per_turn_rva || !t.speed_count ||
        !t.day_ticks || t.day_ticks > 10 || !l.idler_global_rva || !l.idler_vtable_rva || !l.session_offset ||
        !l.state_day_offset || !l.budget_ms || !l.frame_slot || !l.per_frame_slot || !l.after_run_slot ||
        l.frame_slot % 8 || l.per_frame_slot % 8 || l.after_run_slot % 8)
        return false;
    for (const Routine* r : routines)
        if (!expected_code(base + r->rva, r->size, r->sha256)) return false;
    return slot_holds(base, l.idler_vtable_rva, l.frame_slot, l.idler_frame.rva) &&
           slot_holds(base, l.idler_vtable_rva, l.per_frame_slot, l.per_frame.rva) &&
           slot_holds(base, l.idler_vtable_rva, l.after_run_slot, l.after_run.rva);
}

FrameDayWorld frame_day_world(unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& t = build.tick_batch;
    const auto& l = build.frame_day_batch;
    return {reinterpret_cast<unsigned char* const*>(base + t.game_state_global_rva),
            reinterpret_cast<const float*>(base + t.turn_times_rva),
            reinterpret_cast<const std::int32_t*>(base + t.ticks_per_turn_rva),
            reinterpret_cast<void* const*>(base + l.idler_global_rva),
            reinterpret_cast<std::uintptr_t>(base + l.idler_vtable_rva),
            reinterpret_cast<FrameCheckTick>(base + t.check_tick.rva)};
}

void configure_frame_day_batch(const BuildAdapter& build, const FrameDayWorld& w, FrameClock clock,
                               std::uint64_t clock_frequency) noexcept {
    layout = build.frame_day_batch;
    ticks = build.tick_batch;
    world = w;
    clock_now = clock ? clock : &qpc;
    if (clock_frequency) {
        frequency = clock_frequency;
    } else {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        frequency = static_cast<std::uint64_t>(f.QuadPart);
    }
    rounds = 0;
    frames = 0;
    pass_stats = FrameDayStats{};
}

bool frame_day_continues(float turn_time, bool multiplayer, std::int32_t per_turn, bool progressed, std::int32_t tick,
                         std::int32_t day_ticks, std::uint64_t elapsed_ms, std::uint32_t budget_ms) noexcept {
    if (multiplayer || per_turn != 1 || turn_time != 0.0f) return false;  // only the fastest speed, in single player
    if (!progressed) return false;                                         // paused, stopped, or nothing queued
    if (tick <= 0 || tick >= day_ticks) return false;                      // at the day boundary (or a tick it cannot read)
    return elapsed_ms < budget_ms;                                         // a slow day keeps the GUI's pace
}

void tick_runner_entry(void* session) {
    if (inside) { original_tick_runner(session); return; }
    struct Inside { Inside() { inside = true; } ~Inside() { inside = false; } } guard;
    const std::uint64_t start = clock_now();
    const unsigned char* state = *world.game_state;
    const std::int32_t first_tick = state ? read<std::int32_t>(state + ticks.state_tick_offset) : -1;
    const std::int32_t first_day = state ? read<std::int32_t>(state + layout.state_day_offset) : -1;
    original_tick_runner(session);

    // Only the in-game idler whose frame this is: its global, its vtable and its session.
    auto* idler = static_cast<unsigned char*>(*world.in_game_idler);
    if (!state || !idler || read<std::uintptr_t>(idler) != world.idler_vtable ||
        read<void*>(idler + layout.session_offset) != session)
        return;
    const auto vtable = reinterpret_cast<const unsigned char*>(world.idler_vtable);
    const auto after_run = read<IdlerCall>(vtable + layout.after_run_slot);
    std::int32_t tick = first_tick, day = first_day;
    std::uint32_t added = 0;
    bool budget_stop = false;
    const unsigned char* const frame_state = state;
    for (std::uint32_t round = 0; round < ticks.day_ticks; ++round) {
        state = *world.game_state;
        if (state != frame_state) break;                                   // another game state (a load, the menu)
        const std::int32_t now_tick = read<std::int32_t>(state + ticks.state_tick_offset);
        const std::int32_t now_day = read<std::int32_t>(state + layout.state_day_offset);
        const bool progressed = now_tick != tick || now_day != day;
        tick = now_tick;
        day = now_day;
        const std::int32_t speed = read<std::int32_t>(idler + ticks.idler_speed_offset);
        if (speed < 0 || static_cast<std::uint32_t>(speed) >= ticks.speed_count) break;
        const std::uint64_t elapsed_ms = frequency ? (clock_now() - start) * 1000 / frequency : 0;
        const float turn_time = world.turn_times[speed];
        const bool multiplayer = idler[ticks.idler_multiplayer_offset] != 0;
        const auto day_ticks = static_cast<std::int32_t>(ticks.day_ticks);
        if (!frame_day_continues(turn_time, multiplayer, *world.ticks_per_turn, progressed, tick, day_ticks, elapsed_ms,
                                 layout.budget_ms)) {
            // Stopped on the budget: every other condition would have run another round.
            budget_stop = frame_day_continues(turn_time, multiplayer, *world.ticks_per_turn, progressed, tick, day_ticks, 0,
                                              layout.budget_ms);
            break;
        }
        // What the next frame would run first, in its order: slot +0x118 after the batch, CheckTick (inside the GUI
        // pass, here with no frame time), then the tick runner.
        after_run(idler);
        world.check_tick(idler, 0.0f);
        original_tick_runner(session);
        ++added;
    }
    if (added) {
        rounds.fetch_add(added, std::memory_order_relaxed);
        frames.fetch_add(1, std::memory_order_relaxed);
    }
    // This frame goes on to its GUI pass: count it against the day it ends on.
    const unsigned char* const end_state = *world.game_state;
    if (end_state == frame_state) day = read<std::int32_t>(end_state + layout.state_day_offset);
    FrameDayWindow closed;
    if (frame_day_record(pass_stats, day, added, budget_stop, frame_day_window_days, closed)) report(closed);
}

bool frame_day_record(FrameDayStats& s, std::int32_t day, std::uint32_t added, bool budget_stop, std::int32_t window_days,
                      FrameDayWindow& closed) noexcept {
    bool done = false;
    if (s.window_start < 0 || day < s.current_day || day > s.current_day + 2) {
        s = FrameDayStats{};                                               // the first pass, or a load: a new window
        s.window_start = s.current_day = day;
    } else if (day != s.current_day) {
        if (s.passes_today > s.max_per_day) s.max_per_day = s.passes_today;
        if (day - s.window_start >= window_days) {
            closed.first_day = s.window_start;
            closed.last_day = day - 1;
            closed.days = day - s.window_start;
            closed.passes = s.passes;
            closed.rounds = s.rounds;
            closed.budget_stops = s.budget_stops;
            closed.max_per_day = s.max_per_day;
            done = true;
            s.window_start = day;
            s.passes = s.rounds = s.budget_stops = 0;
            s.max_per_day = 0;
        }
        s.passes_today = 0;
        s.current_day = day;
    }
    ++s.passes_today;
    ++s.passes;
    s.rounds += added;
    s.budget_stops += budget_stop ? 1 : 0;
    return done;
}

int frame_day_format(const FrameDayWindow& w, const char* local_time, char* out, std::size_t size) noexcept {
    if (w.days <= 0 || !out || !size) return 0;
    const double per_day = static_cast<double>(w.passes) / w.days;
    const int n = std::snprintf(out, size, "frame_day_batch %s days %d-%d (%d): GUI passes %.2f/day, max %u/day, rounds %llu, "
                                "budget stops %llu", local_time ? local_time : "-", w.first_day, w.last_day, w.days, per_day,
                                w.max_per_day, static_cast<unsigned long long>(w.rounds),
                                static_cast<unsigned long long>(w.budget_stops));
    return n > 0 && static_cast<std::size_t>(n) < size ? n : 0;
}

void set_frame_day_sink(void (*sink)(const char* line)) noexcept { pass_sink = sink; }
FrameDayStats frame_day_stats() noexcept { return pass_stats; }

std::uint64_t frame_day_rounds() noexcept { return rounds.load(std::memory_order_relaxed); }
std::uint64_t frame_day_frames() noexcept { return frames.load(std::memory_order_relaxed); }
}
