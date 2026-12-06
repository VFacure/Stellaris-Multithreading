#include "modifier_scan.hpp"
#include "build_guard.hpp"
#include <cstring>
#include <emmintrin.h>
#include "feature_activity.hpp"

namespace smt {
GeneralLookup original_general_lookup = nullptr;
PairedLookup original_paired_lookup = nullptr;

namespace {
// Written by configure_modifier_scan before the hooks are enabled; read-only afterwards.
const unsigned char* image = nullptr;
ModifierScanLayout scan;

template <class Value> Value read(const unsigned char* at) noexcept {
    Value value;
    std::memcpy(&value, at, sizeof value);
    return value;
}

int first_set(int mask) noexcept { return __builtin_ctz(static_cast<unsigned>(mask)); }

// The slot's value as the engine reads it for modifier `id`: when the id's type entry carries the capped flag, a
// negative value is 0 and a value above the cap is the cap. The type table pointer is read at each use, as the
// engine reads its global.
std::int64_t slot_value(const unsigned char* container, std::int32_t slot, std::int32_t id) noexcept {
    const auto* values = read<const unsigned char*>(container + scan.container_values);
    const auto value = read<std::int64_t>(values + static_cast<std::int64_t>(slot) * scan.value_stride);
    const auto* table = read<const unsigned char*>(image + scan.type_table_rva);
    const auto flags = read<std::uint32_t>(table + static_cast<std::int64_t>(id) * scan.type_stride + scan.type_flags);
    if (!((flags >> scan.capped_bit) & 1u)) return value;
    if (value < 0) return 0;
    return value > scan.cap ? scan.cap : value;
}
}

// Exact: _mm_cmpeq_epi32 compares the 32-bit ids for bit equality, as the engine's `cmp` does. movemask_ps takes each
// lane's sign bit, so bit k of a block's mask is id i + k, and its lowest set bit is the first match in index order, the
// one the engine's walk stops at. The loads are unaligned (the id array has no alignment promise) and never pass
// `count`: the block of 16 runs while i + 16 <= count, the block of 4 while i + 4 <= count, and the rest goes one id at
// a time, so an array that ends at a page boundary is never read past its end.
std::int32_t first_modifier_slot(const std::int32_t* ids, std::int32_t count, std::int32_t id) noexcept {
    std::int32_t i = 0;
    const __m128i wanted = _mm_set1_epi32(id);
    for (; i + 16 <= count; i += 16) {
        const __m128i* at = reinterpret_cast<const __m128i*>(ids + i);
        const int a = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_loadu_si128(at), wanted)));
        const int b = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_loadu_si128(at + 1), wanted)));
        const int c = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_loadu_si128(at + 2), wanted)));
        const int d = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_loadu_si128(at + 3), wanted)));
        if (const int all = a | b << 4 | c << 8 | d << 12) return i + first_set(all);
    }
    for (; i + 4 <= count; i += 4)
        if (const int m = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(
                _mm_loadu_si128(reinterpret_cast<const __m128i*>(ids + i)), wanted))))
            return i + first_set(m);
    for (; i < count; ++i)
        if (ids[i] == id) return i;
    return -1;
}

// What a porter re-checks on a new build. tools/modifier_scan.py compares both routines with their reviewed listings.
// When a listing changed, the offsets in ModifierScanLayout are read again from the new instructions: the container's
// ids, count and values, the value stride, the type table's global, stride and flags, the capped bit and the cap. So is
// the paired routine's one call of the map routine, between its two scans.
bool modifier_scan_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& s = build.modifier_scan;
    return s.general.size && s.paired.size && expected_code(base + s.general.rva, s.general.size, s.general.sha256) &&
           expected_code(base + s.paired.rva, s.paired.size, s.paired.sha256);
}

// The 30-day activity summary (feature_activity.hpp). Both detours answer every call the engine makes to its two
// routines, so the evidence is that each routine's entry still leads to its detour, read at each summary: counting
// on these paths, the hottest the DLL has, would cost a share of what the scan saves.
namespace {
ActivityCounter activity{"modifier_scan", Feature2::modifier_scan,
                         {{activity_in_place, "single lookup answered here"}, {activity_in_place, "paired lookup answered here"}}};
}

void configure_modifier_scan(const unsigned char* base, const ModifierScanLayout& layout) noexcept {
    image = base;
    scan = layout;
    activity.watch(0, base + layout.general.rva, reinterpret_cast<const void*>(&general_lookup_entry));
    activity.watch(1, base + layout.paired.rva, reinterpret_cast<const void*>(&paired_lookup_entry));
}

// The engine's general lookup, step for step: the count is tested before any id is read, *out is written on every path
// (0 when the id is absent or the count is not positive), and `out` is returned, as the routine returns it in rax.
std::int64_t* general_lookup_entry(const void* container, std::int64_t* out, std::int32_t id) {
    const auto* c = static_cast<const unsigned char*>(container);
    const auto count = read<std::int32_t>(c + scan.container_count);
    std::int64_t result = 0;
    if (count > 0) {
        const std::int32_t slot = first_modifier_slot(read<const std::int32_t*>(c + scan.container_ids), count, id);
        if (slot >= 0) result = slot_value(c, slot, id);
    }
    *out = result;
    return out;
}

// The engine's paired lookup, step for step. The map routine is the engine's own (scan.map_rva), called once, between
// the two scans, where the engine calls it, so anything it reads or does happens in the engine's order.
std::int64_t* paired_lookup_entry(void* owner, std::int64_t* out, const void* container, std::int32_t id) {
    const auto* c = static_cast<const unsigned char*>(container);
    // The engine reads the count once, before anything, and uses it for both scans.
    const auto count = read<std::int32_t>(c + scan.container_count);
    using Map = std::int32_t (*)(void* owner, std::int32_t id);
    const auto map = reinterpret_cast<Map>(reinterpret_cast<std::uintptr_t>(image + scan.map_rva));
    std::int64_t first = 0, second = 0;
    if (count > 0) {
        const std::int32_t slot = first_modifier_slot(read<const std::int32_t*>(c + scan.container_ids), count, id);
        if (slot >= 0) first = slot_value(c, slot, id);
    }
    const std::int32_t mapped = map(owner, id);
    if (count > 0) {
        // The id array is read again after the call, as the engine does.
        const std::int32_t slot = first_modifier_slot(read<const std::int32_t*>(c + scan.container_ids), count, mapped);
        if (slot >= 0) second = slot_value(c, slot, mapped);
    }
    *out = first + second;
    return out;
}
}
