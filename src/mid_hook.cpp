#include "mid_hook.hpp"
#include "call_redirect.hpp"
#include "code_patch.hpp"
#include "build_guard.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstring>
#include <initializer_list>

namespace smt {
namespace {
constexpr std::size_t page_size = 0x1000;
constexpr std::uint32_t context_at = 32;                       // the handler's shadow space sits below the context
constexpr std::uint32_t frame_size = context_at + sizeof(MidContext);
constexpr std::uint32_t function_begin = 13;                   // after the pushed site address
constexpr std::uint32_t prolog_size = 5;                       // pushfq ; push rbp ; mov rbp,rsp
constexpr std::size_t unwind_size = 12;                        // UNWIND_INFO with three codes, padded to four
constexpr std::size_t table_entry_size = sizeof(RUNTIME_FUNCTION);

bool reaches(const void* from_end, const void* to) noexcept {
    const auto distance = reinterpret_cast<std::intptr_t>(to) - reinterpret_cast<std::intptr_t>(from_end);
    return distance >= INT32_MIN && distance <= INT32_MAX;
}

class Emitter {
public:
    explicit Emitter(unsigned char* at) : at_(at), p_(at) {}
    void bytes(std::initializer_list<std::uint8_t> list) { for (auto b : list) *p_++ = b; }
    void u32(std::uint32_t v) { std::memcpy(p_, &v, 4); p_ += 4; }
    void u64(std::uint64_t v) { std::memcpy(p_, &v, 8); p_ += 8; }
    // mov [rsp + disp32], reg   /   mov reg, [rsp + disp32]
    void store(std::uint32_t reg, std::uint32_t disp) { bytes({rex(reg), 0x89, modrm(reg)}); bytes({0x24}); u32(disp); }
    void load(std::uint32_t reg, std::uint32_t disp) { bytes({rex(reg), 0x8b, modrm(reg)}); bytes({0x24}); u32(disp); }
    // movdqa [rsp + disp32], xmmN   /   movdqa xmmN, [rsp + disp32]   (N < 8)
    void store_xmm(std::uint32_t n, std::uint32_t disp) { bytes({0x66, 0x0f, 0x7f, modrm(n), 0x24}); u32(disp); }
    void load_xmm(std::uint32_t n, std::uint32_t disp) { bytes({0x66, 0x0f, 0x6f, modrm(n), 0x24}); u32(disp); }
    // jmp rel32 / je rel32 to an absolute address
    void jump(const unsigned char* to) { bytes({0xe9}); rel32(to); }
    unsigned char* je_placeholder() { bytes({0x0f, 0x84}); unsigned char* at = p_; u32(0); return at; }
    void rel32(const unsigned char* to) { const auto rel = static_cast<std::int32_t>(to - (p_ + 4)); u32(static_cast<std::uint32_t>(rel)); }
    unsigned char* here() const { return p_; }
    std::size_t size() const { return static_cast<std::size_t>(p_ - at_); }
private:
    static std::uint8_t rex(std::uint32_t reg) { return static_cast<std::uint8_t>(0x48 | (reg >= 8 ? 4 : 0)); }
    static std::uint8_t modrm(std::uint32_t reg) { return static_cast<std::uint8_t>(0x84 | ((reg & 7) << 3)); }
    unsigned char* at_;
    unsigned char* p_;
};

std::uint32_t continuations_of(const MidHookSpec& spec) noexcept { return spec.continuation_count ? spec.continuation_count : 1; }

const unsigned char* continuation(const MidHookSpec& spec, std::uint32_t k) noexcept {
    if (k == 0 && !spec.continuations[0]) return spec.site + spec.length;
    return spec.continuations[k];
}

bool well_formed(const MidHookSpec& spec) noexcept {
    if (!spec.site || !spec.original || !spec.handler || spec.length < mid_hook_min_length || spec.length > mid_hook_max_length ||
        spec.continuation_count > mid_hook_max_continuations || std::memcmp(spec.site, spec.original, spec.length) != 0)
        return false;
    for (std::uint32_t k = 0; k < continuations_of(spec); ++k) {
        const unsigned char* to = continuation(spec, k);
        // A continuation inside the replaced run would land on int3.
        if (!to || (to > spec.site && to < spec.site + spec.length)) return false;
    }
    return true;
}

// The routine's instruction pointer a stack walk is shown for the stub's caller frame: the end of the run. The frame
// there is the frame at the site (a run never moves rsp), and unlike the site, which now holds `jmp rel32`, it is not
// read as an epilogue. When the next instruction could start one (pop, add/lea rsp, ret, jmp), the site is shown
// instead: the hook works the same, only a walk through it stops early.
const unsigned char* presented_pc(const MidHookSpec& spec) noexcept {
    const unsigned char* end = spec.site + spec.length;
    const unsigned char b0 = end[0], b1 = end[1], b2 = end[2];
    const bool rex = (b0 & 0xf0) == 0x40;
    const unsigned char op = rex ? b1 : b0;
    const bool epilogue_like = op == 0xc3 || op == 0xc2 || op == 0xe9 || op == 0xeb || (op >= 0x58 && op <= 0x5f) ||
                               (b0 == 0xf3 && b1 == 0xc3) || (rex && (b1 == 0x83 || b1 == 0x81 || b1 == 0x8d) && (b2 & 0x07) == 0x04) ||
                               (rex && b1 == 0xff);
    return epilogue_like ? spec.site : end;
}

// Writes one stub at `at`; returns its size. The layout is described in mid_hook.hpp; offsets are MidContext's.
std::size_t emit_stub(unsigned char* at, const MidHookSpec& spec) {
    Emitter e(at);
    const auto site = reinterpret_cast<std::uint64_t>(presented_pc(spec));
    e.bytes({0x68}); e.u32(static_cast<std::uint32_t>(site));                 // push imm32 (the routine's pc, low half)
    e.bytes({0xc7, 0x44, 0x24, 0x04}); e.u32(static_cast<std::uint32_t>(site >> 32));  // mov dword [rsp+4], high half
    e.bytes({0x9c});                                                          // pushfq
    e.bytes({0x55});                                                          // push rbp
    e.bytes({0x48, 0x89, 0xe5});                                              // mov rbp, rsp
    e.bytes({0x48, 0x83, 0xe4, 0xf0});                                        // and rsp, -16
    e.bytes({0x48, 0x81, 0xec}); e.u32(frame_size);                          // sub rsp, frame
    for (std::uint32_t reg = 0; reg < 16; ++reg)
        if (reg != MidContext::rsp && reg != MidContext::rbp) e.store(reg, context_at + 8 * reg);
    for (std::uint32_t n = 0; n < 6; ++n) e.store_xmm(n, context_at + offsetof(MidContext, xmm) + 16 * n);
    e.bytes({0x48, 0x8b, 0x45, 0x00}); e.store(0, context_at + 8 * MidContext::rbp);          // mov rax,[rbp]: engine rbp
    e.bytes({0x48, 0x8d, 0x45, 0x18}); e.store(0, context_at + 8 * MidContext::rsp);          // lea rax,[rbp+24]: engine rsp
    e.bytes({0x48, 0x8b, 0x45, 0x08}); e.store(0, context_at + offsetof(MidContext, rflags)); // mov rax,[rbp+8]: flags
    e.bytes({0xc7, 0x84, 0x24}); e.u32(context_at + offsetof(MidContext, continuation)); e.u32(0);  // continuation = 0
    e.bytes({0xfc});                                                          // cld: the ABI's direction flag for a call
    e.bytes({0x48, 0x8d, 0x4c, 0x24, static_cast<std::uint8_t>(context_at)});  // lea rcx,[rsp+context]
    e.bytes({0x48, 0xb8}); e.u64(reinterpret_cast<std::uint64_t>(spec.handler));  // mov rax, handler
    e.bytes({0xff, 0xd0});                                                    // call rax
    e.load(0, context_at + offsetof(MidContext, rflags)); e.bytes({0x48, 0x89, 0x45, 0x08});  // [rbp+8] = flags
    e.load(0, context_at + 8 * MidContext::rbp); e.bytes({0x48, 0x89, 0x45, 0x00});           // [rbp] = engine rbp
    for (std::uint32_t n = 0; n < 6; ++n) e.load_xmm(n, context_at + offsetof(MidContext, xmm) + 16 * n);
    for (std::uint32_t reg = 1; reg < 16; ++reg)
        if (reg != MidContext::rsp && reg != MidContext::rbp) e.load(reg, context_at + 8 * reg);
    // Pick the tail with flags of our own; every tail restores rax, the frame and the engine's flags, then jumps.
    const std::uint32_t count = continuations_of(spec);
    unsigned char* branches[mid_hook_max_continuations]{};
    for (std::uint32_t k = 1; k < count; ++k) {
        e.bytes({0x81, 0xbc, 0x24}); e.u32(context_at + offsetof(MidContext, continuation)); e.u32(k);  // cmp dword [..], k
        branches[k] = e.je_placeholder();
    }
    for (std::uint32_t k = 0; k < count; ++k) {
        if (k) { const auto rel = static_cast<std::int32_t>(e.here() - (branches[k] + 4)); std::memcpy(branches[k], &rel, 4); }
        e.load(0, context_at + 8 * MidContext::rax);                         // mov rax,[context.rax]
        e.bytes({0x48, 0x89, 0xec});                                          // mov rsp, rbp
        e.bytes({0x5d});                                                      // pop rbp
        e.bytes({0x9d});                                                      // popfq
        e.bytes({0x48, 0x8d, 0x64, 0x24, 0x08});                              // lea rsp,[rsp+8]: drop the site address
        e.jump(continuation(spec, k));                                        // jmp continuation k
    }
    return e.size();
}

// UNWIND_INFO for the stub's frame: version 1, the three-step prolog, rbp as the frame register at offset 0.
void emit_unwind(unsigned char* at) {
    const std::uint8_t info[unwind_size] = {
        0x01, prolog_size, 3, 0x05,
        5, 0x03,          // at 5: UWOP_SET_FPREG
        2, 0x50,          // at 2: UWOP_PUSH_NONVOL rbp
        1, 0x02,          // at 1: UWOP_ALLOC_SMALL 8 (the pushed flags)
        0, 0};
    std::memcpy(at, info, sizeof info);
}
}

std::size_t mid_hook_stub_size(std::uint32_t continuation_count) noexcept {
    MidHookSpec spec;
    static const std::uint8_t dummy[mid_hook_max_length]{};
    spec.site = const_cast<unsigned char*>(dummy);
    spec.length = mid_hook_min_length;
    spec.handler = [](MidContext&) noexcept {};
    spec.continuation_count = continuation_count ? continuation_count : 1;
    for (auto& c : spec.continuations) c = dummy;
    unsigned char scratch[1024];
    return emit_stub(scratch, spec);
}

bool prepare_mid_hooks(const MidHookSpec* specs, std::size_t count, MidHook* out) noexcept {
    if (!count) return false;
    std::size_t stubs = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (!well_formed(specs[i])) {
            note_failure("mid-routine hook", specs[i].site, "its run is not well formed (length, bytes or continuations)");
            return false;
        }
        stubs += (mid_hook_stub_size(continuations_of(specs[i])) + 15) & ~std::size_t{15};
    }
    const std::size_t tables = count * (table_entry_size + unwind_size);
    if (stubs + tables > page_size) {
        note_failure("mid-routine hook", specs[0].site, "its stubs do not fit one page");
        return false;
    }
    unsigned char* page = allocate_code_page_near(reinterpret_cast<std::uintptr_t>(specs[0].site));
    if (!page) {
        note_failure("mid-routine hook", specs[0].site, "no free page within 2 GB of the site");
        return false;
    }
    const unsigned char* end = page + page_size;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& spec = specs[i];
        bool in_reach = reaches(spec.site + 5, page) && reaches(spec.site + 5, end);
        for (std::uint32_t k = 0; k < continuations_of(spec); ++k)
            in_reach = in_reach && reaches(page, continuation(spec, k)) && reaches(end, continuation(spec, k));
        if (!in_reach) {
            note_failure("mid-routine hook", spec.site, "a continuation lies out of reach of the stub page");
            VirtualFree(page, 0, MEM_RELEASE);
            return false;
        }
    }
    auto* table = reinterpret_cast<RUNTIME_FUNCTION*>(page + page_size - count * table_entry_size);
    unsigned char* unwind = reinterpret_cast<unsigned char*>(table) - count * unwind_size;
    unsigned char* at = page;
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t size = emit_stub(at, specs[i]);
        emit_unwind(unwind + i * unwind_size);
        table[i].BeginAddress = static_cast<DWORD>(at + function_begin - page);
        table[i].EndAddress = static_cast<DWORD>(at + size - page);
        table[i].UnwindData = static_cast<DWORD>(unwind + i * unwind_size - page);
        auto& hook = out[i];
        hook.site = specs[i].site;
        hook.length = specs[i].length;
        hook.stub = at;
        std::memcpy(hook.original, specs[i].original, specs[i].length);
        hook.patched[0] = 0xe9;                                               // jmp rel32 to the stub
        const auto rel = static_cast<std::int32_t>(at - (specs[i].site + 5));
        std::memcpy(hook.patched + 1, &rel, 4);
        std::memset(hook.patched + 5, 0xcc, specs[i].length - 5);              // nothing may run the rest of the run
        at += (size + 15) & ~std::size_t{15};
    }
    DWORD old;
    if (!VirtualProtect(page, page_size, PAGE_EXECUTE_READ, &old) || !FlushInstructionCache(GetCurrentProcess(), page, page_size)) {
        note_failure("mid-routine hook", specs[0].site, "its stub page could not be made executable");
        VirtualFree(page, 0, MEM_RELEASE);
        return false;
    }
    // Stack walks through a stub (samplers, crash dumps). The stubs work without it, so a refusal is not fatal.
    RtlAddFunctionTable(table, static_cast<DWORD>(count), reinterpret_cast<DWORD64>(page));
    return true;
}

bool apply_mid_hooks(const MidHook* hooks, std::size_t count, bool restore) noexcept {
    LivePatch patches[page_size / 64];
    if (count > sizeof patches / sizeof patches[0]) return false;
    for (std::size_t i = 0; i < count; ++i) {
        if (!hooks[i].site || !hooks[i].stub) return false;
        patches[i] = {hooks[i].site, hooks[i].length, hooks[i].original, hooks[i].patched};
    }
    return apply_live_patches(patches, count, restore);
}
}
