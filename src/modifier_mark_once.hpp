#pragma once
#include "build_adapter.hpp"
#include "code_patch.hpp"
#include <cstddef>
#include <cstdint>

// Feature modifier_mark_once (second mask word, bit 12): the modifier definitions' "in use" mark is stored only when it
// is not already set (research/Offload Framework.md, *The modifier flush's wait, and the definitions' mark*).
//
// The engine keeps one 0xb0-byte record per modifier definition in a global array. Five routines that add a modifier to
// a running sum (four of them run on every engine thread in the modifier flush's parallel passes) end with
// `or dword ptr [definitions + index * 0xb0 + 0xa8], 0x20000000`: they mark the definition as used. The mark is set
// the first time and stays set, so nearly every later `or` writes back the value already there; yet each one dirties
// the definition's cache line, which every other core reads (its mask at +0x9c, in the same line) for the same pass. In
// bench run O about 90 of the flush body's 223 samples wait right after those reads.
//
// Each site's 11 bytes become a jump to a thunk: `test` the same dword for the same bit; if it is set, go on; else run
// the engine's own `or`; then jump back after the site. Memory ends exactly as the engine leaves it: when the bit is
// clear the engine's store runs, and when it is set the engine's store would have written back the value already there.
// (The engine's `or` has no lock prefix: when another thread changes another bit of that dword at the same moment, the
// engine's store may drop that change, and the thunk's skip cannot; both are outcomes the engine already allows.) The
// thunk touches no register, and tools/modifier_mark_once.py proves on both builds that every flag the `or` set is
// written again before anything reads it, after each site.
namespace smt {
// One site: the 11 bytes `81 8c <sib> a8 00 00 00 00 00 00 20` at `site`, inside `routine`.
constexpr std::size_t modifier_mark_site_length = 11;
constexpr std::size_t modifier_mark_thunk_length = 11 + 2 + 11 + 5;   // test, jnz, the engine's or, jmp back
inline constexpr std::uint8_t modifier_mark_bytes[11] = {0x81, 0x8c, 0x00, 0xa8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20};

// True when every site's routine holds its reviewed bytes (read beneath this DLL's own patches: features that install
// first may write inside these routines) and every site holds the reviewed `or` with its SIB, written by nobody else.
bool modifier_mark_sites_match(const unsigned char* base, const ModifierMarkLayout& layout) noexcept;
// Writes one thunk per site into executable memory within 2 GB of the image and fills `out` with each site's before and
// after images (`jmp rel32 thunk` and six `nop`s over the 11 bytes). Nothing in the engine changes yet. Returns the
// count, or 0.
std::size_t prepare_modifier_mark(const unsigned char* base, const ModifierMarkLayout& layout, LivePatch* out,
                                  std::size_t capacity) noexcept;
// The thunk for one site with SIB byte `sib`, at `thunk` (absolute), jumping back to `back`. `out` needs
// modifier_mark_thunk_length bytes; returns the length. Exposed for the tests.
std::size_t build_modifier_mark_thunk(unsigned char* out, std::uintptr_t thunk, std::uint8_t sib, std::uintptr_t back) noexcept;
}
