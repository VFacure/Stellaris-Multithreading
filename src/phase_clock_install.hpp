#pragma once
#include "phase_clock.hpp"
#include <cstddef>

// Installing the per-subsystem clock (phase_clock.hpp) on the running game from the build adapter's phase map.
//
// It runs after every other feature is in place, so it sees the code they left. For each phase:
// - the phase routine must still hold its reviewed bytes, or hold them beneath ranges this DLL wrote (a feature's
//   mid-routine runs or patches: code_patch.hpp's reviewed_beneath_our_patches), whatever order they were written in;
// - no feature owns its entry (`entry_owner` empty) and no range this DLL wrote lies in its first 16 bytes: a detour on
//   the entry, queued with the detour library's queue (MH_ApplyQueued enables it with the others);
// - else every call site: the caller must hold its reviewed bytes by the same rule, and the site must still be
//   `call rel32` to the routine with no range of ours on it; the site's call is redirected to a thunk within 2 GB of it.
//   apply_phase_clock_sites writes them.
// A phase that keeps no span is left out with a log line, and its CSV cells stay empty; the rest still run.
namespace smt {
struct PhaseMapLayout;
// routines_beneath: phases whose routine holds ranges this DLL wrote; callers_beneath: kept sites whose caller does.
struct PhaseClockInstall {
    std::size_t phases = 0, armed = 0, entries = 0, sites = 0, sites_left_out = 0, routines_beneath = 0, callers_beneath = 0;
};

bool install_phase_clock(unsigned char* base, const PhaseMapLayout& map, ClockDayReader day, ClockFileSink file,
                         ClockLineSink log, PhaseClockInstall& result) noexcept;
// Writes the prepared site redirects, all or none (code_patch.hpp's live patches), or with `restore` the original calls.
bool apply_phase_clock_sites(bool restore = false) noexcept;
}
