// Feature phase_clock: the span core and its relay, on stand-in routines with known costs. Usage:
//     phase_clock_test <existing folder>
// It writes stellaris_mt_clock.csv and clock_lines.txt in its phase_clock_test_files folder; tests/test_subsystem_clock.py
// reads them back.
//
// 1. The relay forwards ten arguments (integer and floating, six on the stack) and both kinds of result, and an
//    exception thrown by a spanned routine unwinds through it to the caller.
// 2. Forty game days: `tick` (through a thunk, as a redirected call site) runs 0.5 ms itself and calls `tick/day`
//    (through its entry, the detour library), 1 ms itself, which calls `day/work` (a site thunk), 2 ms. Outside the
//    tick, `frame/idler` runs 0.7 ms, untimed code 0.3 ms, and the thread sleeps 3 ms. Every closed day must give each
//    phase its own time, the tick its inclusive time, and add up: phases + outside + clock = wall exactly, and wall
//    minus the measured sleep = the thread's CPU within 5%.
// 3. A phase with no armed span writes empty cells; the CSV and one 30-day line are written.
// 4. The cost: a span through the relay, bookkeeping included, times a late-game day's spans (7,600) is under
//    0.5% of a 300 ms day.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <timeapi.h>
#include "MinHook.h"
#include "phase_clock.hpp"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

static void check(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); }
}

namespace {
LARGE_INTEGER frequency{};
double now_ms() { LARGE_INTEGER t{}; QueryPerformanceCounter(&t); return 1000.0 * t.QuadPart / frequency.QuadPart; }
volatile std::uint64_t sink = 0;
__attribute__((noinline)) void burn(double ms) {
    const double until = now_ms() + ms;
    std::uint64_t x = sink;
    while (now_ms() < until) for (int i = 0; i < 200; ++i) x = x * 6364136223846793005ull + 1;
    sink = x;
}

std::int32_t fake_day = -1;
std::string lines;
void keep_line(const char* line) noexcept { lines += line; lines += '\n'; }
std::int32_t read_fake_day() noexcept { return fake_day; }
std::string csv_file;
void keep_csv(const char* line, bool replace) noexcept {
    FILE* out = std::fopen(csv_file.c_str(), replace ? "wb" : "ab");
    if (!out) return;
    std::fprintf(out, "%s\r\n", line);
    std::fclose(out);
}

smt::PhaseSlot slots[5];
unsigned char* thunks = nullptr;
template<class F> F thunk_of(int i) { return reinterpret_cast<F>(thunks + i * smt::phase_thunk_size); }

using Work = double (*)(int, int, int, int, double, int, double, int, int, double);
__attribute__((noinline)) double work(int a, int b, int c, int d, double e, int f, double g, int h, int i, double j) {
    burn(2.0);
    return a + 2.0 * b + 3.0 * c + 4.0 * d + 5.5 * e + 6.0 * f + 7.25 * g + 8.0 * h + 9.0 * i + 10.5 * j;
}
using Day = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
Day original_day = nullptr;
double last_work = 0;
__attribute__((noinline)) std::uint64_t day_routine(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d,
                                                    std::uint64_t e, std::uint64_t f) {
    burn(1.0);
    last_work = thunk_of<Work>(2)(1, 2, 3, 4, 0.5, 6, 0.25, 8, 9, 0.125);
    return a ^ (b << 1) ^ (c << 2) ^ (d << 3) ^ (e << 4) ^ (f << 5);
}
std::uint64_t day_result = 0;
__attribute__((noinline)) void tick_routine() {
    burn(0.5);
    day_result = reinterpret_cast<Day>(&day_routine)(11, 22, 33, 44, 55, 66);
}
__attribute__((noinline)) double frame_routine(double scale) { burn(0.7); return scale * 3.0; }
__attribute__((noinline)) int thrower(int value) { if (value) throw std::runtime_error("through the relay"); return 0; }
__attribute__((noinline)) int empty_target(int value) { return value + 1; }
}

int main(int argc, char** argv) {
    check(argc == 2, "usage: phase_clock_test <existing folder>");
    QueryPerformanceFrequency(&frequency);
    timeBeginPeriod(1);
    // The files go in a folder of their own inside the given one (the build folder in the suite).
    const std::string folder = std::string(argv[1]) + "\\phase_clock_test_files";
    CreateDirectoryA(folder.c_str(), nullptr);  // it may exist already
    csv_file = folder + "\\stellaris_mt_clock.csv";
    const char* names[] = {"tick", "tick/day", "day/work", "frame/idler", "never"};
    const char* subsystems[] = {"game state and tick", "game state and tick", "countries and diplomacy", "GUI and render",
                                "texture loads"};
    check(!smt::configure_phase_clock(names, subsystems, 5, 5, &read_fake_day, &keep_csv, &keep_line),
          "a tick index outside the map is refused");
    const char* bad[] = {"tick", "a=b", "day/work", "frame/idler", "never"};
    const char* reserved[] = {"tick", "tick/day", "day/work", "outside", "never"};
    check(!smt::configure_phase_clock(reserved, subsystems, 5, 0, &read_fake_day, &keep_csv, &keep_line),
          "a phase named like one of the CSV's own columns is refused");
    check(!smt::configure_phase_clock(bad, subsystems, 5, 0, &read_fake_day, &keep_csv, &keep_line),
          "a phase name the CSV cannot carry is refused");
    check(smt::configure_phase_clock(names, subsystems, 5, 0, &read_fake_day, &keep_csv, &keep_line),
          "the clock arms");
    check(smt::phase_index("day/work") == 2 && smt::phase_index("nothing") == smt::phase_count(), "phases by name");

    thunks = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(thunks, "thunk page");
    slots[0] = {reinterpret_cast<const void*>(&tick_routine), 0, 0};
    slots[2] = {reinterpret_cast<const void*>(&work), 2, 0};
    slots[3] = {reinterpret_cast<const void*>(&frame_routine), 3, 0};
    slots[4] = {reinterpret_cast<const void*>(&thrower), 1, 0};
    for (int i = 0; i < 5; ++i) smt::write_phase_thunk(thunks + i * smt::phase_thunk_size, &slots[i]);
    DWORD old = 0;
    check(VirtualProtect(thunks, 0x1000, PAGE_EXECUTE_READ, &old), "thunks executable");
    // tick/day through its entry: the detour library's jump goes to the thunk, the slot calls the trampoline.
    check(MH_Initialize() == MH_OK &&
          MH_CreateHook(reinterpret_cast<void*>(&day_routine), thunks + 1 * smt::phase_thunk_size,
                        reinterpret_cast<void**>(&original_day)) == MH_OK, "entry detour");
    slots[1] = {reinterpret_cast<const void*>(original_day), 1, 0};
    check(MH_EnableHook(reinterpret_cast<void*>(&day_routine)) == MH_OK, "entry detour enabled");
    for (int p = 0; p < 4; ++p) smt::mark_phase_armed(static_cast<std::size_t>(p));

    // 1. Forwarding, before the clock has a main thread (spans off): results equal the plain calls.
    const double direct = work(1, 2, 3, 4, 0.5, 6, 0.25, 8, 9, 0.125);
    check(thunk_of<Work>(2)(1, 2, 3, 4, 0.5, 6, 0.25, 8, 9, 0.125) == direct, "ten arguments, six on the stack, through the relay");
    check(thunk_of<double (*)(double)>(3)(1.5) == 4.5, "a floating result through the relay");
    fake_day = 999;
    thunk_of<void (*)()>(0)();
    check(day_result == (11ull ^ (22ull << 1) ^ (33ull << 2) ^ (44ull << 3) ^ (55ull << 4) ^ (66ull << 5)) && last_work == direct,
          "through the entry detour and a nested site");
    {
        // An exception from a spanned routine, inside an open span, unwinds through the relay.
        bool caught = false;
        smt::PhaseSpan outer{smt::phase_index("tick")};
        try { thunk_of<int (*)(int)>(4)(1); } catch (const std::runtime_error&) { caught = true; }
        check(caught, "an exception unwinds through the relay to the caller");
    }

    // 2. Forty days.
    double slept = 0;
    for (int d = 0; d < 40; ++d) {
        fake_day = 1000 + d;
        thunk_of<void (*)()>(0)();
        thunk_of<double (*)(double)>(3)(1.0);
        burn(0.3);
        const double s0 = now_ms();
        Sleep(3);
        slept = now_ms() - s0;
    }
    fake_day = 1040;
    thunk_of<void (*)()>(0)();  // closes day 1039
    smt::PhaseDay day;
    check(smt::phase_clock_last_day(day) && day.day == 1039, "day 1039 closed at the first tick of day 1040");
    const double per_ms = smt::phase_clock_ticks_per_us() * 1000.0;
    const auto ms = [&](std::uint64_t t) { return static_cast<double>(t) / per_ms; };
    std::uint64_t phases = 0;
    for (int p = 0; p < 5; ++p) phases += day.ticks[p];
    check(phases + day.outside + day.clock == day.total, "the day adds up: phases + outside + clock = wall, exactly");
    std::printf("day 1039: wall %.3f ms, cpu %.3f, tick %.3f (tick %.3f, day %.3f, work %.3f), frame %.3f, outside %.3f, clock %.4f, slept %.3f\n",
                ms(day.total), ms(day.cpu), ms(day.tick), ms(day.ticks[0]), ms(day.ticks[1]), ms(day.ticks[2]), ms(day.ticks[3]),
                ms(day.outside), ms(day.clock), slept);
    const auto close_to = [](double got, double want) { return std::fabs(got - want) <= 0.15 * want + 0.05; };
    check(close_to(ms(day.ticks[0]), 0.5) && close_to(ms(day.ticks[1]), 1.0) && close_to(ms(day.ticks[2]), 2.0) && close_to(ms(day.ticks[3]), 0.7),
          "each phase gets its own (exclusive) time");
    check(close_to(ms(day.tick), 3.5), "the tick's inclusive time");
    check(day.ticks[4] == 0 && day.calls[4] == 0, "a phase that never ran has nothing");
    check(day.calls[0] == 1 && day.calls[1] == 1 && day.calls[2] == 1 && day.calls[3] == 1, "one call of each phase a day");
    // Wall minus the sleep is the thread's CPU, unless the system took the CPU away during the day (then wall is
    // longer). A busy machine can do that on any day, so up to three more days are tried at the end; a wrong reading
    // misses on every day.
    const auto cpu_matches = [&](const smt::PhaseDay& d, double sleep) {
        return std::fabs(ms(d.cpu) - (ms(d.total) - sleep)) <= 0.05 * ms(d.cpu);
    };
    bool cpu_ok = cpu_matches(day, slept);

    // 3. The files.
    smt::phase_clock_flush();
    // Day 999 (the forwarding checks) is the first closed day.
    check(lines.find("clock days 999-1028 (30): wall ") == 0 && lines.find('\n') == lines.size() - 1,
          "one 30-day line after 30 days");
    FILE* out = std::fopen((folder + "\\clock_lines.txt").c_str(), "wb");
    check(out != nullptr, "clock_lines.txt");
    std::fputs(lines.c_str(), out);
    std::fclose(out);

    // 4. The cost of one span through the relay, bookkeeping included.
    fake_day = 1040;
    smt::PhaseSpan hold{0};  // inside the tick, on the main thread, as in the game
    const int calls = 200000;
    int x = 0;
    double t0 = now_ms();
    for (int i = 0; i < calls; ++i) x = empty_target(x);
    const double plain = now_ms() - t0;
    slots[4] = {reinterpret_cast<const void*>(&empty_target), 2, 0};
    const auto through = thunk_of<int (*)(int)>(4);
    t0 = now_ms();
    for (int i = 0; i < calls; ++i) x = through(x);
    const double spanned = now_ms() - t0;
    check(x == 2 * calls, "the cost loop ran every call");
    const double per_span_ns = (spanned - plain) * 1e6 / calls;
    const double per_day_ms = per_span_ns * 7600 / 1e6;
    std::printf("cost: %.1f ns per span; 7,600 spans a day = %.3f ms = %.3f%% of a 300 ms day\n", per_span_ns, per_day_ms,
                100 * per_day_ms / 300);
    check(per_day_ms < 1.5, "a late-game day's spans cost under 0.5% of a 300 ms day");

    // The CPU check's retries: days 1041 to 1043. With day 1040 that is four unwritten days, fewer than the five that
    // make the clock write its file again, so the files above stay as they are.
    for (int extra = 1; !cpu_ok && extra <= 3; ++extra) {
        fake_day = 1040 + extra;
        thunk_of<void (*)()>(0)();  // the day's tick (the first retry's also closes day 1040)
        thunk_of<double (*)(double)>(3)(1.0);
        burn(0.3);
        const double s0 = now_ms();
        Sleep(3);
        slept = now_ms() - s0;
        fake_day = 1041 + extra;
        thunk_of<void (*)()>(0)();  // closes this one
        smt::PhaseDay retry;
        check(smt::phase_clock_last_day(retry) && retry.day == 1040 + extra, "a retry day closed");
        cpu_ok = cpu_matches(retry, slept);
    }
    check(cpu_ok, "wall minus the sleep equals the thread's CPU within 5%");
    std::printf("phase_clock_test: passed\n");
    return 0;
}
