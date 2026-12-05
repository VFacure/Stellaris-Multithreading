#include "galaxy_offscreen.hpp"
#include "build_guard.hpp"
#include <atomic>
#include <cstring>
#include <initializer_list>
#include "feature_activity.hpp"

namespace smt {
GalaxyPrepare original_galaxy_prepare = nullptr;

namespace {
template <class T> T load(const unsigned char* p) noexcept { T v; std::memcpy(&v, p, sizeof v); return v; }

// Written by configure_galaxy_offscreen before the hooks are enabled; read-only afterwards.
const unsigned char* image = nullptr;
GalaxyOffscreenLayout bound{};

// The stale entries: an open-addressed set of entry addresses with tombstones. The engine hands each entry to one
// thread per parallel-for, and its prepare and update run in separate parallel-fors, so no two threads ever work on the
// same address at once; different addresses only race for free slots, which a compare-exchange settles. An insert that
// finds no slot within the probe limit fails, and the entry is then prepared as the engine would.
constexpr std::size_t set_bits = 13, set_size = std::size_t{1} << set_bits, probe_limit = 64;
constexpr std::uintptr_t empty_slot = 0, tombstone = 1;
std::atomic<std::uintptr_t> stale[set_size];
std::atomic<std::uint64_t> skipped{0}, refreshed{0}, updates_skipped{0};
// Why a due entry was prepared anyway: it was on screen, or the camera, view or viewport could not be read (the test
// then counts it as on screen). Together with `skipped` they tell an all-on-screen map from an unreadable camera.
std::atomic<std::uint64_t> prepared_on_screen{0}, unreadable{0};

std::size_t home(std::uintptr_t key) noexcept { return static_cast<std::size_t>((key * 0x9e3779b97f4a7c15ull) >> (64 - set_bits)); }

std::atomic<std::uintptr_t>* find(std::uintptr_t key) noexcept {
    for (std::size_t i = 0, at = home(key); i < probe_limit; ++i, at = (at + 1) & (set_size - 1)) {
        const std::uintptr_t value = stale[at].load(std::memory_order_acquire);
        if (value == key) return &stale[at];
        if (value == empty_slot) return nullptr;
    }
    return nullptr;
}

bool insert(std::uintptr_t key) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        std::atomic<std::uintptr_t>* free_slot = nullptr;
        std::uintptr_t expected = empty_slot;
        for (std::size_t i = 0, at = home(key); i < probe_limit; ++i, at = (at + 1) & (set_size - 1)) {
            const std::uintptr_t value = stale[at].load(std::memory_order_acquire);
            if (value == key) return true;
            if (value == tombstone && !free_slot) { free_slot = &stale[at]; expected = tombstone; }
            if (value == empty_slot) {
                if (!free_slot) { free_slot = &stale[at]; expected = empty_slot; }
                break;
            }
        }
        if (!free_slot) return false;
        if (free_slot->compare_exchange_strong(expected, key, std::memory_order_acq_rel)) return true;
    }
    return false;
}

void erase(std::atomic<std::uintptr_t>* slot) noexcept { slot->store(tombstone, std::memory_order_release); }

// The engine's own on-screen routine reads the same camera and the same projection: the camera from the view object's
// virtual, its direction and position, then the entry's world position projected into viewport pixels. Anything the
// test cannot read counts as on screen, so the entry is prepared.
bool on_screen(const unsigned char* entry) noexcept {
    const auto* view = load<const unsigned char*>(image + bound.view_global_rva);
    const auto* renderer = load<const unsigned char*>(image + bound.renderer_global_rva);
    if (!view || !renderer) { unreadable.fetch_add(1, std::memory_order_relaxed); return true; }
    using CameraGetter = void* (*)(const void*);
    const auto getter = load<CameraGetter>(load<const unsigned char*>(view) + bound.camera_slot);
    const auto* camera = static_cast<const unsigned char*>(getter(view));
    if (!camera) { unreadable.fetch_add(1, std::memory_order_relaxed); return true; }
    using Direction = const float* (*)(const void*, float*);
    float storage[3]{};
    const float* direction = reinterpret_cast<Direction>(const_cast<unsigned char*>(image + bound.direction.rva))(camera, storage);
    const auto* position = entry + bound.entry_position_offset;
    const auto* eye = camera + bound.camera_position_offset;
    float ahead = 0;
    for (int k = 0; k < 3; ++k) ahead += (load<float>(position + 4 * k) - load<float>(eye + 4 * k)) * direction[k];
    if (!(ahead > 0)) return false;  // behind the camera: the engine does not show it either
    using Project = void (*)(const void*, const void*, const void*, float*);
    float screen[3]{};
    reinterpret_cast<Project>(const_cast<unsigned char*>(image + bound.projection.rva))(renderer, camera, position, screen);
    const auto* viewport = load<const unsigned char*>(renderer + bound.viewport_object_offset);
    if (!viewport) { unreadable.fetch_add(1, std::memory_order_relaxed); return true; }
    const auto width = static_cast<float>(load<std::int32_t>(viewport + bound.viewport_size_offset));
    const auto height = static_cast<float>(load<std::int32_t>(viewport + bound.viewport_size_offset + 4));
    if (!(width > 0) || !(height > 0)) { unreadable.fetch_add(1, std::memory_order_relaxed); return true; }
    const auto margin = static_cast<float>(bound.margin_px);
    return screen[0] >= -margin && screen[0] <= width + margin && screen[1] >= -margin && screen[1] <= height + margin;
}

// The update's run `add rax,[rcx+C] ; test al,3 ; jne SKIP`, done on the context, with the stale entries sent to SKIP.
void update_run(MidContext& c) noexcept {
    c.gpr[MidContext::rax] += load<std::uint64_t>(reinterpret_cast<const unsigned char*>(c.gpr[MidContext::rcx]) + bound.frame_counter_offset);
    const auto low = static_cast<std::uint8_t>(c.gpr[MidContext::rax] & 3);
    // test: CF, OF and SF clear (bit 7 of the result is 0), ZF and PF from the result; AF is undefined and kept.
    constexpr std::uint64_t cf = 1, pf = 4, zf = 0x40, sf = 0x80, of = 0x800;
    std::uint64_t flags = c.rflags & ~(cf | pf | zf | sf | of);
    if (low == 0) flags |= zf;
    if (low == 0 || low == 3) flags |= pf;
    c.rflags = flags;
    const bool due = low == 0;
    if (due && find(c.gpr[MidContext::rsi])) {
        updates_skipped.fetch_add(1, std::memory_order_relaxed);
        c.continuation = 1;
        return;
    }
    c.continuation = due ? 0 : 1;
}
}

bool galaxy_offscreen_routines_match(const unsigned char* base, const GalaxyOffscreenLayout& l) noexcept {
    for (const Routine* r : {&l.prepare, &l.update, &l.onscreen, &l.direction, &l.projection})
        if (!r->size || !expected_code(base + r->rva, r->size, r->sha256)) return false;
    const auto& run = l.run;
    return run.routine.rva == l.update.rva && run.length >= mid_hook_min_length && run.length <= mid_hook_max_length &&
           run.site >= l.update.rva && run.site + run.length <= l.update.rva + l.update.size &&
           std::memcmp(base + run.site, run.original, run.length) == 0 && l.due == run.site + run.length &&
           l.skip > run.site && l.skip < l.update.rva + l.update.size && l.margin_px && l.refresh_offset && l.system_id_offset;
}

void configure_galaxy_offscreen(const unsigned char* base, const GalaxyOffscreenLayout& layout) noexcept {
    image = base;
    bound = layout;
    for (auto& slot : stale) slot.store(empty_slot, std::memory_order_relaxed);
    skipped = 0; refreshed = 0; updates_skipped = 0;
}

MidHookSpec galaxy_offscreen_update_spec(unsigned char* base, const GalaxyOffscreenLayout& l) noexcept {
    MidHookSpec spec;
    spec.site = base + l.run.site;
    spec.length = l.run.length;
    spec.original = l.run.original;
    spec.handler = &update_run;
    spec.continuations[0] = base + l.due;
    spec.continuations[1] = base + l.skip;
    spec.continuation_count = 2;
    return spec;
}

void galaxy_prepare_entry(void* e) {
    auto* entry = static_cast<unsigned char*>(e);
    const auto key = reinterpret_cast<std::uintptr_t>(entry);
    std::atomic<std::uintptr_t>* mark = find(key);
    if (entry[bound.refresh_offset]) {  // a refresh the engine asked for: always prepared, and fresh from here on
        if (mark) erase(mark);
        original_galaxy_prepare(e);
        return;
    }
    // The engine's own stagger test: the system id byte plus the frame counter byte, a multiple of four.
    const auto* frames = load<const unsigned char*>(image + bound.frame_global_rva);
    const auto* frame = frames ? load<const unsigned char*>(frames + bound.frame_object_offset) : nullptr;
    if (!frame) { original_galaxy_prepare(e); return; }
    const bool due = (static_cast<std::uint8_t>(entry[bound.system_id_offset] + frame[bound.frame_counter_offset]) & 3) == 0;
    if (!due && !mark) { original_galaxy_prepare(e); return; }
    if (on_screen(entry)) {
        prepared_on_screen.fetch_add(1, std::memory_order_relaxed);
        if (mark) {
            erase(mark);
            entry[bound.refresh_offset] = 1;  // the engine's own "refresh now": the update takes its full path next
            refreshed.fetch_add(1, std::memory_order_relaxed);
        }
        original_galaxy_prepare(e);
        return;
    }
    if (mark) {  // still off screen
        if (due) skipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (insert(key)) { skipped.fetch_add(1, std::memory_order_relaxed); return; }
    original_galaxy_prepare(e);
}

std::uint64_t galaxy_offscreen_skipped() noexcept { return skipped.load(std::memory_order_relaxed); }
std::uint64_t galaxy_offscreen_refreshed() noexcept { return refreshed.load(std::memory_order_relaxed); }
std::uint64_t galaxy_offscreen_updates_skipped() noexcept { return updates_skipped.load(std::memory_order_relaxed); }
std::uint64_t galaxy_offscreen_prepared_on_screen() noexcept { return prepared_on_screen.load(std::memory_order_relaxed); }
std::uint64_t galaxy_offscreen_unreadable() noexcept { return unreadable.load(std::memory_order_relaxed); }
bool galaxy_offscreen_is_stale(const void* entry) noexcept { return find(reinterpret_cast<std::uintptr_t>(entry)) != nullptr; }
}

// The 30-day activity summary (feature_activity.hpp): map entries left alone off screen, and refreshed on return; and
// why due entries were prepared anyway (on screen, or an unreadable camera). All zero while nobody looks at the galaxy
// map; only "prepared on screen" while the whole map is in view.
namespace smt {
namespace {
void read_offscreen_activity(std::uint64_t (&out)[activity_slots]) noexcept {
    out[0] = skipped.load(std::memory_order_relaxed);
    out[1] = updates_skipped.load(std::memory_order_relaxed);
    out[2] = refreshed.load(std::memory_order_relaxed);
    out[3] = galaxy_offscreen_prepared_on_screen();
    out[4] = galaxy_offscreen_unreadable();
}
ActivityCounter offscreen_activity{"galaxy_offscreen_skip", Feature2::galaxy_offscreen_skip,
                                   {{activity_work, "entries not prepared off screen"},
                                    {activity_work, "updates skipped off screen"},
                                    {activity_other, "refreshed back on screen"},
                                    {activity_other, "due entries prepared on screen"},
                                    {activity_other, "camera or viewport unreadable, prepared as on screen"}},
                                   &read_offscreen_activity};
}
}
