// Mid-routine hooks (src/mid_hook.cpp, M-58). A routine written here in assembly loads chosen values into every
// general register, the flags and xmm0-xmm5, runs an 8-byte site (`mov eax, imm32 ; nop dword [rax]`), and at either
// of two continuations writes every register back out. The production code builds the stub and writes the site; then:
//
// - unhooked, the site runs and the routine resumes after it;
// - hooked, the handler sees exactly the registers, flags, xmm values and stack pointer the routine had at the site,
//   does the site's work itself, may change any register, the flags and xmm, and picks the continuation; the routine
//   then sees exactly what the handler left, with the stack pointer unchanged;
// - from inside the handler a stack walk passes through the stub to the site and on into the routine's caller;
// - restored, the site holds its original bytes and the routine behaves as unhooked;
// - four threads run the routine nonstop while the site is hooked and restored 200 times: every run gives the hooked
//   or the unhooked result, nothing else;
// - malformed specs (short or long runs, wrong original bytes, a continuation inside the run) are refused.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "mid_hook.hpp"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct alignas(16) Block {
    std::uint64_t in[16];        // 0x000: register values loaded before the site (rsp ignored)
    std::uint64_t out[16];       // 0x080: register values seen at the continuation
    std::uint64_t flags_in;      // 0x100
    std::uint64_t flags_out;     // 0x108
    std::uint64_t rsp_in;        // 0x110: rsp at the site
    std::uint64_t rsp_out;       // 0x118: rsp at the continuation
    std::uint64_t path;          // 0x120: 0 or 1
    std::uint64_t pad;           // 0x128
    std::uint8_t xmm_in[6][16];  // 0x130
    std::uint8_t xmm_out[6][16]; // 0x190
};
static_assert(offsetof(Block, flags_in) == 0x100 && offsetof(Block, xmm_in) == 0x130 && offsetof(Block, xmm_out) == 0x190, "asm offsets");

extern "C" void mh_routine(Block* block);
extern "C" unsigned char mh_site[], mh_resume[], mh_alt[], mh_routine_end[];

// The dump at each continuation: flags and rcx pushed first, the block pointer is then at [rsp+16].
#define MH_DUMP(PATH) \
    "pushfq\n push rcx\n mov rcx, [rsp+16]\n" \
    "mov [rcx+0x80], rax\n mov [rcx+0x90], rdx\n mov [rcx+0x98], rbx\n mov [rcx+0xa8], rbp\n" \
    "mov [rcx+0xb0], rsi\n mov [rcx+0xb8], rdi\n mov [rcx+0xc0], r8\n mov [rcx+0xc8], r9\n mov [rcx+0xd0], r10\n" \
    "mov [rcx+0xd8], r11\n mov [rcx+0xe0], r12\n mov [rcx+0xe8], r13\n mov [rcx+0xf0], r14\n mov [rcx+0xf8], r15\n" \
    "pop rax\n mov [rcx+0x88], rax\n pop rax\n mov [rcx+0x108], rax\n mov [rcx+0x118], rsp\n" \
    "movdqu [rcx+0x190], xmm0\n movdqu [rcx+0x1a0], xmm1\n movdqu [rcx+0x1b0], xmm2\n" \
    "movdqu [rcx+0x1c0], xmm3\n movdqu [rcx+0x1d0], xmm4\n movdqu [rcx+0x1e0], xmm5\n" \
    "mov qword ptr [rcx+0x120], " #PATH "\n jmp mh_done\n"

asm(R"(
.intel_syntax noprefix
.text
.globl mh_routine
.globl mh_site
.globl mh_resume
.globl mh_alt
.globl mh_routine_end
.p2align 4
.seh_proc mh_routine
mh_routine:
    push rbx
    .seh_pushreg rbx
    push rbp
    .seh_pushreg rbp
    push rsi
    .seh_pushreg rsi
    push rdi
    .seh_pushreg rdi
    push r12
    .seh_pushreg r12
    push r13
    .seh_pushreg r13
    push r14
    .seh_pushreg r14
    push r15
    .seh_pushreg r15
    sub rsp, 8
    .seh_stackalloc 8
    .seh_endprologue
    mov [rsp], rcx
    mov [rcx+0x110], rsp
    movdqu xmm0, [rcx+0x130]
    movdqu xmm1, [rcx+0x140]
    movdqu xmm2, [rcx+0x150]
    movdqu xmm3, [rcx+0x160]
    movdqu xmm4, [rcx+0x170]
    movdqu xmm5, [rcx+0x180]
    mov rax, [rcx+0x00]
    mov rdx, [rcx+0x10]
    mov rbx, [rcx+0x18]
    mov rbp, [rcx+0x28]
    mov rsi, [rcx+0x30]
    mov rdi, [rcx+0x38]
    mov r8,  [rcx+0x40]
    mov r9,  [rcx+0x48]
    mov r10, [rcx+0x50]
    mov r11, [rcx+0x58]
    mov r12, [rcx+0x60]
    mov r13, [rcx+0x68]
    mov r14, [rcx+0x70]
    mov r15, [rcx+0x78]
    push qword ptr [rcx+0x100]
    popfq
    mov rcx, [rcx+0x08]
mh_site:
    .byte 0xb8, 0x11, 0x11, 0x11, 0x11
    .byte 0x0f, 0x1f, 0x00
mh_resume:
)" MH_DUMP(0) R"(
mh_alt:
)" MH_DUMP(1) R"(
mh_done:
    add rsp, 8
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    ret
mh_routine_end:
.seh_endproc
.att_syntax prefix
)");

static const std::uint8_t site_bytes[8] = {0xb8, 0x11, 0x11, 0x11, 0x11, 0x0f, 0x1f, 0x00};
constexpr std::uint64_t arithmetic_flags = 0x8d5;  // CF PF AF ZF SF OF

static void fill(Block& b, std::uint64_t seed) {
    std::memset(&b, 0, sizeof b);
    for (int r = 0; r < 16; ++r) b.in[r] = 0x0101010101010101ull * (r + 1) ^ (seed * 0x9e3779b97f4a7c15ull + r);
    b.flags_in = 0x202 | ((seed & 1) ? 0x1 : 0) | ((seed & 2) ? 0x40 : 0) | ((seed & 4) ? 0x80 : 0) | ((seed & 8) ? 0x800 : 0);
    for (int n = 0; n < 6; ++n) for (int i = 0; i < 16; ++i) b.xmm_in[n][i] = static_cast<std::uint8_t>(seed * 31 + n * 16 + i);
}

// What the routine reports unhooked: the site wrote eax (zero-extending), nothing else changed.
static bool unhooked_result(const Block& b) {
    for (int r = 0; r < 16; ++r) {
        if (r == 4) continue;
        const std::uint64_t want = r == 0 ? 0x11111111ull : b.in[r];
        if (b.out[r] != want) return false;
    }
    return (b.flags_out & arithmetic_flags) == (b.flags_in & arithmetic_flags) && b.rsp_out == b.rsp_in && b.path == 0 &&
           std::memcmp(b.xmm_in, b.xmm_out, sizeof b.xmm_in) == 0;
}

// The handler: checks what it was given, does the site's work, then changes r10, rbp, the carry flag and xmm5, and
// takes continuation 1.
static std::atomic<int> handler_errors{0}, handler_calls{0};
static std::atomic<bool> walk_stack{false}, walk_found_site{false}, walk_found_caller{false};
static thread_local Block* current = nullptr;
static unsigned char* caller_begin = nullptr;
static unsigned char* caller_end = nullptr;

static void handler(smt::MidContext& c) noexcept {
    handler_calls.fetch_add(1, std::memory_order_relaxed);
    const Block& b = *current;
    bool ok = c.gpr[smt::MidContext::rsp] == b.rsp_in && (c.rflags & arithmetic_flags) == (b.flags_in & arithmetic_flags) &&
              std::memcmp(c.xmm, b.xmm_in, sizeof c.xmm) == 0 && c.continuation == 0;
    for (int r = 0; r < 16; ++r) if (r != 4 && c.gpr[r] != b.in[r]) ok = false;
    if (!ok) handler_errors.fetch_add(1);
    c.gpr[smt::MidContext::rax] = 0x11111111u;                   // the site's own work: mov eax, imm32
    c.gpr[smt::MidContext::r10] += 0x1234;
    c.gpr[smt::MidContext::rbp] ^= 0xffff0000ull;
    c.rflags ^= 1;                                               // CF
    std::memset(c.xmm[5], 0x5a, 16);
    c.continuation = 1;
    if (walk_stack.load()) {
        // The unwinder's own walk, as exception dispatch and debuggers do it, from the handler outwards.
        CONTEXT context;
        RtlCaptureContext(&context);
        for (int depth = 0; depth < 16; ++depth) {
            DWORD64 image = 0;
            auto* entry = RtlLookupFunctionEntry(context.Rip, &image, nullptr);
            if (!entry) break;
            void* handler_data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, entry, &context, &handler_data, &frame, nullptr);
            if (context.Rip == reinterpret_cast<DWORD64>(mh_resume)) walk_found_site = true;
            else if (walk_found_site) {
                // The frame after the routine's returns into the routine's caller.
                const auto* next = reinterpret_cast<unsigned char*>(context.Rip);
                walk_found_caller = next >= caller_begin && next < caller_end;
                break;
            }
        }
    }
}

static bool hooked_result(const Block& b) {
    for (int r = 0; r < 16; ++r) {
        if (r == 4) continue;
        std::uint64_t want = b.in[r];
        if (r == 0) want = 0x11111111ull;
        if (r == 10) want += 0x1234;
        if (r == 5) want ^= 0xffff0000ull;
        if (b.out[r] != want) return false;
    }
    std::uint8_t xmm[6][16];
    std::memcpy(xmm, b.xmm_in, sizeof xmm);
    std::memset(xmm[5], 0x5a, 16);
    return (b.flags_out & arithmetic_flags) == ((b.flags_in ^ 1) & arithmetic_flags) && b.rsp_out == b.rsp_in && b.path == 1 &&
           std::memcmp(xmm, b.xmm_out, sizeof xmm) == 0;
}

__attribute__((noinline)) static void run(Block& b) {
    current = &b;
    mh_routine(&b);
    current = nullptr;
}
__attribute__((noinline)) static void run_end_marker() { std::printf("%s", ""); }

int main() {
    caller_begin = reinterpret_cast<unsigned char*>(&run);
    caller_end = caller_begin + 0x200;
    check(std::memcmp(mh_site, site_bytes, sizeof site_bytes) == 0, "the site holds the reviewed bytes");

    // Unhooked.
    for (std::uint64_t seed = 0; seed < 16; ++seed) {
        Block b; fill(b, seed); run(b);
        check(unhooked_result(b), "unhooked: the site runs and the routine resumes after it");
    }

    // Malformed specs are refused.
    smt::MidHook hook{};
    auto spec_for = [](std::uint32_t length, const std::uint8_t* original) {
        smt::MidHookSpec s;
        s.site = mh_site; s.length = length; s.original = original; s.handler = &handler;
        s.continuations[0] = mh_resume; s.continuations[1] = mh_alt; s.continuation_count = 2;
        return s;
    };
    const std::uint8_t wrong[8] = {0xb8, 0x11, 0x11, 0x11, 0x12, 0x0f, 0x1f, 0x00};
    auto bad = spec_for(4, site_bytes);
    check(!smt::prepare_mid_hooks(&bad, 1, &hook), "a run shorter than the jump is refused");
    bad = spec_for(17, site_bytes);
    check(!smt::prepare_mid_hooks(&bad, 1, &hook), "a run longer than 16 bytes is refused");
    bad = spec_for(8, wrong);
    check(!smt::prepare_mid_hooks(&bad, 1, &hook), "a site that does not hold its original bytes is refused");
    bad = spec_for(8, site_bytes); bad.continuations[1] = mh_site + 3;
    check(!smt::prepare_mid_hooks(&bad, 1, &hook), "a continuation inside the run is refused");
    bad = spec_for(8, site_bytes); bad.handler = nullptr;
    check(!smt::prepare_mid_hooks(&bad, 1, &hook), "a spec without a handler is refused");
    bad = spec_for(8, site_bytes); bad.continuation_count = 5;
    check(!smt::prepare_mid_hooks(&bad, 1, &hook), "more than four continuations are refused");
    check(std::memcmp(mh_site, site_bytes, sizeof site_bytes) == 0, "a refused spec writes nothing");

    // Hooked.
    const auto spec = spec_for(8, site_bytes);
    check(smt::prepare_mid_hooks(&spec, 1, &hook), "prepare the hook");
    check(std::memcmp(mh_site, site_bytes, sizeof site_bytes) == 0, "prepare does not touch the engine");
    check(hook.patched[0] == 0xe9 && hook.patched[5] == 0xcc && hook.patched[7] == 0xcc, "jmp rel32, the rest int3");
    check(smt::apply_mid_hooks(&hook, 1), "write the hook");
    check(std::memcmp(mh_site, hook.patched, 8) == 0, "the site holds the jump");
    for (std::uint64_t seed = 0; seed < 64; ++seed) {
        Block b; fill(b, seed); run(b);
        check(hooked_result(b), "hooked: the routine sees exactly what the handler left, at the handler's continuation");
    }
    check(handler_errors.load() == 0, "hooked: the handler saw exactly the registers, flags, xmm and rsp at the site");
    check(handler_calls.load() == 64, "hooked: the handler ran once per pass");

    // A stack walk from inside the handler.
    walk_stack = true;
    { Block b; fill(b, 99); run(b); check(hooked_result(b), "hooked with a stack walk"); }
    walk_stack = false;
    check(walk_found_site.load(), "the stack walk reaches the routine at the run's end through the stub's unwind data");
    check(walk_found_caller.load(), "the stack walk goes on from the site into the routine's caller");

    // Restored.
    check(smt::apply_mid_hooks(&hook, 1, true), "restore the site");
    check(std::memcmp(mh_site, site_bytes, sizeof site_bytes) == 0, "restored: the original bytes are back");
    { Block b; fill(b, 7); run(b); check(unhooked_result(b), "restored: unhooked behaviour"); }

    // Four threads run the routine while the site is hooked and restored 200 times.
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> runs{0}, hooked_runs{0}, wrong_runs{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            std::uint64_t seed = static_cast<std::uint64_t>(t) << 32;
            while (!stop.load(std::memory_order_relaxed)) {
                Block b; fill(b, ++seed); run(b);
                if (hooked_result(b)) hooked_runs.fetch_add(1, std::memory_order_relaxed);
                else if (!unhooked_result(b)) wrong_runs.fetch_add(1, std::memory_order_relaxed);
                runs.fetch_add(1, std::memory_order_relaxed);
            }
        });
    int toggles = 0;
    for (int i = 0; i < 200; ++i) {
        if (smt::apply_mid_hooks(&hook, 1, (i & 1) != 0)) ++toggles;
        Sleep(0);
    }
    if (std::memcmp(mh_site, site_bytes, 8) != 0) check(smt::apply_mid_hooks(&hook, 1, true), "final restore");
    stop = true;
    for (auto& t : threads) t.join();
    check(wrong_runs.load() == 0, "concurrent: every run gave the hooked or the unhooked result");
    check(toggles >= 150, "concurrent: most writes found no thread inside the site");
    check(hooked_runs.load() > 0 && hooked_runs.load() < runs.load(), "concurrent: both behaviours were seen");
    check(handler_errors.load() == 0, "concurrent: the handler always saw the site's registers");
    run_end_marker();
    std::printf("mid_hook_test: passed (%llu concurrent runs, %llu hooked, %d of 200 writes, stub %zu bytes)\n",
                static_cast<unsigned long long>(runs.load()), static_cast<unsigned long long>(hooked_runs.load()), toggles,
                smt::mid_hook_stub_size(2));
    return 0;
}
