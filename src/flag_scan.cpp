#include "flag_scan.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <atomic>
#include <cstring>
#include <emmintrin.h>

namespace smt {
HasFlag original_has_flag = nullptr;

namespace {
// Written by configure_flag_scan before the hooks are enabled; read-only afterwards.
FlagScanLayout scan;
// The hook runs on many threads at once. A counter every thread wrote on each call would cost more than the scan
// saves, so each thread counts for itself and adds to the shared total once per `batch` calls.
constexpr std::uint32_t batch = 4096;
enum Counter : std::size_t { answered, dynamic, counters };
std::atomic<std::uint64_t> totals[counters];
thread_local std::uint32_t pending[counters];

void tally(Counter counter) noexcept {
    if (++pending[counter] == batch) {
        pending[counter] = 0;
        totals[counter].fetch_add(batch, std::memory_order_relaxed);
    }
}

template <class Value> Value read(const unsigned char* at) noexcept {
    Value value;
    std::memcpy(&value, at, sizeof value);
    return value;
}

__m128i load(const void* at) noexcept { return _mm_loadu_si128(static_cast<const __m128i*>(at)); }
}

bool flag_ids_contain(const std::uint16_t* ids, std::int32_t count, std::uint16_t id) noexcept {
    std::int32_t i = 0;
    const __m128i wanted = _mm_set1_epi16(static_cast<short>(id));
    for (; i + 8 <= count; i += 8)
        if (_mm_movemask_epi8(_mm_cmpeq_epi16(load(ids + i), wanted))) return true;
    for (; i < count; ++i)
        if (ids[i] == id) return true;
    return false;
}

bool flag_simd_routine_matches(const unsigned char* base, const BuildAdapter& build) noexcept {
    const Routine& routine = build.flag_scan.has_flag;
    return routine.size && expected_code(base + routine.rva, routine.size, routine.sha256);
}

void configure_flag_scan(const FlagScanLayout& layout) noexcept { scan = layout; }

bool has_flag_entry(const void* trigger, void* scope) {
    const auto* object = static_cast<const unsigned char*>(trigger);
    if (read<std::uint64_t>(object + scan.trigger_dynamic) != 0) {
        tally(dynamic);
        return original_has_flag(trigger, scope);
    }
    const auto id = read<std::uint16_t>(object + scan.trigger_flag);
    // The trigger's own virtual that returns the scope's flag container, as the engine's routine calls it.
    using GetFlags = const unsigned char* (*)(const void* trigger, void* scope);
    const auto get_flags = read<GetFlags>(read<const unsigned char*>(object) + scan.trigger_get_flags);
    const unsigned char* flags = get_flags(trigger, scope);
    if (!flags) {
        tally(dynamic);
        return original_has_flag(trigger, scope);
    }
    tally(answered);
    return flag_ids_contain(read<const std::uint16_t*>(flags + scan.flags_ids), read<std::int32_t>(flags + scan.flags_count), id);
}

FlagScanCounts flag_scan_counts() noexcept {
    const auto total = [](Counter counter) { return totals[counter].load(std::memory_order_relaxed) + pending[counter]; };
    return {total(answered), total(dynamic)};
}
}

// The activity summary's view of the counts above (feature_activity.hpp).
namespace {
void read_simd_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    const smt::FlagScanCounts c = smt::flag_scan_counts();
    t[0] = c.answered;
    t[1] = c.dynamic;
}
smt::ActivityCounter simd_activity{"flag_simd", smt::flag_simd,
                                   {{smt::activity_work, "has-flag answers"},
                                    {smt::activity_declined, "left to the engine (dynamic flag or no container)"}},
                                   &read_simd_activity};
}
