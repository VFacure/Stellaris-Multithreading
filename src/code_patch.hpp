#pragma once
#include "build_adapter.hpp"
#include <cstddef>
#include <cstdint>

// Reviewed in-place code patches: a few bytes of engine code replaced by equivalent cheaper bytes, each behind its
// own feature bit (fleet_parallel_grain, combat_no_copy, ...). The patch table comes from the build manifest
// ("code_patches"); every entry names the whole routine that holds its site, and the DLL writes a patch only when
// that routine holds exactly its reviewed bytes.
//
// Writing code that other threads may be running needs care. apply_code_patches suspends every other thread of the
// process, checks that none of them is stopped inside a patched byte range (an instruction pointer at the first byte
// is fine: the new instruction starts there), writes, flushes the instruction cache and resumes. If a thread sits
// inside a range it retries a few times, then gives up and writes nothing.
namespace smt {
// True when every patch of a requested feature sits in a routine that holds its reviewed bytes, in executable memory,
// with the reviewed original bytes at the site. Patches of features not in `features` are not looked at.
bool code_patches_match(const unsigned char* base, const BuildAdapter& build, std::uint64_t features) noexcept;

// Writes the patched bytes of every requested feature's patches (or, with `restore`, the original bytes back).
// All or nothing: on any failure, everything already written is put back. False when a thread stays inside a range,
// when the bytes at a site are neither the expected before- nor after-image, or on a system error.
bool apply_code_patches(unsigned char* base, const BuildAdapter& build, std::uint64_t features, bool restore = false) noexcept;

// How many patch writes were refused because another thread was inside a patched range (tests and diagnostics).
std::uint32_t code_patch_thread_conflicts() noexcept;

// How many of one feature's reviewed patch sites hold its patched bytes now, and how many hold anything else: the
// activity summary's evidence that a patch is still in the engine's code (feature_activity.hpp).
struct PatchSites { std::uint32_t patched = 0, other = 0; };
PatchSites code_patch_sites(const unsigned char* base, const BuildAdapter& build, std::uint64_t feature) noexcept;

// A patch at an absolute address whose bytes are known only at start-up (call_redirect.hpp builds them). Written by
// the same rules as the reviewed patches: every other thread suspended, none inside a patched range, all or nothing.
// A live patch may be longer than a reviewed one: up to live_patch_max_bytes (a routine's body rewritten in place).
constexpr std::size_t live_patch_max_bytes = 512;
static_assert(code_patch_max_bytes <= live_patch_max_bytes, "the reviewed patches are written as live patches");
struct LivePatch { unsigned char* at; std::uint32_t length; const std::uint8_t* original; const std::uint8_t* patched; };
bool apply_live_patches(const LivePatch* patches, std::size_t count, bool restore = false) noexcept;

// Every range this DLL writes into code goes through apply_live_patches: the reviewed patches, the mid-routine runs
// (mid_hook.hpp), the call redirects (call_redirect.hpp), the numeric and square-root patches, the clock's call sites.
// Each one written and not yet put back is recorded there, with both images.
//
// A routine holding some of them is still its reviewed code when every one of them still holds the after-image this
// DLL wrote, and putting their before-images back gives the reviewed hash. That is the check below. A third party's
// byte anywhere in the routine, ours included, still fails it. The subsystem clock checks its routines and their callers
// this way (phase_clock_install.cpp), so whatever order the features install in, a span is never refused for bytes
// this DLL wrote. `ours` (optional) receives how many recorded ranges lie in the routine.
bool reviewed_beneath_our_patches(const void* address, std::size_t size, const char* digest,
                                  std::size_t* ours = nullptr) noexcept;
// How many recorded ranges overlap [address, address + size).
std::size_t our_ranges_in(const void* address, std::size_t size) noexcept;
}
