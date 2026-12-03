#pragma once
#include <cstddef>
#include <cstdint>

// The engine race guards' report: one line in stellaris_mt.log when they are installed, then one every 30 game days
// with what they did, so an in-game run shows they were active. The guards: the trigger instance lock
// (instance_lock.hpp), the modifier links (modifier_links.hpp) and, when on, map_end_guard (map_end_guard.hpp).
//
// The line every 30 days:
//   race guards: <days> days to day <day>; trigger instances: <calls> calls under the lock (<contended> waited,
//   <timeouts> timed out); modifier links: <passes> passes, <links> links, <skipped> cleared; id set end markers:
//   <repairs> repaired
// Counts are for the window; a timeout or a cleared link is worth a look, the rest only shows the guard ran.
namespace smt {
struct GuardTotals {
    std::uint64_t instance_calls, instance_contended, instance_timeouts;
    std::uint64_t link_passes, links, links_skipped;
    std::uint64_t end_markers;
};

class GuardReport {
public:
    static constexpr std::int32_t window_days = 30;
    // `day` is the game's day (engine_day; -1 without a game). True, with `line` written, when a window of 30 days
    // closed. A day below the window's start (another game, or a load) starts a new window.
    bool tick(std::int32_t day, const GuardTotals& now, char* line, std::size_t size) noexcept;

private:
    std::int32_t start_ = -1;
    GuardTotals base_{};
};

// The line written once when the guards are installed.
void guard_installed_line(bool instance_lock, bool modifier_links, bool map_end, char* line, std::size_t size) noexcept;
}
