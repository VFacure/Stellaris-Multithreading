#pragma once
#include "build_adapter.hpp"
#include "code_patch.hpp"
#include <cstddef>
#include <cstdint>

// Feature inline_id_scan (second mask word, bit 10): the engine's inlined id searches, four ids per step.
//
// The engine inlines "the first slot holding this id" as one loop, in its modifier lookups (the strike craft pass's
// modifier sum 4.6.1 0x91c9b0, the AI and script lookups under 0x464440) and elsewhere:
//
//   LOOP: movsxd D, I ; cmp dword ptr [A + D*4], K ; je FOUND ; inc I ; cmp I, N ; jl LOOP
//   EXIT:
//
// A do-while over the slots from I: one id per step. On bench run O, 28 of these loops had samples, 6.5 ms a game day on
// the main thread alone, and the strike craft modifier sum's loop was about a seventh of that pass's work on the worker
// threads (research/Offload Framework.md).
//
// The feature writes a jump at LOOP (over the movsxd and the compare) to a thunk built for the site from the loop's own
// instruction bytes (copied from the game after the routine's hash check):
// - it compares slot I and steps once, as the loop does (so a slot at or past N on entry is read as the loop reads it);
// - with eight or more slots left it scans four at a time with SSE2 (pcmpeqd, then the first match's lane), reading
//   only slots below N; xmm0 and xmm1 are saved below a moved stack pointer and put back whole;
// - the rest one slot per step with the loop's own bytes.
// Every exit runs the loop's own compare on its final slot: at FOUND, I and D hold the first slot holding K and the flags
// are that compare's; at EXIT, I = N, D = N - 1 sign-extended and the flags are those of `cmp I, N`. So every general
// register, xmm register and flag leaves the thunk as it leaves the loop; the cap and everything after FOUND stay the
// engine's. tools/inline_id_scan.py finds every site by its exact shape on both builds and refuses any other;
// tests/inline_id_scan_test.cpp runs each site's loop and its thunk on the same arrays and compares every register and
// flag at both exits.
namespace smt {
// True when every site's routine holds its reviewed bytes beneath this DLL's own patches, none of them lies in a loop
// (its bytes are copied into the thunk), and each loop's je, inc, count compare and jl are where the layout says.
bool id_scan_sites_match(const unsigned char* base, const IdScanLayout& layout) noexcept;
// Writes one thunk per site into executable memory within 2 GB of the image and fills `out` with each site's before and
// after images (`jmp rel32 thunk` and int3 over the movsxd and the compare). Nothing in the engine changes yet. Returns
// the number of patches, 0 on any failure.
std::size_t prepare_id_scan_patches(const unsigned char* base, const IdScanLayout& layout, LivePatch* out,
                                    std::size_t capacity) noexcept;
// The thunk for one site at `thunk` (absolute), from the loop's bytes at `loop` (the game's), jumping to `found` and
// `exit`. With `counter` (64 shards of 64 bytes), the thunk first adds 1 to its calling thread's shard, chosen as the
// activity summary chooses (feature_activity.hpp): it uses D, which the loop's movsxd writes next, and the flags, which
// its compare writes next, so nothing the loop leaves changes. Returns its length; `out` needs id_scan_thunk_max bytes.
// Exposed for the tests.
inline constexpr std::size_t id_scan_thunk_max = 288;
std::size_t build_id_scan_thunk(unsigned char* out, std::uintptr_t thunk, const unsigned char* loop, const IdScanSite& site,
                                std::uintptr_t found, std::uintptr_t exit, const void* counter = nullptr) noexcept;
// How many searches the counted sites ran since the patches were written: 0, the strike craft pass's modifier sum; 1,
// the AI's and the scripts' lookup (the layout's `counted`). An add that races another thread on its shard may be lost.
std::uint64_t id_scan_hits(std::size_t which) noexcept;
}
