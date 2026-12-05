#include "modifier_cascade_gate.hpp"
#include "engine_caller.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <windows.h>
#include <atomic>
#include <cstring>
#include <initializer_list>

namespace smt {
InvalidateChildren original_invalidate_children = nullptr;
const CascadeCoalescer* volatile cascade_gate_coalescer = nullptr;

namespace {
constexpr std::uint32_t every_category = 0xffffffffu;
// A modifier with more records than this is treated as unreadable. Real modifiers hold a few hundred.
constexpr std::int32_t record_limit = 1 << 20;

// Written by configure_cascade_gate before the hook is enabled; read-only afterwards.
CascadeGateLayout gate;
std::uintptr_t held_returns[cascade_gate_max_sites] = {};
std::size_t held_return_count = 0;
std::uintptr_t image_begin = 0, image_end = 0;
using RebuildNode = void (*)(void* node);
RebuildNode rebuild_node = nullptr;

// The node this thread's gate is rebuilding, or null.
thread_local const void* rebuilding = nullptr;

std::atomic<std::uint64_t> held{0}, released{0}, suppressed{0}, dropped{0}, undecided{0};

template <class Value> Value read(const unsigned char* at) noexcept {
    Value value;
    std::memcpy(&value, at, sizeof value);
    return value;
}

std::uint64_t mix(std::uint64_t value) noexcept {
    value ^= value >> 33;
    value *= 0xff51afd7ed558ccdull;
    value ^= value >> 33;
    value *= 0xc4ceb9fe1a85ec53ull;
    value ^= value >> 33;
    return value;
}

bool inside_image(std::uintptr_t address) noexcept { return address >= image_begin && address < image_end; }

// The held site this return address belongs to, or held_return_count when none.
std::size_t held_site_index(std::uintptr_t return_address) noexcept {
    for (std::size_t i = 0; i < held_return_count; ++i)
        if (held_returns[i] == return_address) return i;
    return held_return_count;
}

// A parent record's source name is an object made anew at every rebuild, so its address is not content. Its own
// hash virtual is: the engine's empty name returns zero from it.
bool name_content(const unsigned char* name, std::uint64_t& content) noexcept {
    content = 0;
    if (!name) return true;
    const auto table = read<std::uintptr_t>(name);
    if (!inside_image(table) || !inside_image(table + gate.name_hash_slot + sizeof(std::uintptr_t) - 1)) return false;
    const auto hash = read<std::uintptr_t>(reinterpret_cast<const unsigned char*>(table) + gate.name_hash_slot);
    if (!inside_image(hash)) return false;
    content = reinterpret_cast<std::uint32_t (*)(const void*)>(hash)(name) + 1ull;
    return true;
}

// Restores the thread's rebuilding node when a held rebuild ends, however it ends.
struct RebuildScope {
    const void* outer;
    explicit RebuildScope(const void* node) noexcept : outer(rebuilding) { rebuilding = node; }
    ~RebuildScope() { rebuilding = outer; }
};
}

bool cascade_gate_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& layout = build.modifier_cascade_gate;
    for (const Routine* routine : {&layout.cascade, &layout.rebuild, &layout.enqueue, &layout.merge, &layout.append_parent})
        if (!routine->size || !expected_code(base + routine->rva, routine->size, routine->sha256)) return false;
    if (!layout.site_count || layout.site_count > cascade_gate_max_sites || layout.call_length == 0) return false;
    for (std::size_t i = 0; i < layout.site_count; ++i) {
        const Routine& routine = layout.sites[i].routine;
        if (!routine.size || !expected_code(base + routine.rva, routine.size, routine.sha256)) return false;
    }
    return true;
}

void configure_cascade_gate(const unsigned char* base, const BuildAdapter& build) noexcept {
    gate = build.modifier_cascade_gate;
    image_begin = reinterpret_cast<std::uintptr_t>(base);
    image_end = image_begin + build.image_size;
    rebuild_node = reinterpret_cast<RebuildNode>(const_cast<unsigned char*>(base) + gate.rebuild.rva);
    held_return_count = gate.site_count < cascade_gate_max_sites ? gate.site_count : cascade_gate_max_sites;
    for (std::size_t i = 0; i < held_return_count; ++i) held_returns[i] = image_begin + gate.sites[i].site + gate.call_length;
}

bool cascade_gate_content(const void* node, std::uint64_t& content) noexcept {
    const auto* modifier = static_cast<const unsigned char*>(node) + gate.node_modifier;
    const auto entry_count = read<std::int32_t>(modifier + gate.entry_count);
    const auto parent_count = read<std::int32_t>(modifier + gate.parent_count);
    const auto* entries = read<const unsigned char*>(modifier + gate.entries);
    const auto* parents = read<const unsigned char*>(modifier + gate.parents);
    if (entry_count < 0 || entry_count > record_limit || (entry_count && !entries)) return false;
    if (parent_count < 0 || parent_count > record_limit || (parent_count && !parents)) return false;
    // Each record is hashed on its own and the hashes are summed, so the order of the records does not matter.
    std::uint64_t sum = mix(static_cast<std::uint64_t>(entry_count) * 0x9e3779b97f4a7c15ull) +
                        mix(static_cast<std::uint64_t>(parent_count) * 0xc2b2ae3d27d4eb4full);
    for (std::int32_t i = 0; i < entry_count; ++i) {
        const unsigned char* entry = entries + static_cast<std::size_t>(i) * gate.entry_size;
        sum += mix(read<std::uint64_t>(entry) * 0x9e3779b97f4a7c15ull + read<std::uint32_t>(entry + gate.entry_type));
    }
    for (std::int32_t i = 0; i < parent_count; ++i) {
        const unsigned char* parent = parents + static_cast<std::size_t>(i) * gate.parent_size;
        std::uint64_t name = 0;
        if (!name_content(read<const unsigned char*>(parent + gate.parent_name), name)) return false;
        std::uint64_t record = mix(read<std::uint64_t>(parent + gate.parent_multiplier) + 0x1234567ull);
        record = mix(record ^ name);
        record = mix(record ^ read<std::uint32_t>(parent + gate.parent_category));
        sum += record;
    }
    content = sum;
    return true;
}

void invalidate_children_entry(void* node, std::uint32_t categories) {
    if (node == rebuilding) {
        dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    // The hook is entered by a jump, so this is the engine caller's return address.
    const auto caller = reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0)));
    const std::size_t site = held_site_index(caller);
    if (categories != every_category || site == held_return_count) return original_invalidate_children(node, categories);
    const CascadeCoalescer* coalescer = cascade_gate_coalescer;
    if (coalescer && coalescer->defer(node, site)) return;

    auto* lock = reinterpret_cast<SRWLOCK*>(static_cast<unsigned char*>(node) + gate.node_lock);
    std::uint64_t before = 0, after = 0;
    // The rebuild takes this lock. If it is taken now, this thread may be the holder; the engine's cascade never waits.
    if (!TryAcquireSRWLockExclusive(lock)) {
        undecided.fetch_add(1, std::memory_order_relaxed);
        return original_invalidate_children(node, categories);
    }
    const bool readable = cascade_gate_content(node, before);
    ReleaseSRWLockExclusive(lock);
    if (!readable) {
        undecided.fetch_add(1, std::memory_order_relaxed);
        return original_invalidate_children(node, categories);
    }
    held.fetch_add(1, std::memory_order_relaxed);
    {
        const RebuildScope scope(node);
        rebuild_node(node);
    }
    AcquireSRWLockExclusive(lock);
    const bool readable_after = cascade_gate_content(node, after);
    bool same = readable_after && after == before;
    if (coalescer) same = coalescer->settle(node, site, same, readable_after, after);
    ReleaseSRWLockExclusive(lock);
    if (same) {
        suppressed.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    released.fetch_add(1, std::memory_order_relaxed);
    original_invalidate_children(node, categories);
}

CascadeGateCounts cascade_gate_counts() noexcept {
    return {held.load(std::memory_order_relaxed), released.load(std::memory_order_relaxed),
            suppressed.load(std::memory_order_relaxed), dropped.load(std::memory_order_relaxed),
            undecided.load(std::memory_order_relaxed)};
}
}

// The activity summary's view of the counts above (feature_activity.hpp).
namespace {
void read_gate_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    const smt::CascadeGateCounts c = smt::cascade_gate_counts();
    t[0] = c.suppressed;
    t[1] = c.dropped;
    t[2] = c.released;
    t[3] = c.undecided;
}
smt::ActivityCounter gate_activity{"modifier_cascade_gate", smt::modifier_cascade_gate,
                                   {{smt::activity_work, "cascades suppressed (same content)"},
                                    {smt::activity_work, "own-rebuild cascades dropped"},
                                    {smt::activity_other, "released (content changed)"},
                                    {smt::activity_declined, "left to the engine (lock taken or unreadable)"}},
                                   &read_gate_activity};
}
