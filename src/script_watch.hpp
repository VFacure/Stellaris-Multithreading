#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include "settings_file.hpp"

// Feature2::script_watch: which mod's events cost the game most per day. Detection only: it changes nothing.
//
// The most common mod performance bug is script that runs every day on every planet or pop and changes nothing: an
// on_action firing an event, an event polled with a trigger that is almost always false, an immediate block repeating
// the same work. The engine runs every event through two routines (tools/script_watch.py proves both): its trigger
// (event, scope) -> bool, and its run (the immediate, option and after effects). On_actions act through the events they
// fire, so they show as those events; scripted effects and triggers run inside the event that calls them, so their
// cost is that event's.
//
// The watch times both routines per event: runs, and the time spent, with the time of other events started inside
// subtracted (so a chain is not counted twice). Every `every_days` game days it writes the events that cost most per
// day to stellaris_mt_script.log: the top `top` by time and by runs, each with the mod that defines it and its Workshop
// id. The mods come from an index of the playset's event files, read (never written) once at start-up on a background
// thread in the game's own read order (script_watch_mods.hpp); a report written before it is ready names ids only.
//
// What it cannot see: whether a run changed anything (that would need every effect's writes compared; not done), and
// script outside events (decisions, technologies, AI weights: the engine's own profiler names those, see
// PROFILING.md).
//
// Overhead: one time stamp pair and one table update per event run or trigger check (tests/script_watch_test.cpp
// measures it), and the report once per window.
namespace smt {

// Both routines are entered with the event's this in rcx; the event's id string sits at this+offset.
struct ScriptWatchWorld {
    std::int64_t (*day_key)(void* context);   // game_day_key: (epoch << 32) | (day + 1); 0 without a game
    void* context;
    void (*sink)(const char* line);           // nullptr: stellaris_mt_script.log beside the DLL
    std::ptrdiff_t trigger_name_offset;       // +0x20 (manifest)
    std::ptrdiff_t run_name_offset;           // -0x58 (manifest)
    // Who defines an event id: (id) -> mod name and Workshop id, or false when no file defines it. nullptr: no mod
    // column (tests).
    bool (*mod_of)(const char* event_id, std::string& mod, std::string& workshop_id);
    // True once mod_of can answer; nullptr means always. Until then a report names ids only and says so.
    bool (*mods_ready)();
};

using EventRoutine = std::uintptr_t (*)(void*, void*, void*, void*);
extern EventRoutine original_event_trigger;
extern EventRoutine original_event_run;
// The detours: the engine's arguments passed through unchanged, its result returned unchanged.
std::uintptr_t event_trigger_entry(void* event, void* scope, void* r8, void* r9);
std::uintptr_t event_run_entry(void* event, void* scope, void* r8, void* r9);

struct BuildAdapter;
// True when both engine routines the detours replace hold their reviewed bytes.
bool script_watch_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Forgets every count and window, and takes the settings and the world.
void configure_script_watch(const ScriptWatchSettings& settings, const ScriptWatchWorld& world) noexcept;
// Writes the report now if the current window is complete (the detours call it every few thousand events).
void script_watch_tick() noexcept;

// Counts since configure_script_watch (tests and diagnostics): every thread's tables added up.
struct ScriptWatchTotals {
    std::uint64_t events;          // distinct events seen
    std::uint64_t trigger_runs, run_runs;
    std::uint64_t reports;         // report windows written
    std::uint64_t overflow_runs;   // runs of events that found every table slot taken (counted, not named)
};
ScriptWatchTotals script_watch_totals() noexcept;
// The event id string an engine name object holds (an MSVC std::string), or "" when it does not look like one.
std::string script_watch_event_name(const void* name_object) noexcept;
}
