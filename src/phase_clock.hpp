#pragma once
#include <cstddef>
#include <cstdint>

// Feature phase_clock (Feature2 bit 48): the per-subsystem clock. Where the main thread's time goes, per game day and
// per phase of the engine's day, at a cost the clock measures itself.
//
// The phases are the build adapter's phase map (BuildAdapter::phase_map): a name, a subsystem and the routine that
// is the phase. A span times one call of a phase routine on the main thread (the thread that first enters `tick`).
// It enters through a thunk that loads its PhaseSlot and jumps to the relay (phase_relay.S), which opens the span,
// calls the routine with the caller's registers and stack arguments, and closes it. The thunk sits either at the
// routine's entry (the detour library) or at each call site (the site's `call rel32` redirected to the thunk). A
// detour that already owns a phase's routine opens the span itself with PhaseSpan.
//
// Accounting: at every span event the time since the previous event goes to the phase on top of the main thread's
// span stack, or "outside" with no span open; the event's own bookkeeping goes to the clock. Every phase therefore
// gets its exclusive time, and a day's phases, outside time and clock time add up to its wall time exactly. Time
// with `tick` anywhere on the stack is the tick (its inclusive time). A day closes when the game day
// changes at an entry of `tick`; its CPU time is the main thread's cycles over the day (QueryThreadCycleTime, once
// a day), and its waiting is wall minus CPU. A day over 10 s of wall time (paused, loading) gets no row.
//
// The counter is the processor's timestamp counter, converted against QueryPerformanceCounter when rows are written.
// Closed days go into a ring; every phase_clock_flush_days days the main thread appends them to the CSV
// (`stellaris_mt_clock.csv`, format in tools/subsystem_clock.py) and writes one log line per 30 days. That write is
// booked to the clock's own cost, and it needs no other thread or feature (profile-only runs have neither).
namespace smt {
// What a span's thunk hands the relay: the routine to call (at offset 0, read by phase_relay.S) and its phase.
struct PhaseSlot { const void* target = nullptr; std::uint32_t phase = 0; std::uint32_t reserved = 0; };

using ClockDayReader = std::int32_t (*)() noexcept;  // the game day (engine_day); -1 without a game
using ClockLineSink = void (*)(const char* line) noexcept;
// The CSV's lines, without line ends: `replace` starts the file anew (the first line), else the line is appended.
using ClockFileSink = void (*)(const char* line, bool replace) noexcept;

constexpr std::size_t phase_clock_max_phases = 64;
constexpr std::size_t phase_thunk_size = 24;
constexpr std::uint32_t phase_clock_window_days = 30;
constexpr std::uint32_t phase_clock_flush_days = 5;

// Arms the clock with the phase map's names and subsystems (kept by pointer), the index of `tick`, the game-day
// reader, where the CSV goes (its header is written now, replacing an older file) and where the 30-day lines go. False on
// a bad map (a name the CSV cannot carry: one with = ; or a comma, or outside, total, cpu, wait, clock or day, which
// are its own columns) or file.
bool configure_phase_clock(const char* const* names, const char* const* subsystems, std::size_t count, std::size_t tick,
                           ClockDayReader day, ClockFileSink file, ClockLineSink log) noexcept;
std::size_t phase_count() noexcept;
// The index of the phase called `name`; phase_count() when there is none.
std::size_t phase_index(const char* name) noexcept;
// A phase is armed once at least one of its spans is installed; an unarmed phase writes empty cells.
void mark_phase_armed(std::size_t phase) noexcept;
// Writes the 24-byte thunk for `slot` at `at` (mov r11, slot; jmp the relay), in memory the caller makes executable.
void write_phase_thunk(unsigned char* at, const PhaseSlot* slot) noexcept;
// Writes the rows of the days closed since the last write, and a line per 30 days. The main thread does it on its
// own; call it there (or with the clock idle) to write the rest, at shutdown or in a test.
void phase_clock_flush() noexcept;

void phase_enter_index(std::uint32_t phase) noexcept;
void phase_leave_index(std::uint32_t phase) noexcept;
// A span for a detour that already owns a phase's routine (save_split's writer and the like). An unknown index is
// ignored.
class PhaseSpan {
public:
    explicit PhaseSpan(std::size_t phase) noexcept : phase_(static_cast<std::uint32_t>(phase)) { phase_enter_index(phase_); }
    ~PhaseSpan() { phase_leave_index(phase_); }
    PhaseSpan(const PhaseSpan&) = delete;
    PhaseSpan& operator=(const PhaseSpan&) = delete;
private:
    std::uint32_t phase_;
};

// The last closed day, in timestamp ticks (tests and diagnostics).
struct PhaseDay {
    std::int32_t day = -1;
    std::uint64_t total = 0, cpu = 0, tick = 0, clock = 0, outside = 0;
    const std::uint64_t* ticks = nullptr;  // per phase, exclusive
    const std::uint32_t* calls = nullptr;
};
bool phase_clock_last_day(PhaseDay& out) noexcept;
// Timestamp ticks per microsecond, measured since configure_phase_clock.
double phase_clock_ticks_per_us() noexcept;
}

extern "C" void smt_phase_relay();
extern "C" void smt_phase_enter(const smt::PhaseSlot* slot) noexcept;
extern "C" void smt_phase_leave(const smt::PhaseSlot* slot) noexcept;
