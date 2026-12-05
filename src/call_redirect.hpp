#pragma once
#include <cstddef>
#include <cstdint>

// Redirected virtual calls (tooltip_cache.hpp is the first user). A reviewed six-byte indirect call
// `call qword ptr [rax + disp32]` (FF 90 disp32) inside an engine routine becomes `call rel32 ; nop`, a direct call to
// a relay `jmp qword ptr [rip] ; dq function` that this DLL places within 2 GB of the site. The engine still makes a
// real call: the return address it pushes is site + 5, inside its own routine, so the routine's unwind data and a
// hardware shadow stack both see an ordinary call. The function receives the call's own registers and stack.
//
// Redirected direct calls (fleet_prefetch.hpp is the first user) work the same way: a reviewed five-byte `call rel32`
// (E8 rel32) to a known routine becomes `call rel32` to a relay near it that jumps to the function. Only the four
// displacement bytes change.
//
// The relays are never freed, because a thread may be about to run one when the sites are restored. The sites are
// written by apply_live_patches (code_patch.hpp): every other thread suspended, none inside a site, all or nothing.
namespace smt {
constexpr std::uint32_t call_redirect_length = 6, direct_call_length = 5;

struct CallSiteTarget { unsigned char* site; std::uint32_t slot_offset; const void* function; };
struct DirectCallTarget { unsigned char* site; const void* callee; const void* function; };
struct CallRedirect {
    unsigned char* site = nullptr;
    std::uint8_t original[call_redirect_length]{};
    std::uint8_t patched[call_redirect_length]{};
    std::uint32_t length = call_redirect_length;   // the bytes the site's write covers
};

// A fresh read-write page (0x1000 bytes) whose every byte lies within 2 GB of `target`: the free region nearest below
// it, else the nearest above it; nullptr when none is free. Shared with the mid-routine hooks (mid_hook.hpp).
unsigned char* allocate_code_page_near(std::uintptr_t target) noexcept;

// True when `site` holds `call qword ptr [rax + slot_offset]` with a 32-bit displacement.
bool is_indirect_call(const unsigned char* site, std::uint32_t slot_offset) noexcept;

// Writes one relay per target into executable memory near the sites and fills `out` with each site's before and after
// images. Nothing in the engine changes yet. False, with no relay in use, when a site does not hold its call, when the
// sites lie too far apart for one relay page, or when no memory is free within reach.
bool prepare_call_redirects(const CallSiteTarget* targets, std::size_t count, CallRedirect* out) noexcept;

// True when `site` holds `call rel32` whose target is `callee`.
bool is_direct_call(const unsigned char* site, const void* callee) noexcept;

// The same for direct calls: each site must hold `call rel32` to its callee. A site keeps its opcode and its length.
bool prepare_direct_call_redirects(const DirectCallTarget* targets, std::size_t count, CallRedirect* out) noexcept;

// Writes the prepared sites (or, with `restore`, their original bytes back).
bool apply_call_redirects(const CallRedirect* redirects, std::size_t count, bool restore = false) noexcept;
}
