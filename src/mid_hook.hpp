#pragma once
#include <cstddef>
#include <cstdint>

// Mid-routine hooks. A reviewed run of whole instructions in the middle of an engine routine becomes
// `jmp rel32` to a stub this DLL places within 2 GB of it (the rest of the run is int3). The stub saves every general
// register, the flags and xmm0-xmm5 into a MidContext, calls a C++ handler with it, writes the context back and
// continues at one of up to four reviewed addresses, the one the handler chose. The replaced instructions are not
// replayed: the handler does their work itself, on the context. That is what the code-patch table's 16-byte in-place
// patches and plain function hooks cannot express: jumping out of the middle of a routine into our code and back.
//
// The stub never uses `call`/`ret` to leave or enter the engine, so a hardware shadow stack sees nothing. It pushes the
// run's end address where a return address would be and registers unwind data for itself, so a stack walk from inside
// the handler passes through the stub into the engine routine as if the routine were at the site. That holds for a walk
// that unwinds frame by frame (RtlLookupFunctionEntry, RtlVirtualUnwind); RtlCaptureStackBackTrace stops at the stub,
// whose unwind data is registered at runtime (component_weights.cpp walks the stack itself for this). A run therefore must
// not move rsp (no push, pop or stack adjustment), which the discovery tool proves. Stubs are never
// freed: a thread may be about to run one when its site is restored.
//
// Safety comes from the same rules as the code-patch table (code_patch.hpp). The caller first checks the routine
// holding each site against its reviewed hash; apply_mid_hooks then writes every site with every other thread
// suspended, none of them inside a site (an instruction pointer at the first byte is fine), all or nothing, and only
// over the reviewed original bytes. The discovery tool proves for each site that the run is whole instructions and
// that no branch of the routine lands inside it.
namespace smt {
constexpr std::uint32_t mid_hook_min_length = 5, mid_hook_max_length = 16, mid_hook_max_continuations = 4;

// The registers at the site. gpr[] is indexed by the x64 register number (rax 0, rcx 1, rdx 2, rbx 3, rsp 4, rbp 5,
// rsi 6, rdi 7, r8..r15 8..15). The handler may change any of them except rsp, which is the engine's stack pointer at
// the site and is only reported. `continuation` (0 by default) picks where the engine resumes; a value at or past the
// hook's count resumes at continuation 0.
struct MidContext {
    enum Register : std::uint32_t { rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15 };
    std::uint64_t gpr[16];
    std::uint64_t rflags;
    std::uint32_t continuation;
    std::uint32_t reserved;
    alignas(16) std::uint8_t xmm[6][16];
};
static_assert(sizeof(MidContext) == 240, "the stub's offsets assume this layout");
static_assert(offsetof(MidContext, rflags) == 128 && offsetof(MidContext, continuation) == 136 && offsetof(MidContext, xmm) == 144,
              "the stub's offsets assume this layout");

// Runs on the engine's thread, inside the engine's routine, with the engine's locks held: it must not throw, block or
// re-enter the routine.
using MidHandler = void (*)(MidContext& context) noexcept;

struct MidHookSpec {
    unsigned char* site = nullptr;               // first byte of the replaced run
    std::uint32_t length = 0;                    // whole instructions, 5 to 16 bytes
    const std::uint8_t* original = nullptr;      // the reviewed bytes of the run
    MidHandler handler = nullptr;
    // Where the engine resumes. Entry 0 may be null, meaning site + length. `continuation_count` 0 means 1.
    const unsigned char* continuations[mid_hook_max_continuations]{};
    std::uint32_t continuation_count = 0;
};
struct MidHook {
    unsigned char* site = nullptr;
    std::uint32_t length = 0;
    std::uint8_t original[mid_hook_max_length]{};
    std::uint8_t patched[mid_hook_max_length]{};
    const unsigned char* stub = nullptr;
};

// Builds one stub per spec in one executable page near the sites and fills `out`. Nothing in the engine changes yet.
// False, with no stub in use, when a spec is malformed, its site does not hold its original bytes, the sites or the
// continuations lie too far apart for one page, or no memory is free within reach.
bool prepare_mid_hooks(const MidHookSpec* specs, std::size_t count, MidHook* out) noexcept;

// Writes the prepared sites (or, with `restore`, their original bytes back), by the code-patch table's rules.
bool apply_mid_hooks(const MidHook* hooks, std::size_t count, bool restore = false) noexcept;

// Stub bytes per hook and stubs per page (tests).
std::size_t mid_hook_stub_size(std::uint32_t continuation_count) noexcept;
}
