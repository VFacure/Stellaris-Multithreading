#include "phase_clock_install.hpp"
#include "build_adapter.hpp"
#include "call_redirect.hpp"
#include "code_patch.hpp"
#include "MinHook.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace smt {
namespace {
constexpr std::size_t max_sites = 1024, max_pages = 16, page_size = 0x1000;
// The bytes the detour library may copy into an entry's trampoline (tools/hook_overlaps.py, PROLOGUE): a range this DLL
// wrote there would be copied with it and could not be put back.
constexpr std::size_t entry_prologue = 16;
constexpr std::int64_t rel32_reach = 0x7fff0000;

// Written by install_phase_clock before any span can run; the slots and thunks are never freed or moved.
const char* names[phase_clock_max_phases]{};
const char* subsystems[phase_clock_max_phases]{};
PhaseSlot entry_slots[phase_clock_max_phases]{};
PhaseSlot site_slots[max_sites]{};
std::uint8_t site_original[max_sites][4]{}, site_patched[max_sites][4]{};
LivePatch site_patches[max_sites]{};
std::size_t site_count = 0;
unsigned char* pages[max_pages]{};
std::size_t page_count = 0, page_used = page_size;

void say(ClockLineSink log, const char* format, ...) noexcept {
    if (!log) return;
    char line[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    log(line);
}

bool in_reach(const unsigned char* thunk, const unsigned char* site) noexcept {
    const std::int64_t distance = reinterpret_cast<std::intptr_t>(thunk) - reinterpret_cast<std::intptr_t>(site + 5);
    return distance > -rel32_reach && distance < rel32_reach;
}

// The next thunk's place: on the current page while it has room and lies within 2 GB of `site`, else a new page near
// the site. nullptr when no memory is free within reach.
// A new page is executable from the start: the detour library refuses a detour that is not executable memory
// (MH_CreateHook, MH_ERROR_NOT_EXECUTABLE), and an entry's detour is created as soon as its thunk is written. The end
// of the install takes the write right away (execute and read only).
unsigned char* next_thunk(const unsigned char* site) noexcept {
    if (page_count && page_used + phase_thunk_size <= page_size && in_reach(pages[page_count - 1] + page_used, site)) {
        unsigned char* at = pages[page_count - 1] + page_used;
        page_used += phase_thunk_size;
        return at;
    }
    if (page_count == max_pages) return nullptr;
    unsigned char* page = allocate_code_page_near(reinterpret_cast<std::uintptr_t>(site));
    DWORD old = 0;
    if (!page || !in_reach(page, site) || !VirtualProtect(page, page_size, PAGE_EXECUTE_READWRITE, &old)) {
        if (page) VirtualFree(page, 0, MEM_RELEASE);
        return nullptr;
    }
    pages[page_count++] = page;
    page_used = phase_thunk_size;
    return page;
}
}

bool install_phase_clock(unsigned char* base, const PhaseMapLayout& map, ClockDayReader day, ClockFileSink file,
                         ClockLineSink log, PhaseClockInstall& result) noexcept {
    result = {};
    if (!base || !map.phases || !map.count || map.count > phase_clock_max_phases) {
        say(log, "phase_clock: off: the build adapter has no phase map");
        return false;
    }
    std::size_t tick = map.count;
    for (std::size_t i = 0; i < map.count; ++i) {
        names[i] = map.phases[i].name;
        subsystems[i] = map.phases[i].subsystem;
        if (names[i] && !std::strcmp(names[i], "tick")) tick = i;
    }
    if (tick == map.count || !configure_phase_clock(names, subsystems, map.count, tick, day, file, log)) {
        say(log, "phase_clock: off: the phase map has no `tick`, a name the CSV cannot carry, or the CSV cannot be written");
        return false;
    }
    result.phases = map.count;
    // A fresh start: no site from an earlier install, and a new thunk page (an earlier install's pages are no longer
    // writable).
    site_count = 0;
    page_used = page_size;
    bool armed_here[phase_clock_max_phases]{};
    unsigned char* entries_made[phase_clock_max_phases]{};
    for (std::size_t i = 0; i < map.count; ++i) {
        const PhaseEntry& phase = map.phases[i];
        unsigned char* routine = base + phase.routine.rva;
        // The reviewed code, or the reviewed code beneath ranges this DLL wrote (a feature's runs or patches inside it).
        std::size_t ours = 0;
        if (!phase.routine.size || !reviewed_beneath_our_patches(routine, phase.routine.size, phase.routine.sha256, &ours)) {
            say(log, "phase_clock: %s left out: its routine is not the reviewed code", phase.name);
            continue;
        }
        if (ours) {
            ++result.routines_beneath;
            say(log, "phase_clock: %s: its routine holds %zu ranges this DLL wrote; the reviewed code beneath them", phase.name,
                ours);
        }
        const bool entry_owned = phase.entry_owner && *phase.entry_owner;
        const bool entry_written = our_ranges_in(routine, entry_prologue) != 0;
        if (!entry_owned && !entry_written) {
            unsigned char* thunk = next_thunk(routine);
            void* trampoline = nullptr;
            entry_slots[i] = PhaseSlot{nullptr, static_cast<std::uint32_t>(i), 0};
            if (!thunk) {
                say(log, "phase_clock: %s left out: no memory for its thunk", phase.name);
                continue;
            }
            write_phase_thunk(thunk, &entry_slots[i]);
            const MH_STATUS created = MH_CreateHook(routine, thunk, &trampoline);
            if (created != MH_OK) {
                say(log, "phase_clock: %s left out: its entry cannot be detoured (detour library status %d)", phase.name,
                    static_cast<int>(created));
                continue;
            }
            entry_slots[i].target = trampoline;
            if (MH_QueueEnableHook(routine) != MH_OK) {
                MH_RemoveHook(routine);
                say(log, "phase_clock: %s left out: its entry detour cannot be queued", phase.name);
                continue;
            }
            entries_made[i] = routine;
            armed_here[i] = true;
            mark_phase_armed(i);
            ++result.armed;
            ++result.entries;
            continue;
        }
        std::size_t kept = 0;
        for (std::size_t s = 0; s < phase.site_count; ++s) {
            const PhaseSite& site = phase.sites[s];
            unsigned char* at = base + site.rva;
            std::int32_t rel = 0;
            std::memcpy(&rel, at + 1, 4);
            std::size_t caller_ours = 0;
            const bool calls = site_count < max_sites && site.caller.size &&
                               reviewed_beneath_our_patches(base + site.caller.rva, site.caller.size, site.caller.sha256,
                                                            &caller_ours) &&
                               at[0] == 0xe8 && at + 5 + rel == routine && !our_ranges_in(at, 5);
            unsigned char* thunk = calls ? next_thunk(at) : nullptr;
            if (!thunk) {
                ++result.sites_left_out;
                continue;
            }
            if (caller_ours) ++result.callers_beneath;
            site_slots[site_count] = PhaseSlot{routine, static_cast<std::uint32_t>(i), 0};
            write_phase_thunk(thunk, &site_slots[site_count]);
            const std::int32_t redirected = static_cast<std::int32_t>(thunk - (at + 5));
            std::memcpy(site_original[site_count], at + 1, 4);
            std::memcpy(site_patched[site_count], &redirected, 4);
            site_patches[site_count] = LivePatch{at + 1, 4, site_original[site_count], site_patched[site_count]};
            ++site_count;
            ++kept;
        }
        if (!kept) {
            say(log, "phase_clock: %s left out: none of its %zu call sites holds the reviewed call (owned at the entry by %s)",
                phase.name, phase.site_count, entry_owned ? phase.entry_owner : "a range this DLL wrote");
            continue;
        }
        armed_here[i] = true;
        mark_phase_armed(i);
        ++result.armed;
        result.sites += kept;
    }
    for (std::size_t p = 0; p < page_count; ++p) {
        DWORD old = 0;
        VirtualProtect(pages[p], page_size, PAGE_EXECUTE_READ, &old);
        FlushInstructionCache(GetCurrentProcess(), pages[p], page_size);
    }
    char left_out[600] = "";
    std::size_t at = 0;
    for (std::size_t i = 0; i < map.count && at < sizeof left_out; ++i) {
        if (armed_here[i]) continue;
        const int n = std::snprintf(left_out + at, sizeof left_out - at, "%s%s", at ? ", " : "", map.phases[i].name);
        if (n > 0) at += static_cast<std::size_t>(n);
    }
    say(log, "phase_clock: %zu of %zu phases armed (%zu entry detours, %zu call sites; %zu sites left out); left out: %s; "
             "checked beneath this DLL's own patches: %zu routines, %zu callers; CSV beside this log",
        result.armed, result.phases, result.entries, result.sites, result.sites_left_out, at ? left_out : "none",
        result.routines_beneath, result.callers_beneath);
    // A day closes only at an entry of `tick`, and only the thread that enters it is timed: without its span the clock
    // would time nothing. Then it takes nothing back from the game and stays off.
    if (!armed_here[tick]) {
        for (unsigned char* routine : entries_made)
            if (routine) MH_RemoveHook(routine);
        site_count = 0;
        say(log, "phase_clock: off: `tick` has no span, so no game day can close");
        return false;
    }
    return true;
}

bool apply_phase_clock_sites(bool restore) noexcept {
    return !site_count || apply_live_patches(site_patches, site_count, restore);
}
}
