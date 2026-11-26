#include "path_cache.hpp"
#include "build_guard.hpp"
#include "gui_cache.hpp"
#include "weekly_ai.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstring>

extern "C" {
void* smt_path_original_builder = nullptr;
void* smt_path_original_owner_changed = nullptr;
// Starts at 1; moved only by the two naked entries below.
volatile std::uint64_t smt_path_epoch = 1;
}

// The table builder's and the owner-change handler's entries: one locked increment, then the engine's routine with
// nothing else touched (rsp, every argument register and the stack arguments are as the caller left them).
extern "C" __attribute__((naked)) void smt_path_builder_entry() {
    asm volatile(
        ".intel_syntax noprefix\n"
        "lock inc qword ptr [rip + smt_path_epoch]\n"
        "jmp qword ptr [rip + smt_path_original_builder]\n"
        ".att_syntax prefix\n");
}
extern "C" __attribute__((naked)) void smt_path_owner_changed_entry() {
    asm volatile(
        ".intel_syntax noprefix\n"
        "lock inc qword ptr [rip + smt_path_epoch]\n"
        "jmp qword ptr [rip + smt_path_original_owner_changed]\n"
        ".att_syntax prefix\n");
}

namespace smt {
PathRequest original_path_request = nullptr;

namespace {
// The fixed buffers the key copies into; path_cache_routines_match refuses a layout that does not fit them.
constexpr std::size_t max_position = 0x20, max_context = 0x40, max_waypoint = 0x40;
constexpr std::size_t slot_bits = 7, slot_count = std::size_t{1} << slot_bits;
constexpr std::size_t eta_slots = 8;

std::uint64_t tick_ms() { return GetTickCount64(); }

// Written by configure_path_cache before the hooks are enabled; read-only afterwards.
const unsigned char* image = nullptr;
WeeklyAiLayout weekly{};
PathCacheLayout bound{};
GuiSites fleet_sites, eta_sites;
bool day_on = false, eta_on = false;
PathClock clock_ms = &tick_ms;

template <class T> T load(const unsigned char* at) noexcept { return *reinterpret_cast<const volatile T*>(at); }
template <class T> void store(unsigned char* at, T value) noexcept { *reinterpret_cast<volatile T*>(at) = value; }
template <class F> F routine(std::uintptr_t rva) noexcept { return reinterpret_cast<F>(reinterpret_cast<std::uintptr_t>(image) + rva); }

using Context = void* (*)(void* out, void* fleet);
using Insert = void* (*)(void* vector, std::int32_t index, const void* waypoint);
using Valid = std::uint64_t (*)(const void* self);

// Zero-filled before use, so the bytes a field leaves alone compare equal. No padding: arrays first, then 8-byte and
// 4-byte fields in pairs.
struct Key {
    unsigned char from[max_position]; unsigned char to[max_position]; unsigned char context[max_context];
    const void* via; std::uint32_t fleet_id; std::int32_t mode; std::int32_t day; std::uint32_t valid; std::uint64_t epoch;
};
static_assert(sizeof(Key) == 2 * max_position + max_context + 32, "Key has no padding");

// A kept path: its waypoints as the engine's append wrote them, on the process heap, reused while it fits.
struct Path { std::uint32_t count = 0, capacity = 0; unsigned char* waypoints = nullptr; };
struct Entry { Key key; Path path; bool valid; };
struct Table { Entry slots[slot_count]; };
thread_local Table* table = nullptr;
thread_local PathCounts counts{};

struct EtaKey { const void* fleet; const void* via; std::uint32_t fleet_id; std::uint32_t target; std::int32_t mode; std::uint32_t zero; };
struct EtaEntry { EtaKey key; Path path; std::uint64_t built; bool valid; };
EtaEntry eta_table[eta_slots];   // only the GUI thread touches it
std::uint64_t eta_kept = 0, eta_computed = 0;

std::uint64_t hash(const void* data, std::size_t size) noexcept {
    std::uint64_t h = 1469598103934665603ull;
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < size; ++i) h = (h ^ p[i]) * 1099511628211ull;
    // FNV leaves the last bytes (mode, day, epoch) weakly mixed into the top bits the slot is taken from; a 64-bit
    // finalizer spreads every byte over all of them.
    h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ull; h ^= h >> 33;
    return h;
}

bool keep(Path& path, const unsigned char* waypoints, std::uint32_t count) noexcept {
    const std::size_t bytes = static_cast<std::size_t>(count) * bound.waypoint_size;
    if (count > path.capacity) {
        void* grown = path.waypoints ? HeapReAlloc(GetProcessHeap(), 0, path.waypoints, bytes)
                                     : HeapAlloc(GetProcessHeap(), 0, bytes);
        if (!grown) return false;
        path.waypoints = static_cast<unsigned char*>(grown);
        path.capacity = count;
    }
    if (bytes) std::memcpy(path.waypoints, waypoints, bytes);
    path.count = count;
    return true;
}

// The out path after the engine's request: its waypoint count and the vector's buffer.
std::int32_t out_count(const unsigned char* out) noexcept { return load<std::int32_t>(out + bound.out_count_offset); }
const unsigned char* out_waypoints(const unsigned char* out) noexcept {
    return load<const unsigned char*>(out + bound.vector_offset + bound.vector_data_offset);
}

// Writes a kept path into the caller's fresh path object exactly as the request does: the count reset, then one
// engine append per waypoint at the end of the vector.
void write_back(unsigned char* out, const Path& path) noexcept {
    store<std::int32_t>(out + bound.out_count_offset, 0);
    unsigned char* vector = out + bound.vector_offset;
    const auto append = routine<Insert>(bound.insert.rva);
    for (std::uint32_t i = 0; i < path.count; ++i)
        append(vector, load<std::int32_t>(vector + bound.vector_count_offset), path.waypoints + i * bound.waypoint_size);
}

// The key of a request the day cache may keep; false for a fleet a human plays (or no fleet, or no game day).
enum class Verdict { keep, human, pass };
Verdict make_key(const unsigned char* from, const unsigned char* to, const void* via, void* fleet, std::int32_t mode, Key& key) noexcept {
    if (!fleet || !from || !to || !via) return Verdict::pass;
    const std::int32_t day = engine_day(image, weekly);
    if (day < 0) return Verdict::pass;
    std::memset(&key, 0, sizeof key);
    // The engine's own context for this fleet: what the search sees of it. Its owner decides who the fleet belongs to.
    alignas(16) unsigned char context[max_context] = {};
    routine<Context>(bound.context.rva)(context, fleet);
    const auto* owner = load<const unsigned char*>(context + bound.context_owner_offset);
    if (!owner || !country_is_ai(owner, weekly)) return Verdict::human;
    std::memcpy(key.context, context, bound.context_size);
    std::memcpy(key.from, from + bound.position_offset, bound.position_size);
    std::memcpy(key.to, to + bound.position_offset, bound.position_size);
    key.via = via;
    key.valid = static_cast<std::uint8_t>(load<Valid>(load<const unsigned char*>(static_cast<const unsigned char*>(via)) + bound.valid_slot)(via));
    key.fleet_id = load<std::uint32_t>(static_cast<const unsigned char*>(fleet) + bound.fleet_id_offset);
    key.mode = mode;
    key.day = day;
    // Read before the engine computes: a change while it runs leaves the entry under the old epoch, never asked again.
    key.epoch = __atomic_load_n(&smt_path_epoch, __ATOMIC_ACQUIRE);
    return Verdict::keep;
}

std::size_t slot_of(const Key& key) noexcept { return static_cast<std::size_t>(hash(&key, sizeof key) >> (64 - slot_bits)); }

void day_cached(unsigned char* out, const unsigned char* from, const unsigned char* to, const void* via, void* fleet, std::int32_t mode) {
    Key key;
    const Verdict verdict = make_key(from, to, via, fleet, mode, key);
    if (verdict != Verdict::keep) {
        ++(verdict == Verdict::human ? counts.human : counts.passed);
        original_path_request(out, from, to, via, fleet, mode);
        return;
    }
    if (!table) table = static_cast<Table*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(Table)));
    if (!table) {
        ++counts.passed;
        original_path_request(out, from, to, via, fleet, mode);
        return;
    }
    Entry& entry = table->slots[slot_of(key)];
    if (entry.valid && !std::memcmp(&entry.key, &key, sizeof key)) {
        ++counts.hits;
        write_back(out, entry.path);
        return;
    }
    original_path_request(out, from, to, via, fleet, mode);
    const std::int32_t count = out_count(out);
    if (count < 0 || static_cast<std::uint32_t>(count) > bound.max_waypoints) {
        ++counts.oversize;
        return;
    }
    ++counts.misses;
    entry.valid = false;
    if (keep(entry.path, out_waypoints(out), static_cast<std::uint32_t>(count))) {
        entry.key = key;
        entry.valid = true;
    }
}

void eta_throttled(unsigned char* out, const unsigned char* from, const unsigned char* to, const void* via, void* fleet, std::int32_t mode) {
    if (!fleet || !to || !on_gui_thread()) {
        ++counts.passed;
        original_path_request(out, from, to, via, fleet, mode);
        return;
    }
    const EtaKey key{fleet, via, load<std::uint32_t>(static_cast<const unsigned char*>(fleet) + bound.fleet_id_offset),
                     load<std::uint32_t>(to + bound.system_id_offset), mode, 0};
    const std::uint64_t now = clock_ms();
    EtaEntry& entry = eta_table[hash(&key, sizeof key) % eta_slots];
    if (entry.valid && !std::memcmp(&entry.key, &key, sizeof key) && now >= entry.built && now - entry.built < bound.eta_max_age_ms) {
        ++eta_kept;
        write_back(out, entry.path);
        return;
    }
    original_path_request(out, from, to, via, fleet, mode);
    ++eta_computed;
    const std::int32_t count = out_count(out);
    entry.valid = false;
    if (count >= 0 && static_cast<std::uint32_t>(count) <= bound.max_waypoints &&
        keep(entry.path, out_waypoints(out), static_cast<std::uint32_t>(count))) {
        entry.key = key;
        entry.built = now;
        entry.valid = true;
    }
}

__attribute__((noinline)) void serve(void* out, const void* from, const void* to, const void* via, void* fleet, std::int32_t mode,
                                     std::uintptr_t site) {
    auto* path = static_cast<unsigned char*>(out);
    const auto* start = static_cast<const unsigned char*>(from);
    const auto* goal = static_cast<const unsigned char*>(to);
    if (eta_on && eta_sites.contains(site)) return eta_throttled(path, start, goal, via, fleet, mode);
    if (day_on && fleet_sites.contains(site)) return day_cached(path, start, goal, via, fleet, mode);
    ++counts.passed;
    original_path_request(out, from, to, via, fleet, mode);
}
}

bool path_cache_routines_match(const unsigned char* base, const PathCacheLayout& layout) noexcept {
    const Routine* routines[] = {&layout.request, &layout.context, &layout.insert, &layout.builder, &layout.owner_changed};
    for (const Routine* r : routines)
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    if (!layout.position_size || layout.position_size > max_position || !layout.context_size || layout.context_size > max_context ||
        layout.context_owner_offset + 8 > layout.context_size || !layout.waypoint_size || layout.waypoint_size > max_waypoint ||
        layout.vector_offset + layout.vector_count_offset != layout.out_count_offset || !layout.max_waypoints ||
        !layout.eta_max_age_ms || layout.eta_site_count != 1)
        return false;
    return gui_sites_match(base, layout.sites, layout.site_count, layout.request.rva) &&
           gui_sites_match(base, layout.eta_sites, layout.eta_site_count, layout.request.rva);
}

void configure_path_cache(const unsigned char* base, const WeeklyAiLayout& weekly_layout, const PathCacheLayout& layout,
                          bool day_cache, bool eta_throttle, PathClock clock) noexcept {
    image = base;
    weekly = weekly_layout;
    bound = layout;
    fleet_sites.bind(base, layout.sites, layout.site_count);
    eta_sites.bind(base, layout.eta_sites, layout.eta_site_count);
    day_on = day_cache;
    eta_on = eta_throttle;
    clock_ms = clock ? clock : &tick_ms;
    for (auto& e : eta_table) e.valid = false;
    eta_kept = 0; eta_computed = 0;
    if (table) for (auto& e : table->slots) e.valid = false;
    counts = {};
}

void path_request_entry(void* out, const void* from, const void* to, const void* via, void* fleet, std::int32_t mode) {
    serve(out, from, to, via, fleet, mode, reinterpret_cast<std::uintptr_t>(__builtin_return_address(0)));
}

PathCounts path_cache_thread_counts() noexcept {
    const PathCounts now = counts;
    counts = {};
    return now;
}

std::uint64_t eta_paths_kept() noexcept { return eta_kept; }
std::uint64_t eta_paths_computed() noexcept { return eta_computed; }
std::uint64_t path_epoch() noexcept { return __atomic_load_n(&smt_path_epoch, __ATOMIC_ACQUIRE); }

bool path_cache_slot(const void* from, const void* to, const void* via, void* fleet, std::int32_t mode, std::size_t* slot) noexcept {
    Key key;
    if (make_key(static_cast<const unsigned char*>(from), static_cast<const unsigned char*>(to), via, fleet, mode, key) != Verdict::keep)
        return false;
    *slot = slot_of(key);
    return true;
}
}
