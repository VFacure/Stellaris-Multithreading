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
// With `watch_heap` (A7) a window also fences the rest of the process's writable memory: every committed private
// read-write region (the heaps, and every other plain allocation) and the executable's writable image pages. Thread
// stacks, thread environment blocks, the process environment block and the watched country's own pages stay open.
// A write there is logged as `image` (the executable's data, keyed by its RVA) or `heap` (keyed by the storing
// instruction). Blocks the watched run allocates itself, through the executable's _malloc_base, _calloc_base and
// _realloc_base, are its own: a write into one is counted as `own` and keyed by the storing instruction, so a
// temporary the run builds does not read as a shared write. Its limits, beside the ones above:
// - memory the country owned before the window (its lists, maps and strings) is heap like any other block, so a write
//   there reads as `heap`; the call chain and the storing instruction tell them apart;
// - allocations made another way (VirtualAlloc, a DLL's own heap) are not the run's own;
// - a system call that writes a fenced page fails instead of tripping: an I/O completed during a window could lose its
//   status block. A window lasts one candidate call, but a game that reports a read error during the run should be
//   run again without `heap`;
// - each window walks the address space twice (fence and restore), which costs milliseconds; the totals line counts
//   the regions fenced and the time spent.
// What a country owns outside its object is named by the build (C-104, country_owned.hpp): before the run starts, the
// window reads the objects the subject's lists name for this candidate (a project, a situation) and the watching
// thread's own scratch pool of the executable (WatchThreadScratch: every script trigger borrows its buffers from the
// calling thread's pool), and a write into them is counted as `owned`, keyed by the storing instruction. An object a
// list of another country names too is nobody's own: it stays heap, and `owned_contested` counts it.
// A region the system will not protect (VirtualProtect refuses it when the fence goes up) is a hole in the fence, not a
// failure: nothing was changed there. Each such allocation is logged once as an `unfenced` line (address, size,
// protection, type and the system's error) and is skipped from then on; `unfenced_regions` and `unfenced_bytes` count
// them. `protect_failures` stays for what does matter: a watched object's page that would not protect, a page whose
// protection could not be given back, and a full span table.
//
// The log is JSON, one object per line, beside the DLL (the path given to configure_country_write_watch):
//   start   the build's choice: candidates, reads, country size, globals;
//   trip    the first time a (candidate, access, target, offset, code address, thread kind) is seen, with the two
//           country ids, the address and the call chain; `key` numbers it;
//   count   how often a key was seen so far (written with each totals line, for keys that grew);
//   unfenced an allocation the heap fence could not protect, once;
//   totals  calls, windows and trips so far, and `candidate_windows`, the windows of each candidate of the build's
//           list by name (I9: a candidate whose hook never opened a window has no verdict, however clean it reads).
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
    std::uint64_t candidate_windows[watch_candidate_capacity]{}; // the same, per candidate of the layout (not the save's)
    std::uint64_t unknown_callers=0;   // calls whose first argument did not lead to a registered country; not watched
    std::uint64_t nested=0;            // calls made while a window was open; not watched again
    std::uint64_t trips=0;             // accesses to a watched object, by the watched thread
    std::uint64_t bystander_trips=0;   // the same, by another thread
    std::uint64_t neighbour_trips=0;   // accesses to other bytes of a protected page; let through, not logged
    std::uint64_t distinct=0;          // keys in the log
    std::uint64_t dropped=0;           // trips not counted under a key because the key table was full
    std::uint64_t protect_failures=0;  // a page whose protection could not be changed
    std::uint64_t unwatched_objects=0; // registry entries left out of a window (not a country object, or no room)
    // watch_heap only.
    std::uint64_t image_trips=0;       // writes by the watched thread into the executable's own data
    std::uint64_t heap_trips=0;        // writes by the watched thread into heap memory that is not its own
    std::uint64_t own_trips=0;         // writes by the watched thread into blocks it allocated in the window
    std::uint64_t own_overflow=0;      // allocations of a window beyond the table; their blocks read as heap
    std::uint64_t fenced_regions=0;    // regions fenced over all windows
    std::uint64_t fence_microseconds=0;// time spent fencing and restoring them
    std::uint64_t owned_trips=0;       // writes by the watched thread into memory its window found owned (C-104)
    std::uint64_t owned_objects=0;     // blocks found owned, over all windows
    std::uint64_t owned_contested=0;   // objects the subject's lists name that another country's lists name too
    std::uint64_t owned_unresolved=0;  // list entries that named no object: a day the projects piece would not split
    std::uint64_t unfenced_regions=0;  // allocations the system would not protect: holes in the fence, each logged
    std::uint64_t unfenced_bytes=0;    // their size
};
WatchTotals country_write_watch_totals() noexcept;

// watch_heap: the executable's C runtime allocation routines, hooked by the DLL in that mode only (the same routines
// mimalloc_heap hooks, which the DLL refuses beside it). Each calls the engine's routine and, inside a window, on the
// watched thread, records the block as the run's own (free_base forgets it).
using WatchMallocBase=void*(*)(std::size_t);
using WatchCallocBase=void*(*)(std::size_t,std::size_t);
using WatchReallocBase=void*(*)(void*,std::size_t);
using WatchFreeBase=void(*)(void*);
extern WatchMallocBase original_watch_malloc;
extern WatchCallocBase original_watch_calloc;
extern WatchReallocBase original_watch_realloc;
extern WatchFreeBase original_watch_free;
void* watch_malloc_entry(std::size_t size);
void* watch_calloc_entry(std::size_t count,std::size_t size);
void* watch_realloc_entry(void* block,std::size_t size);
void watch_free_entry(void* block);
// Writes the counts and totals lines now (the hooks write them every few hundred windows).
void flush_country_write_watch() noexcept;

// The save watch (Melchior, M-65; the choice word `save`, save_split.hpp): a window around one section of the
// gamestate writer. It has no subject country: every country and watched global is protected, and with `heap` the rest
// of the writable memory too, except `own`, the section's output (its writer, the memory file, the blob and its
// storage), which stays open page by page. A trip is logged under the candidate "save", with the section's key and
// site. Limits beside the ones above: bytes of other objects on an own range's pages are not watched, and the writer
// usually lives on the saving thread's stack, which stays open anyway.
struct WatchOwnRange { const void* begin; std::size_t size; };
// Names the sections for the log. Call once, after configure_country_write_watch, before a section hook runs.
void configure_save_watch(const SaveSection* sections, std::size_t count) noexcept;
// Opens the window for section `section`. False when no save watch is configured, a window is open, `section` is out of
// range or there are more than four own ranges: the caller then runs the section unwatched. Close only after a true open.
bool open_section_window(std::size_t section, const WatchOwnRange* own, std::size_t own_count) noexcept;
void close_section_window() noexcept;
}
