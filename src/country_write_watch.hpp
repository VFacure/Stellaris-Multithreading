#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Feature2::country_write_watch (Caspar): the diagnostic the country split waits for. It answers, from a running game,
// the question static analysis cannot: while one subtree of a country's daily update runs for country X, what does it
// touch that is not X's own?
//
// Each chosen candidate (a subtree of the country daily update, CountryWriteWatchLayout::candidates) is hooked. For
// the time one call runs, every other country's object and every watched global is protected: read-only, or, for the
// countries with `watch_reads`, inaccessible. An access that trips is logged, the page is opened for that one
// instruction (a single step), and protected again. When the call returns, every page gets its own protection back.
// The game computes exactly what it would without the watch; it only runs slower.
//
// What it cannot see, by construction:
// - pages the watched country shares with a neighbour stay open, so a neighbour's bytes on those pages are not
//   watched (countries sit side by side in arrays; the log's start line gives the country size);
// - memory a country owns outside its object (lists and maps it points to) is not watched;
// - while one thread steps over a page, another thread's access to that page passes unseen;
// - a system call that writes a watched page fails instead of tripping.
//
// The log is JSON, one object per line, beside the DLL (the path given to configure_country_write_watch):
//   start   the build's choice: candidates, reads, country size, globals;
//   trip    the first time a (candidate, access, target, offset, code address, thread kind) is seen, with the two
//           country ids, the address and the call chain; `key` numbers it;
//   count   how often a key was seen so far (written with each totals line, for keys that grew);
//   totals  calls, windows and trips so far.
// Code addresses are RVAs of the game executable ("0x7be83c"), or "module+0xoffset" outside it.
namespace smt {
// A candidate as the daily update calls it: up to four integer arguments, the first its country (plus the
// candidate's country_offset). tools/country_write_watch.py checks from the instructions that no candidate takes more.
using WatchedRoutine=std::uintptr_t(*)(void*,void*,void*,void*);
// MinHook fills the trampolines; entry i goes on candidate i.
extern WatchedRoutine original_watch_candidates[watch_candidate_capacity];
extern const WatchedRoutine watch_candidate_entries[watch_candidate_capacity];

// True when the daily update, the deleting destructor and every candidate hold their reviewed bytes.
bool country_write_watch_routines_match(const unsigned char* base,const CountryWriteWatchLayout& layout) noexcept;

// Binds the watch to the running image and opens the log. `choice` is StartConfig::write_watch. False when a
// candidate bit names no candidate, the log cannot be opened or the exception handler cannot be installed; nothing is
// watched then. Call once, before a candidate hook is enabled.
bool configure_country_write_watch(const unsigned char* base,std::uint32_t image_size,const WeeklyAiLayout& weekly,
                                   const CountryWriteWatchLayout& layout,std::uint32_t choice,const wchar_t* log_path) noexcept;

struct WatchTotals {
    std::uint64_t calls=0;             // candidate calls that reached a hook
    std::uint64_t windows=0;           // calls that were watched
    std::uint64_t unknown_callers=0;   // calls whose first argument did not lead to a registered country; not watched
    std::uint64_t nested=0;            // calls made while a window was open; not watched again
    std::uint64_t trips=0;             // accesses to a watched object, by the watched thread
    std::uint64_t bystander_trips=0;   // the same, by another thread
    std::uint64_t neighbour_trips=0;   // accesses to other bytes of a protected page; let through, not logged
    std::uint64_t distinct=0;          // keys in the log
    std::uint64_t dropped=0;           // trips not counted under a key because the key table was full
    std::uint64_t protect_failures=0;  // a page whose protection could not be changed
    std::uint64_t unwatched_objects=0; // registry entries left out of a window (not a country object, or no room)
};
WatchTotals country_write_watch_totals() noexcept;
// Writes the counts and totals lines now (the hooks write them every few hundred windows).
void flush_country_write_watch() noexcept;
}
