#include "map_end_guard.hpp"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "dll_files.hpp"
#include <atomic>
#include <cstdio>
#include <cstring>
#include "feature_activity.hpp"

namespace smt {
MergeTask original_merge_task = nullptr;
void (*merge_task_observer)() = nullptr;

namespace {
MapEndLayout active{};
std::uintptr_t image_lo = 0, image_hi = 0;
std::atomic<std::uint64_t> repairs{0};
// The 30-day activity summary (feature_activity.hpp): merge tasks checked, and end markers restored (the rare case the
// guard exists for).
ActivityCounter activity{"map_end_guard", Feature2::map_end_guard,
                         {{activity_work, "merge tasks checked"}, {activity_work, "end markers restored"}}};
constexpr std::uint64_t logged_repairs = 16;   // the first repairs get a line each; later ones only count
constexpr std::size_t chain_limit = 1u << 20;  // a chain longer than this is not walked further

template <class T> T field(const unsigned char* p, std::ptrdiff_t offset) {
    T value;
    std::memcpy(&value, p + offset, sizeof value);
    return value;
}
}

bool restore_map_end(unsigned char* record, const MapEndLayout& layout, std::uintptr_t image_begin,
                     std::uintptr_t image_end) noexcept {
    if (!record) return false;
    auto* slots = field<unsigned char*>(record, layout.slots);
    const auto address = reinterpret_cast<std::uintptr_t>(slots);
    if (!slots || (address >= image_begin && address < image_end)) return false;   // none, or the shared empty table
    const auto mask = field<std::int32_t>(record, layout.mask);
    const auto extra = field<std::uint8_t>(record, layout.extra);
    if (mask < 0) return false;
    // The engine's own end: slots + (mask + 1 + extra) * 8, the last slot its grow allocated and marked.
    unsigned char* end = slots + (static_cast<std::size_t>(mask) + 1 + extra) * 8;
    if (*end != 0) return false;
    *end = 0xff;
    return true;
}

std::size_t guard_merge_task(void* task, std::uint32_t index, const MapEndLayout& layout, std::uintptr_t image_begin,
                             std::uintptr_t image_end) noexcept {
    if (!task) return 0;
    auto* context = field<unsigned char*>(static_cast<unsigned char*>(task), layout.context);
    if (!context) return 0;
    auto* head = field<unsigned char*>(context, layout.head);
    if (!head) return 0;
    const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(index) * layout.stride;
    std::size_t restored = 0;
    std::size_t walked = 0;
    for (auto* object = field<unsigned char*>(head, layout.chain); object && walked < chain_limit;
         object = field<unsigned char*>(object, layout.chain), ++walked)
        restored += restore_map_end(object + at, layout, image_begin, image_end);
    restored += restore_map_end(head + at, layout, image_begin, image_end);
    return restored;
}

std::uintptr_t merge_task_entry(void* task, void* index, void* r8, void* r9) {
    if (const auto observe = merge_task_observer) observe();
    const auto item = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(index));   // the engine reads edx
    activity.add(0);
    if (const std::size_t restored = guard_merge_task(task, item, active, image_lo, image_hi)) {
        activity.add(1, restored);
        const std::uint64_t before = repairs.fetch_add(restored, std::memory_order_relaxed);
        if (before < logged_repairs) {
            char line[200];
            std::snprintf(line, sizeof line,
                          "map_end_guard: restored %zu id set end marker(s) before the merge task, item %u (%llu so far); "
                          "a write had cleared them",
                          restored, item, static_cast<unsigned long long>(before + restored));
            append_dll_log(line);
        }
    }
    return original_merge_task(task, index, r8, r9);
}

void configure_map_end_guard(const MapEndLayout& layout, std::uintptr_t image_begin, std::uintptr_t image_end) noexcept {
    active = layout;
    image_lo = image_begin;
    image_hi = image_end;
}

bool map_end_guard_matches(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& g = build.map_end_guard;
    return g.merge_task.size && expected_code(base + g.merge_task.rva, g.merge_task.size, g.merge_task.sha256) &&
           g.layout.context == 0x30 && g.layout.head == 0x40 && g.layout.chain == 0x580 && g.layout.stride == 40 &&
           g.layout.slots == 0x8 && g.layout.mask == 0x14 && g.layout.extra == 0x18;
}

std::uint64_t map_end_repairs() noexcept { return repairs.load(std::memory_order_relaxed); }
}
