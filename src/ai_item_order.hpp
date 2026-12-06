#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Feature ai_item_order (second word, bit 8): the AI dispatcher's items start costliest first, and the AI phase is
// timed per item, against the engine's own order on control days.
//
// Once a tick the AI phase hands its list of country AIs to the dispatcher (build `dispatcher`), and with the defaults
// (the AI debug flag clear, the task threads on, one tick per turn) the dispatcher hands the list to its
// frame-smoothing runner: every thread, the main thread included, claims one item at a time from one shared counter in
// the list's order and calls the item's update (slot +0x40). The phase ends when the last item ends. In run M of the
// canon save it took 38 ms a game day, about 27 of it the main thread waiting while one worker finished a long item:
// one large empire's planning on its own weekday (research/Offload Framework.md, The AI dispatcher's long item). An item
// claimed late starts late, and everything waits for it.
//
// The hook on the dispatcher hands it a copy of the list with the same pointers in another order: each item's cost on
// the same weekday of an earlier week (the weekly planners plan one day in seven), costliest first, equal costs in the
// engine's order. The engine's own list is not touched; the AI phase walks it afterwards for the AIs' commands, in its
// order. tools/ai_item_order.py proves that the dispatcher, the runner and the runner's task body read the list only as
// data[i] for each i below the count and call only the item's update on it, and that the index the body records for
// each item is read only by the engine's log-line builder. So every item runs exactly once, on the same object, and only
// the order the threads start the items in changes. Which thread runs which item, and when, already varies from run to
// run with the threads' timing.
//
// The copy is handed over only on the runner's path; any other path (the debug flag, the task threads off, another tick
// rate), another thread, a multiplayer session, fewer than two items or more than ai_item_capacity keep the engine's
// list. One game day in ai_item_order_control_every keeps the engine's order and is timed the same way, so each 30-day
// line compares the phase with the engine's order and with the costliest first, and names the longest items.
//
// The items are timed by the country AI update window (ai_weight_cache.hpp), which the feature installs.
namespace smt {
constexpr std::int32_t ai_item_order_control_every = 4;  // one game day in this many keeps the engine's order
constexpr std::size_t ai_item_capacity = 512;            // items one dispatch orders; a longer list keeps the engine's
constexpr std::size_t ai_item_history = 2048;            // AIs whose costs are remembered (a power of two)
constexpr std::int32_t ai_item_memory_days = 28;         // a cost older than this predicts nothing
constexpr std::size_t ai_item_window_top = 3;            // the longest items each line names

// The order of `count` items with these predicted costs: costliest first, equal costs in the engine's order (a stable
// sort). `order[k]` is the engine's index of the k-th item handed over.
void ai_item_order_permutation(const std::uint64_t* predicted, std::int32_t count, std::int32_t* order) noexcept;
// True on a control day: a known game day (0 or later) that is a multiple of ai_item_order_control_every.
bool ai_item_order_control_day(std::int32_t day) noexcept;

// True when the dispatcher, the runner and the body hold their reviewed bytes and the three switches are known.
bool ai_item_order_routines_match(const unsigned char* base, const AiItemOrderLayout& layout) noexcept;

// The game day (engine_day; -1 without a game), and the multiplayer guard (parallel_work_allowed).
using AiItemDay = std::int32_t (*)() noexcept;
using AiItemAllowed = bool (*)() noexcept;
// Binds the feature to the running image. `country_offset`: the CCountryAI's country id (the weekly AI layout's
// ai_country_offset), read to name the longest items in the log. `main_thread` 0 takes the process's first thread.
void configure_ai_item_order(unsigned char* base, const AiItemOrderLayout& layout, AiItemDay day,
                             AiItemAllowed allowed, std::size_t country_offset, std::uint32_t main_thread = 0) noexcept;

// The dispatcher: (the list's pointers, their count).
using AiDispatch = void (*)(void** items, std::int32_t count);
extern AiDispatch original_ai_dispatch;
void ai_dispatch_entry(void** items, std::int32_t count);
// The update window's timing of one item (set_ai_update_timing): its QueryPerformanceCounter ticks. Any thread.
void ai_item_timed(void* ai, std::int64_t start, std::int64_t end) noexcept;

// One of the longest items of a window.
struct AiItemLong {
    std::uint32_t country = 0;  // the country id's index (its low 24 bits)
    std::int32_t day = -1;
    double ms = 0;
    bool ordered = false;       // on a day ordered costliest first
};
// A window: the AI phase per game day on each kind of day (0: the engine's order, 1: costliest first).
struct AiItemOrderWindow {
    std::uint32_t days[2]{};
    double dispatch_ms[2]{};    // the dispatcher's own time, a game day
    double items_ms[2]{};       // every item's time on every thread, a game day
    double longest_ms[2]{};     // the longest item of each dispatch, a game day
    double longest_start_ms[2]{};  // how long after the dispatcher began the longest item started, a game day
    AiItemLong top[ai_item_window_top];
    std::size_t shown = 0;
};
// The window since the last report (or start-up), without ending it.
AiItemOrderWindow ai_item_order_window() noexcept;
// Writes the window's line to the log and starts the next window. Nothing when no day was timed.
void ai_item_order_report() noexcept;
const char* ai_item_order_line() noexcept;
// For tests, on the main thread: the cost the hook predicts for this AI on this day (microseconds; 0 when unknown).
std::uint64_t ai_item_order_predicted(const void* ai, std::int32_t day) noexcept;
// For tests: forget every cost, day and window.
void reset_ai_item_order_for_tests() noexcept;
}
