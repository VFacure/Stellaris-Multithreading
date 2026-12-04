#include "feature_activity.hpp"
#include "feature_names.hpp"
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace smt {
namespace {
bool any(FeatureSet set) noexcept { return static_cast<bool>(set); }

// True when some registered counter covers `bit`.
bool has_counter(FeatureSet bit) noexcept {
    for (const ActivityCounter* c = activity_registry.load(std::memory_order_acquire); c; c = c->next())
        if (any(c->feature() & bit)) return true;
    return false;
}

// Appends the names of the active features with no counter to `line` from `at`; returns how many there were.
std::size_t append_uncounted(FeatureSet active, char* line, std::size_t size, std::size_t& at) noexcept {
    std::size_t count = 0;
    for (const FeatureName& f : feature_names) {
        if (!any(active & f.bit) || has_counter(f.bit)) continue;
        if (at < size) {
            const int n = std::snprintf(line + at, size - at, "%s%.*s", count ? ", " : "", static_cast<int>(f.name.size()),
                                        f.name.data());
            if (n > 0) at += static_cast<std::size_t>(n);
        }
        ++count;
    }
    return count;
}

// Appends to `line` at `at`; a line that no longer fits is cut, and later appends are dropped.
[[gnu::format(printf, 4, 5)]] void put(char* line, std::size_t size, std::size_t& at, const char* format, ...) noexcept {
    if (at >= size) return;
    va_list args;
    va_start(args, format);
    const int n = std::vsnprintf(line + at, size - at, format, args);
    va_end(args);
    if (n > 0) at += static_cast<std::size_t>(n);
}
}

const void* jump_destination(const void* code) noexcept {
    const auto* at = static_cast<const unsigned char*>(code);
    for (int hop = 0; at && hop < 4; ++hop) {
        if (at[0] == 0xeb) {
            at += 2 + static_cast<std::int8_t>(at[1]);
        } else if (at[0] == 0xe9) {
            std::int32_t rel;
            std::memcpy(&rel, at + 1, sizeof rel);
            at += 5 + rel;
        } else if (at[0] == 0xff && at[1] == 0x25) {
            std::int32_t disp;
            std::memcpy(&disp, at + 2, sizeof disp);
            const unsigned char* target;
            std::memcpy(&target, at + 6 + disp, sizeof target);
            at = target;
        } else {
            break;
        }
    }
    return at;
}

void ActivityCounter::totals(std::uint64_t (&out)[activity_slots]) const noexcept {
    for (auto& value : out) value = 0;
    for (const Shard& shard : shards_)
        for (std::size_t s = 0; s < activity_slots; ++s) out[s] += shard.value[s].load(std::memory_order_relaxed);
    if (read_) {
        std::uint64_t read[activity_slots]{};
        read_(read);
        for (std::size_t s = 0; s < activity_slots; ++s) out[s] += read[s];
    }
    for (const Watch& w : watches_) {
        const void* routine = w.routine.load(std::memory_order_acquire);
        if (!routine) continue;
        out[w.slot] = jump_destination(routine) == w.detour.load(std::memory_order_relaxed) ? 1 : 0;
    }
}

bool ActivitySummary::counter_line(const ActivityCounter& counter, const std::uint64_t (&base)[activity_slots],
                                   const std::uint64_t (&now)[activity_slots], std::int32_t first_day,
                                   std::int32_t last_day, char* line, std::size_t size) noexcept {
    if (!size) return false;
    line[0] = 0;
    // A slot's value for the window: its change, or for a state slot its value now.
    std::uint64_t value[activity_slots]{};
    std::uint64_t work = 0, chances = 0;
    std::size_t declared = 0;
    for (std::size_t s = 0; s < activity_slots; ++s) {
        const ActivityKind kind = counter.slot(s).kind;
        if (kind == ActivityKind::unused) continue;
        ++declared;
        const bool state = kind == ActivityKind::in_place || kind == ActivityKind::missing;
        value[s] = state ? now[s] : (now[s] >= base[s] ? now[s] - base[s] : 0);
        if (!state) chances += value[s];
        if (kind == ActivityKind::work || kind == ActivityKind::in_place) {
            work += value[s];
        }
    }
    if (!declared) return false;
    const auto label = [&](std::size_t s) { return counter.slot(s).label ? counter.slot(s).label : "count"; };
    std::size_t at = 0;
    put(line, size, at, "activity %s days %d-%d (%d): %s", counter.name(), first_day, last_day - 1, last_day - first_day,
        work ? "" : "NO WORK: ");
    bool first = true, written = false;
    for (std::size_t s = 0; s < activity_slots; ++s) {
        const ActivityKind kind = counter.slot(s).kind;
        if (kind != ActivityKind::work && kind != ActivityKind::in_place) continue;
        put(line, size, at, "%s%s %llu%s", first ? "" : ", ", label(s), static_cast<unsigned long long>(value[s]),
            kind == ActivityKind::in_place ? " now" : "");
        first = false;
        written = true;
    }
    first = true;
    for (std::size_t s = 0; s < activity_slots; ++s) {
        if (counter.slot(s).kind != ActivityKind::other) continue;
        put(line, size, at, "%s%s %llu", first ? (written ? "; other: " : "other: ") : ", ", label(s),
            static_cast<unsigned long long>(value[s]));
        first = false;
        written = true;
    }
    first = true;
    for (std::size_t s = 0; s < activity_slots; ++s) {
        const ActivityKind kind = counter.slot(s).kind;
        if (kind != ActivityKind::declined && kind != ActivityKind::missing) continue;
        put(line, size, at, "%s%s %llu", first ? (written ? "; declined: " : "declined: ") : ", ", label(s),
            static_cast<unsigned long long>(value[s]));
        if (kind == ActivityKind::missing) {
            put(line, size, at, " now");
        } else {
            const double share = chances ? 100.0 * static_cast<double>(value[s]) / static_cast<double>(chances) : 0.0;
            put(line, size, at, " (%.1f%%)", share);
        }
        first = false;
    }
    return true;
}

void ActivitySummary::start_line(FeatureSet active, char* line, std::size_t size) noexcept {
    if (!size) return;
    line[0] = 0;
    std::size_t active_count = 0, counted = 0;
    for (const FeatureName& f : feature_names) {
        if (!any(active & f.bit)) continue;
        ++active_count;
        counted += has_counter(f.bit);
    }
    std::size_t at = 0;
    put(line, size, at, "activity: a summary every %d game days for %zu active features, %zu with a counter",
        window_days, active_count, counted);
    if (counted < active_count) {
        put(line, size, at, "; no counter: ");
        append_uncounted(active, line, size, at);
    }
}

bool ActivitySummary::tick(std::int32_t day, FeatureSet active, ActivityLineSink write) noexcept {
    if (day < 0 || !write) return false;
    const bool restart = start_ < 0 || day < start_;
    if (!restart && day - start_ < window_days) return false;
    char line[600];
    for (ActivityCounter* c = activity_registry.load(std::memory_order_acquire); c; c = c->next()) {
        std::uint64_t now[activity_slots];
        c->totals(now);
        if (!restart && any(active & c->feature()) &&
            counter_line(*c, c->window_base, now, start_, day, line, sizeof line))
            write(line);
        for (std::size_t s = 0; s < activity_slots; ++s) c->window_base[s] = now[s];
    }
    if (!restart) {
        std::size_t at = 0;
        line[0] = 0;
        put(line, sizeof line, at, "activity: no counter: ");
        if (append_uncounted(active, line, sizeof line, at)) write(line);
    }
    start_ = day;
    return !restart;
}
}
