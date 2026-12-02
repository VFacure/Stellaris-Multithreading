#pragma once
#include <cstddef>
#include <cstdint>
#include "build_adapter.hpp"

// Feature2::combat_capture: a logging-only diagnostic (off by default) for battles on worker threads.
//
// Running the per-fleet combat step for separate systems at once needs every routine it reaches, and about 140 of its
// calls are virtual (plus about 120 through function pointers): a static walk cannot name their targets. This capture
// names them, and the globals the step writes, in a real battle.
//
// While the step runs (a detour around it, the outermost call only):
// - every reviewed indirect call site in the routines the step reaches (tools/combat_capture.py: the manifest's
//   combat_capture.sites) carries a one-byte int3. A vectored handler evaluates the site's operand on the trapping
//   thread's registers, records (site, target), and performs the call itself (it pushes the return address and jumps
//   to the target) or the tail jump. The byte goes back when the step returns, so calls outside the step cost nothing;
// - the executable's writable pages are read-only. A write traps: the handler records the storing instruction and the
//   address, opens the page for that one instruction (a single step) and closes it again.
//
// The game computes exactly what it would without the capture; it runs slower during battles. What it cannot see:
// - a call whose site is not in the list (a routine reached only through a virtual call): its targets feed the next
//   run's discovery (`--roots`), so each run reaches further;
// - a write by another thread to a page that is open for a single step at that moment;
// - a system call that writes a protected page fails instead of trapping (the step does no I/O).
// It refuses to start when the process uses hardware shadow stacks: an emulated call would desynchronise them.
//
// The log, beside the DLL, is stellaris_mt_combat_capture.jsonl, one JSON object per line:
//   {"kind":"start", ...}    the build, the step and the number of sites
//   {"kind":"call","site":"0x...","target":"0x...","image":true,"count":N}       a new (site, target) pair
//   {"kind":"write","ip":"0x...","address":"0x...","step_thread":true,"count":N}  a new (instruction, address) pair
//   {"kind":"totals", ...}    every 5 seconds of battle at most: steps, traps, pairs
// Addresses in the executable are RVAs ("image":true); others are absolute.
namespace smt {

// One reviewed site: build_adapter.hpp's CombatSite.
using CombatSiteSpec = CombatSite;


using CaptureSink = void (*)(const char* line);

// The capture's world: the image base and size, the sites (sorted by rva), the writable ranges to protect during the
// step, and where log lines go (nullptr: stellaris_mt_combat_capture.jsonl beside the DLL). False when a site's first
// byte is not the reviewed one, or the code pages cannot be made writable.
struct CaptureWritable { unsigned char* begin; std::size_t size; };
bool configure_combat_capture(unsigned char* image, std::size_t image_size, const CombatSiteSpec* sites, std::size_t count,
                              const CaptureWritable* writable, std::size_t writable_count, CaptureSink sink) noexcept;
// The executable's writable sections (from its own headers), up to `max`. Returns how many.
std::size_t writable_sections(unsigned char* image, CaptureWritable* out, std::size_t max) noexcept;
// Installs the vectored handler. False when hardware shadow stacks are on, or the handler cannot be added.
bool start_combat_capture() noexcept;
// Arms the sites and protects the writable ranges (the outermost step entry), and the reverse.
void arm_combat_capture() noexcept;
void disarm_combat_capture() noexcept;
// Writes the pairs not yet logged, and a totals line (`force`: now, else at most every 5 s).
void flush_combat_capture(bool force) noexcept;

using CombatStep = std::uintptr_t (*)(void*, void*, void*, void*);
extern CombatStep original_combat_step;
// The detour around the step: arms on the outermost entry, disarms on its return, then flushes if due.
std::uintptr_t combat_step_entry(void* a, void* b, void* c, void* d);

// The target a site's operand names on these registers (gpr[] by x64 number), for tests.
std::uint64_t combat_site_target(const CombatSiteSpec& site, const std::uint64_t (&gpr)[16], const unsigned char* image) noexcept;

struct CaptureTotals { std::uint64_t steps, call_traps, write_traps, call_pairs, write_pairs, unknown_traps; };
CaptureTotals combat_capture_totals() noexcept;

struct BuildAdapter;
// True when the step holds its reviewed bytes and every site its reviewed first byte.
bool combat_capture_matches(const unsigned char* base, const BuildAdapter& build) noexcept;
}
