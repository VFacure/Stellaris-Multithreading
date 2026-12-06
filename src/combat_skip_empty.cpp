#include "combat_skip_empty.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <intrin.h>
#include <vector>

namespace smt {
CombatInsert original_combat_insert = nullptr;

namespace {
static_assert(offsetof(CombatInsertResult, inserted) == 8, "the engine's result keeps `inserted` at +8");
// Written by configure_combat_skip_empty before the hook is enabled; read-only afterwards.
const std::int32_t* entry_count = nullptr;
CombatSkipEmptyLayout layout_in_use{};
// The engine calls the insert from the serial part of its micro update, on its main thread. The first caller's thread
// owns the id list; a call from any other thread goes to the engine unchanged.
std::atomic<DWORD> owner_thread{0};
std::vector<std::uint32_t> passed_ids;  // ids handed to the engine's insert since the map was last empty
std::atomic<std::uint64_t> skipped{0}, passed{0};
// The lean path (set_combat_insert_lean): one bit per fleet index passed since the map was last seen empty, the
// indices set (to clear them), whether the map was seen empty since the start, and whether another thread inserted.
bool lean = false;
std::vector<std::uint64_t> passed_bits;
std::vector<std::uint32_t> passed_indices;
bool seen_empty = false;
std::atomic<bool> foreign_insert{false};
void bump(std::atomic<std::uint64_t>& counter) noexcept {
    counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
}

bool combat_skip_empty_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& l = build.combat_skip_empty;
    return l.insert.size && l.micro_update.size && l.count_rva && l.array_count == 7 && l.array_stride == 0x18 &&
           l.inserted_offset == offsetof(CombatInsertResult, inserted) &&
           l.tail_offset == l.first_count_offset + (l.array_count - 1) * l.array_stride + 4 &&
           expected_code(base + l.insert.rva, l.insert.size, l.insert.sha256) &&
           expected_code(base + l.micro_update.rva, l.micro_update.size, l.micro_update.sha256);
}

void configure_combat_skip_empty(const std::int32_t* count, const CombatSkipEmptyLayout& layout) noexcept {
    entry_count = count;
    layout_in_use = layout;
    owner_thread = 0;
    passed_ids.clear();
    passed_ids.reserve(256);
    skipped = 0;
    passed = 0;
    for (std::uint32_t index : passed_indices) passed_bits[index >> 6] = 0;
    passed_indices.clear();
    passed_indices.reserve(1024);
    if (passed_bits.size() < 256) passed_bits.assign(256, 0);   // 16,384 fleet indices before it grows
    seen_empty = false;
    foreign_insert = false;
}

void set_combat_insert_lean(bool on) noexcept { lean = on; }

bool combat_id_maybe_in_map(std::uint32_t id) noexcept {
    if (!seen_empty || foreign_insert.load(std::memory_order_relaxed)) return true;
    const std::uint32_t index = id & 0xffffffu;
    return (index >> 6) < passed_bits.size() && ((passed_bits[index >> 6] >> (index & 63)) & 1u) != 0;
}

bool combat_participants_empty(const unsigned char* value, const CombatSkipEmptyLayout& layout) noexcept {
    for (std::uint32_t i = 0; i < layout.array_count; ++i) {
        std::int32_t count;
        std::memcpy(&count, value + layout.first_count_offset + i * layout.array_stride, sizeof(count));
        if (count != 0) return false;
    }
    std::uint16_t field;
    std::memcpy(&field, value + layout.tail_offset, sizeof(field));
    return field == 0;
}

namespace {
// The activity summary (feature_activity.hpp): empty entries not inserted, entries passed to the engine, and inserts on
// a thread other than the one the skip follows (slots 0 and 1 are read from the counts below).
void read_combat_activity(std::uint64_t (&t)[activity_slots]) noexcept;
ActivityCounter combat_activity{"combat_skip_empty", combat_skip_empty,
                                {{activity_work, "empty entries not inserted"},
                                 {activity_other, "entries inserted"},
                                 {activity_declined, "left to the engine (another thread)"}},
                                &read_combat_activity};
}

namespace {
// The lean path of the hook: the same skips as below (fewer at most), the record combat_map_lean reads.
CombatInsertResult* lean_insert(void* map, CombatInsertResult* out, std::uint32_t hash, const std::uint32_t* id,
                                const unsigned char* value) {
    const DWORD self = static_cast<DWORD>(__readgsdword(0x48));   // the thread id, from the thread's environment block
    DWORD owner = owner_thread.load(std::memory_order_relaxed);
    if (!owner && owner_thread.compare_exchange_strong(owner, self)) owner = self;
    if (owner != self) {
        foreign_insert.store(true, std::memory_order_relaxed);   // the record no longer holds every key
        combat_activity.add(2);
        return original_combat_insert(map, out, hash, id, value);
    }
    if (*entry_count == 0) {   // the micro update emptied the map: a new tick
        for (std::uint32_t index : passed_indices) passed_bits[index >> 6] = 0;
        passed_indices.clear();
        seen_empty = true;
    }
    const std::uint32_t index = *id & 0xffffffu;
    if ((index >> 6) >= passed_bits.size()) passed_bits.resize((index >> 6) + 64, 0);
    std::uint64_t& word = passed_bits[index >> 6];
    const std::uint64_t mask = std::uint64_t{1} << (index & 63);
    if (!(word & mask)) {
        if (combat_participants_empty(value, layout_in_use)) {
            bump(skipped);
            out->entry = nullptr;
            out->inserted = true;   // the caller then leaves its value alone, as after a real insert
            return out;
        }
        word |= mask;
        passed_indices.push_back(index);
    }
    bump(passed);
    return original_combat_insert(map, out, hash, id, value);
}
}

CombatInsertResult* combat_insert_entry(void* map, CombatInsertResult* out, std::uint32_t hash, const std::uint32_t* id,
                                        const unsigned char* value) {
    if (lean) return lean_insert(map, out, hash, id, value);
    const DWORD self = GetCurrentThreadId();
    DWORD owner = owner_thread.load(std::memory_order_relaxed);
    if (!owner && owner_thread.compare_exchange_strong(owner, self)) owner = self;
    if (owner != self) {
        combat_activity.add(2);
        return original_combat_insert(map, out, hash, id, value);
    }
    if (*entry_count == 0) passed_ids.clear();  // the micro update emptied the map: a new tick
    if (combat_participants_empty(value, layout_in_use) &&
        std::find(passed_ids.begin(), passed_ids.end(), *id) == passed_ids.end()) {
        skipped.fetch_add(1, std::memory_order_relaxed);
        out->entry = nullptr;
        out->inserted = true;  // the caller then leaves its value alone, as after a real insert
        return out;
    }
    passed_ids.push_back(*id);
    passed.fetch_add(1, std::memory_order_relaxed);
    return original_combat_insert(map, out, hash, id, value);
}

std::uint64_t combat_inserts_skipped() noexcept { return skipped.load(std::memory_order_relaxed); }
std::uint64_t combat_inserts_passed() noexcept { return passed.load(std::memory_order_relaxed); }
}

namespace smt {
namespace {
void read_combat_activity(std::uint64_t (&t)[activity_slots]) noexcept {
    t[0] = combat_inserts_skipped();
    t[1] = combat_inserts_passed();
}
}
}
