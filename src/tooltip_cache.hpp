#pragma once
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "gui_cache.hpp"
#include <cstdint>

// Feature tooltip_cache (bit 2^26, the second agent; adopted from stellaris-perf by Yidhar, MIT: tooltip_cache).
// CTooltipManager::Update runs once a frame. It resets its static tooltip and asks for the content again: first the
// hovered GUI object's tooltip handler (GetToolTip, the handler's slot 0), then, when there is no handler or it has no
// tooltip, the idler's BuildToolTip (the map and what lies on it). The content is built from scratch every frame,
// shown or not, only to be compared with the text already on screen. A ship's tooltip writes out every component; a
// fleet's walks its ships.
//
// Both provider calls are six-byte virtual calls at one place each in Update, redirected to this file
// (call_redirect.hpp). The handler getter's call hands out a stand-in handler whose slot 0 is a function here; the
// idler's call comes here directly. Per call site, the cache keeps what the provider last wrote into the tooltip and
// what it returned, and gives that back to the same provider asked about the same object while nothing that could
// change the content has happened:
//   - no key or mouse button pressed or released since it was built, and none in the `settle_ms` before;
//   - the mouse where it was, as the engine reads it;
//   - the same game day, and the tooltip's texts the same length as they were when the provider was asked;
//   - at most `max_age_ms` of real time.
// The kept texts are written back with the engine's own CString assign, so the buffers stay the engine allocator's.
// Calls from any thread but the GUI thread (gui_cache.hpp), and every call outside a loaded game, ask the provider.
// Display only: while the game runs, a tooltip can be up to `max_age_ms` behind.
namespace smt {
using TooltipClock = std::uint64_t (*)();
// The mouse position as the engine itself reads it; false when there is no input device.
using TooltipCursor = bool (*)(std::int32_t* x, std::int32_t* y);

// True when Update, the assign and the reset hold exactly their reviewed bytes, and the three sites in Update are the
// six-byte virtual calls of the layout's slots.
bool tooltip_cache_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
void configure_tooltip_cache(const unsigned char* base, const WeeklyAiLayout& date, const TooltipCacheLayout& layout,
                             TooltipClock clock = nullptr, GuiInputSampler input = nullptr, TooltipCursor cursor = nullptr) noexcept;

// What the redirected sites call: the handler getter's site with the hovered object, the idler's site with
// (idler, hovered object or null, tooltip).
void* tooltip_handler_site(void* object);
bool tooltip_idler_site(void* idler, void* object, void* tip);

// Relays for both sites, `handler_site` and `idler_site` being the sites in the running image (base + the layout's).
bool prepare_tooltip_redirects(unsigned char* handler_site, unsigned char* idler_site, const TooltipCacheLayout& layout,
                               CallRedirect out[2]) noexcept;

std::uint64_t tooltip_cache_kept() noexcept;
std::uint64_t tooltip_cache_computed() noexcept;
std::uint64_t tooltip_cache_passed() noexcept;
}
