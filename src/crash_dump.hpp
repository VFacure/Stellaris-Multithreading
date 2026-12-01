#pragma once
#include <cstdint>

// Crash evidence. The 2026-11-29 player-path crash left nothing to read: Windows Error Reporting kept no dump
// and the game's own crash reporter wrote an empty folder. This writes the evidence itself, without admin rights.
//
// - A fault in the game or in this DLL (an access violation, an illegal instruction, a stack overflow, a divide by
//   zero) is caught at its first chance by a vectored handler, registered last so the features' own fence handlers
//   answer theirs first. The first one writes `stellaris_mt_crash.dmp` beside this DLL. The handler then lets the
//   exception go on to whoever handles it, so it never changes what the game does.
// - A heap corruption mimalloc reports (heap_swap_watch) writes `stellaris_mt_heap.dmp` once, and the game goes on.
// - Every event also adds a line to `stellaris_mt_crash.log`: what, where, the module and offset, and the registers.
//
// A dump is written by a thread of its own, started with the DLL, while the thread that faulted waits. It is a
// standard minidump (debuggers and tools read it) that this file writes itself, from reads of the process's own memory:
// no dbghelp, no thread suspended, nothing allocated by this file. Its directory and stream records come first, so a
// copy taken while it is written still reads. (With dbghelp's MiniDumpWriteDump, which is not meant to dump its own
// process, the modded boot crash froze the game with the dump's directory never written; an earlier change did not find which
// wait froze it.) The dump holds the faulting thread (its context and its stack), the
// exception, the module list with each module's debug record, the memory around every register of the faulting thread
// and around a reported block, and the writable data of the game and of this DLL (mimalloc's and the features' state).
// Each kind is written once per game start; a later start replaces the files.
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
