#pragma once
#include <cstdint>

// Crash evidence (C-107). The 2026-11-29 player-path crash left nothing to read: Windows Error Reporting kept no dump
// and the game's own crash reporter wrote an empty folder. This writes the evidence itself, without admin rights.
//
// - A fault in the game or in this DLL (an access violation, an illegal instruction, a stack overflow, a divide by
//   zero) is caught at its first chance by a vectored handler, registered last so the features' own fence handlers
//   answer theirs first. The first one writes `stellaris_mt_crash.dmp` beside this DLL. The handler then lets the
//   exception go on to whoever handles it, so it never changes what the game does.
// - A heap corruption mimalloc reports (heap_swap_watch) writes `stellaris_mt_heap.dmp` once, and the game goes on.
// - Every event also adds a line to `stellaris_mt_crash.log`: what, where, the module and offset, and the registers.
//
// A dump is written by a thread of its own, started with the DLL, while the thread that faulted waits, so the dump
// shows that thread as it stood. It holds the threads' stacks, the memory they point at, this DLL's data (mimalloc's
// and the features' state) and the memory around every register of the faulting thread and around a reported block.
// Each kind is written once per game start; a later start replaces the files. Nothing here allocates on the engine's
// heap.
namespace smt {
// Starts the dump thread and the handler. `folder` is where the files go (with its trailing backslash).
bool install_crash_dump(const wchar_t* folder) noexcept;
// Adds one line to stellaris_mt_crash.log.
void crash_note(const char* line) noexcept;
// Writes stellaris_mt_<kind>.dmp now (once per kind), with the memory around `address` included when it is not 0.
// `kind` is "crash" or "heap".
void crash_dump_now(const char* kind, std::uintptr_t address) noexcept;
// Dumps written since install_crash_dump (diagnostics and tests).
unsigned crash_dumps_written() noexcept;
}
