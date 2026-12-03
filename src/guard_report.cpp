#include "guard_report.hpp"
#include <cstdio>

namespace smt {
bool GuardReport::tick(std::int32_t day, const GuardTotals& now, char* line, std::size_t size) noexcept {
    if (day < 0) return false;
    if (start_ < 0 || day < start_) {
        start_ = day;
        base_ = now;
        return false;
    }
    if (day - start_ < window_days) return false;
    const auto d = [](std::uint64_t a, std::uint64_t b) { return static_cast<unsigned long long>(a >= b ? a - b : 0); };
    std::snprintf(line, size,
                  "race guards: %d days to day %d; trigger instances: %llu calls under the lock (%llu waited, %llu timed "
                  "out); modifier links: %llu passes, %llu links, %llu cleared; id set end markers: %llu repaired",
                  day - start_, day, d(now.instance_calls, base_.instance_calls),
                  d(now.instance_contended, base_.instance_contended), d(now.instance_timeouts, base_.instance_timeouts),
                  d(now.link_passes, base_.link_passes), d(now.links, base_.links), d(now.links_skipped, base_.links_skipped),
                  d(now.end_markers, base_.end_markers));
    start_ = day;
    base_ = now;
    return true;
}

void guard_installed_line(bool instance_lock, bool modifier_links, bool map_end, char* line, std::size_t size) noexcept {
    std::snprintf(line, size, "race guards: installed: trigger instance lock %s, modifier links %s, id set end markers %s",
                  instance_lock ? "on" : "off", modifier_links ? "on" : "off", map_end ? "on" : "off");
}
}
