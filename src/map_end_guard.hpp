#pragma once
#include <cstddef>
#include <cstdint>

// Feature2::map_end_guard: the engine's small id sets keep their end marker.
//
// The engine keeps small sets of 4-byte ids in Robin Hood hash tables: an array of 8-byte slots whose first byte is the
// probe distance plus one (0 = empty), and one more slot past the last probe position whose first byte is 0xff, the end
// marker. The table's grow routine allocates that last slot and writes the marker itself, inside the table's own block
// (tools/map_end_guard.py proves it on each build). The engine's iterations skip empty slots with no bound and stop
// only on reaching that slot, so a table whose marker is 0 is walked past its end until the walk hits unmapped memory.
//
// That happened in a new game under the mimalloc heap: the parallel task that merges every object's set of one kind
// into a head object (one record index per task item) met a table whose marker had become 0, and walked 256 KB of
// zeroed memory into an unmapped page. The marker is not something the allocator supplies; something wrote over it.
// mimalloc hands a freed block back at once, so a late engine write into memory it already freed lands on a live block
// (the same class as the modifier link fix in heap_swap.hpp); the system heap hands it back much later.
//
// The guard runs at the merge task's entry, on the worker running the item. For each table the item will walk (each
// chained object's record at the item's index, then the head's), a marker that is 0 is set back to 0xff: the value the
// engine's grow wrote there. Nothing else is touched. The item's records are its own (the engine writes them without a
// lock in the same routine), so the repair cannot race. Tables whose slots lie in the executable (the engine's shared
// empty table) are left alone. Each repair is counted and logged: it is evidence of the write that cleared it.
namespace smt {

// Offsets the merge task uses (manifest map_end_guard.layout; the generator checks them).
struct MapEndLayout {
    std::ptrdiff_t context, head, chain, stride, slots, mask, extra;
};

// Restores the end marker of one table record. True when the marker was 0 and is now 0xff.
bool restore_map_end(unsigned char* record, const MapEndLayout& layout, std::uintptr_t image_begin,
                     std::uintptr_t image_end) noexcept;
// Every table the merge task walks for one item: each chained object's record at `index`, then the head's. Returns the
// number of markers restored.
std::size_t guard_merge_task(void* task, std::uint32_t index, const MapEndLayout& layout, std::uintptr_t image_begin,
                             std::uintptr_t image_end) noexcept;

using MergeTask = std::uintptr_t (*)(void*, void*, void*, void*);
extern MergeTask original_merge_task;
// The detour: guards the item's tables, then runs the engine's task with its arguments unchanged.
std::uintptr_t merge_task_entry(void* task, void* index, void* r8, void* r9);
// Called at the start of each merge task item, on the engine's thread (the race guards' 30-day report uses it); null:
// nothing.
extern void (*merge_task_observer)();
// The layout and the executable's address range, before the hook is enabled.
void configure_map_end_guard(const MapEndLayout& layout, std::uintptr_t image_begin, std::uintptr_t image_end) noexcept;

struct BuildAdapter;
// True when the merge task holds its reviewed bytes and the adapter's layout is the reviewed one.
bool map_end_guard_matches(const unsigned char* base, const BuildAdapter& build) noexcept;
// Markers restored since start-up.
std::uint64_t map_end_repairs() noexcept;
}
