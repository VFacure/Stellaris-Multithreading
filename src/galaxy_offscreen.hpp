#pragma once
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include <cstdint>

// Feature galaxy_offscreen_skip (second word, bit 21; C9). In the galaxy view every system has a map entry.
// Every frame the engine runs each shown entry's prepare (it builds the system's whole icon state: owner, intel, fleets, names) and
// then its update (it applies that state to the icons), both from parallel-for bodies, on the worker threads. Each one
// works only when the entry is due: its refresh byte is set, or the system's id plus the GUI frame counter is a multiple
// of four. Only afterwards does the engine project the entries to the screen, and it tests only that a system lies in
// front of the camera, so systems far off the screen are prepared and updated as often as the ones in view.
//
// With the feature, a due entry whose system projects outside the viewport (plus `margin_px`) is not prepared, and it is
// marked stale; while it is stale its update is skipped too, at its own stagger test (a mid-routine hook), so the update
// never applies a state that was not prepared. When a stale entry comes back on screen, the hook sets the engine's own
// refresh byte and prepares it at once, as the engine does for an entry given to another system; the update then runs
// its full path on the next call. An entry whose refresh byte is already set is always prepared.
// Display only. The on-screen test calls the engine's own camera getter, direction and projection routines, which the
// engine itself calls from the same worker threads. A stale mark can only cost an extra refresh, never a missed one.
namespace smt {
// True when the prepare, the update, the engine's on-screen routine (where the fields were read), the direction and the
// projection hold exactly their reviewed bytes, and the update's run holds its reviewed original bytes.
bool galaxy_offscreen_routines_match(const unsigned char* base, const GalaxyOffscreenLayout& layout) noexcept;
// Arms the policy; call once before the hooks are enabled. The stale set starts empty.
void configure_galaxy_offscreen(const unsigned char* base, const GalaxyOffscreenLayout& layout) noexcept;
// The mid-routine hook of the update's stagger test, for prepare_mid_hooks.
MidHookSpec galaxy_offscreen_update_spec(unsigned char* base, const GalaxyOffscreenLayout& layout) noexcept;

// The entry's prepare (the entry is its only argument; callers read nothing it returns).
using GalaxyPrepare = void (*)(void* entry);
extern GalaxyPrepare original_galaxy_prepare;
void galaxy_prepare_entry(void* entry);

// Since start-up: due prepares skipped off screen, stale entries refreshed on coming back, due updates skipped.
std::uint64_t galaxy_offscreen_skipped() noexcept;
std::uint64_t galaxy_offscreen_refreshed() noexcept;
std::uint64_t galaxy_offscreen_updates_skipped() noexcept;
// Since start-up: due prepares made because the entry was on screen, and because the camera, view or viewport could not
// be read (counted as on screen). They tell a map that is all in view from an unreadable camera (the activity line).
std::uint64_t galaxy_offscreen_prepared_on_screen() noexcept;
std::uint64_t galaxy_offscreen_unreadable() noexcept;
// The stale set (tests).
bool galaxy_offscreen_is_stale(const void* entry) noexcept;
}
