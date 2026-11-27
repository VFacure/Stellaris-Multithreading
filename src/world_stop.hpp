#pragma once
#include <cstdint>

// The world stop for the save watch (Melchior, M-67; save_split.hpp).
//
// A save watch window with the heap fence (country_write_watch.hpp, `save,heap`) makes almost every writable page of the
// process read-only for the length of one save section. A thread that stores into such a page trips the watch's
// handler and is let through. A system call that writes such a page does not trip: the kernel's write fails and the call
// returns an error. In the owner's sitting (2026-11-27, step C) that killed the game 14 sections into the save: Windows'
// CoreMessaging.dll, the input and window message plumbing, raised its fail-fast exception 0xE0464645, while the saving
// thread wrote `galactic_object`. The country windows (4,992 of them in the same run) never met it, because they run on
// the main thread inside the daily tick, which is not pumping input. A save is made while the player is clicking.
//
// So for the length of a save window, every other thread of the process is suspended: a thread that does not run makes
// no system call. SuspendThread only asks: a thread inside a system call (a file read, say) can finish it, writing user
// memory, before it stops, and GetThreadContext can return before then too. So the stop reads the system's thread list
// (NtQuerySystemInformation) until every suspended thread is waiting for the reason Suspended; a thread that is not
// there within 250 ms makes the stop let every thread go and try again (`settle_retries`). The stop is also careful about
// locks a suspended thread could hold that the saving thread needs next:
// - The heaps. Once the others are suspended, the stop's own thread (the watchdog, started before any stop, so it needs
//   no allocation then) takes and releases the lock of every heap of the process (GetProcessHeaps). If one does not
//   come within 100 ms, a suspended thread holds it: the stop lets every thread go and tries again. No heap lock is
//   ever held while threads are being suspended, so no lock order can deadlock.
// - The loader lock: a stop that finds another thread holding it lets every thread go and tries again.
// - A thread created while the stop was suspending the others: the thread list is read again until it holds no thread
//   the stop has not suspended. The list is read into memory of the stop's own (VirtualAlloc), so reading it takes no
//   heap lock.
// - Anything else (an engine lock, the watch's own lock): the watchdog resumes the world when the saving thread makes no
//   progress (its processor cycles stand still) for `stall_ms`, or when the window lasts longer than `deadline_ms`. The
//   window then goes on with the world running, still watched (the fence stays, so the evidence is whole), and
//   `resumed_early` counts it.
// After a few tries a stop is refused, and it stops nothing: the caller then runs the section without a window, so the
// section is never listed as watched.
namespace smt {
struct WorldStopTotals {
    std::uint64_t stops = 0;          // stops that suspended the rest of the process
    std::uint64_t refused = 0;        // stops refused after every try (nothing suspended)
    std::uint64_t settle_retries = 0; // tries given up because a suspended thread was not in its suspended wait in time
    std::uint64_t heap_retries = 0;   // tries given up because a suspended thread held a heap's lock
    std::uint64_t loader_retries = 0; // tries given up because another thread held the loader lock
    std::uint64_t list_failures = 0;  // stops refused because the thread list could not be read (or had no room)
    std::uint64_t probe_failures = 0; // stops refused because the heap probe stuck (the watchdog is then not used again)
    std::uint64_t still_appearing = 0;// stops refused because new threads kept appearing
    std::uint64_t resumed_early = 0;  // windows the watchdog resumed before they closed
    std::uint64_t last_list_failure = 0; // why the thread list last failed (world_stop.cpp, list_why), 0 if it never did
    std::uint64_t suspended = 0;      // threads suspended, over every stop
    std::uint64_t most_threads = 0;   // the most threads one stop suspended
};

// Suspends every thread of the process but the caller and the watchdog, and arms the watchdog on the caller. False when
// refused (nothing is then suspended), when a stop is already in place, or when the watchdog cannot be started.
bool stop_world() noexcept;
// Lets every suspended thread run again and disarms the watchdog. Safe to call twice, or after the watchdog resumed.
void resume_world() noexcept;
// Whether a stop is in place now.
bool world_stopped() noexcept;
WorldStopTotals world_stop_totals() noexcept;
// The watchdog's limits (milliseconds). The DLL keeps the defaults: 2 s without progress, 60 s per window.
void configure_world_stop(std::uint32_t stall_ms, std::uint32_t deadline_ms) noexcept;
}
