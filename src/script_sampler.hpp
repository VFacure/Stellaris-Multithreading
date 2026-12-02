#pragma once
#include "script_mark.hpp"
#include <cstdint>
#include <vector>

// The script watch's sampler: a background thread, created hidden and only while the script watch is on, that wakes
// every `period_us` microseconds and adds one tick to whatever the game's main thread is marked inside
// (script_mark.hpp), or to "none". The main thread is the thread that calls start_script_sampler: SMT_Initialize runs
// on it. It never touches the game: it reads one word the hooks write and keeps its own counts.
//
// The report (script_watch.cpp) takes a snapshot of the counts at each window and charges each object its ticks over
// the window's game days. A tick is one sample of the main thread, so ticks per day times the period is the main
// thread's time per day inside that object, innermost first. Statistical: an object that runs for less than a period
// at a time is seen in proportion to its share, not every time.
namespace smt {
struct ScriptTicks { std::uint64_t word; std::uint64_t ticks; };
struct ScriptSample {
    std::vector<ScriptTicks> objects;  // every marked (object, kind) seen, with its ticks
    std::uint64_t none = 0;            // ticks with the main thread outside every marked object
    std::uint64_t total = 0;           // all ticks
    std::uint32_t period_us = 0;
};

// Starts the sampler thread on the calling thread's mark (the main thread). False when the thread or its timer cannot
// be made; the watch then reports events only, as before.
bool start_script_sampler(std::uint32_t period_us = 1000) noexcept;
// Stops it (the multiplayer latch): marking stops at once and the thread ends by itself; nothing waits for it. A
// stopped sampler is not started again. Safe to call when it never started.
void stop_script_sampler() noexcept;
// The counts so far (a copy).
ScriptSample script_sample_snapshot();

// For tests: the counts without a thread (ticks then come only from script_sampler_tick), the slot the sampler
// reads, and one manual tick.
bool script_sampler_counts_only() noexcept;
void script_sampler_watch(std::atomic<std::uint64_t>* slot) noexcept;
void script_sampler_tick() noexcept;
}
