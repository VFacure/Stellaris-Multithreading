// A detour behind the per-subsystem clock's relay sees the engine's call site (engine_caller.hpp). Usage:
//     engine_caller_test
// The failure it catches: the clock redirects a call site through its relay, and a feature that picks its behaviour by
// its caller (the path cache, the pulse spread) sees the relay's return point instead, so it never acts.
//
// Stand-ins as in the game: an "engine" routine hooked by the detour library to a feature's detour, called from a fixed
// engine site, once directly and once with that site redirected to a clock thunk (relay, then the routine's entry).
// 1. Directly and through the relay, engine_caller gives the detour the engine site; the raw return address differs
//    through the relay (the defect this guards against is real).
// 2. Nested relays: a detour behind one relay calls a second routine from a second redirected site; each detour sees
//    its own site, and the outer one sees its own again after the inner relay returned.
// 3. Per thread: a second thread's relay, while the first thread's detour waits inside its own, leaves the first
//    thread's caller as it was.
// 4. With no relay open, engine_caller returns the address it is given.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "engine_caller.hpp"
#include "phase_clock.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>

static void check(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); }
}

// Two engine call sites: each calls `target(argument)` and returns its result. The labels are the return addresses the
// engine routine sees when called directly from them.
extern "C" std::uint64_t engine_site_a(const void* target, std::uint64_t argument);
extern "C" std::uint64_t engine_site_b(const void* target, std::uint64_t argument);
extern "C" const char engine_site_a_return[], engine_site_b_return[];
asm(".text\n"
    ".globl engine_site_a\n"
    "engine_site_a:\n"
    "    subq $40, %rsp\n"
    "    movq %rcx, %rax\n"
    "    movq %rdx, %rcx\n"
    "    callq *%rax\n"
    ".globl engine_site_a_return\n"
    "engine_site_a_return:\n"
    "    addq $40, %rsp\n"
    "    retq\n"
    ".globl engine_site_b\n"
    "engine_site_b:\n"
    "    subq $40, %rsp\n"
    "    movq %rcx, %rax\n"
    "    movq %rdx, %rcx\n"
    "    callq *%rax\n"
    ".globl engine_site_b_return\n"
    "engine_site_b_return:\n"
    "    addq $40, %rsp\n"
    "    retq\n");

namespace {
volatile std::uint64_t sink = 0;
// The engine's routines: long enough for the detour library's jump.
__attribute__((noinline)) std::uint64_t outer_routine(std::uint64_t x) {
    for (int i = 0; i < 3; ++i) sink = sink + x + static_cast<std::uint64_t>(i);
    return x + 1;
}
__attribute__((noinline)) std::uint64_t inner_routine(std::uint64_t x) {
    for (int i = 0; i < 3; ++i) sink = sink + x * 3 + static_cast<std::uint64_t>(i);
    return x * 2;
}
using Routine = std::uint64_t (*)(std::uint64_t);
Routine original_outer = nullptr, original_inner = nullptr;

smt::PhaseSlot slots[2];
unsigned char* thunks = nullptr;
const void* thunk(int i) { return thunks + i * smt::phase_thunk_size; }

// What each detour saw on its last call, on the main thread.
struct Seen { const void* raw = nullptr; const void* site = nullptr; const void* after = nullptr; const void* inner = nullptr; };
Seen seen;
bool nest = false;
// Thread test: the outer detour parks here until the other thread's relay call is done.
HANDLE parked = nullptr, release = nullptr;
bool park = false;

std::uint64_t outer_detour(std::uint64_t x) {
    const void* raw = __builtin_return_address(0);
    seen.raw = raw;
    seen.site = smt::engine_caller(raw);
    std::uint64_t result = original_outer(x);
    if (nest) result += engine_site_b(thunk(1), x);   // a second redirected site, inside the first relay
    if (park) { SetEvent(parked); WaitForSingleObject(release, INFINITE); }
    seen.after = smt::engine_caller(__builtin_return_address(0));
    return result;
}
std::uint64_t inner_detour(std::uint64_t x) {
    seen.inner = smt::engine_caller(__builtin_return_address(0));
    return original_inner(x);
}

const void* other_thread_site = nullptr;
DWORD WINAPI other_thread(void*) {
    WaitForSingleObject(parked, INFINITE);
    // While the main thread's detour waits inside the relay at site a, this thread goes through the relay at site b.
    engine_site_b(thunk(1), 5);
    other_thread_site = seen.inner;
    SetEvent(release);
    return 0;
}
}

int main() {
    const void* const site_a = engine_site_a_return;
    const void* const site_b = engine_site_b_return;
    check(MH_Initialize() == MH_OK, "detour library");
    check(MH_CreateHook(reinterpret_cast<void*>(&outer_routine), reinterpret_cast<void*>(&outer_detour),
                        reinterpret_cast<void**>(&original_outer)) == MH_OK &&
          MH_CreateHook(reinterpret_cast<void*>(&inner_routine), reinterpret_cast<void*>(&inner_detour),
                        reinterpret_cast<void**>(&original_inner)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "the features' detours on the engine routines");
    // The clock's site thunks: the relay calls the routine's entry, as for a redirected call site in the game. The clock
    // itself is not configured, so the spans do nothing; only the relay's forwarding and bookkeeping run.
    thunks = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(thunks != nullptr, "thunk page");
    slots[0] = {reinterpret_cast<const void*>(&outer_routine), 0, 0};
    slots[1] = {reinterpret_cast<const void*>(&inner_routine), 1, 0};
    for (int i = 0; i < 2; ++i) smt::write_phase_thunk(thunks + i * smt::phase_thunk_size, &slots[i]);
    DWORD old = 0;
    check(VirtualProtect(thunks, 0x1000, PAGE_EXECUTE_READ, &old) != 0, "thunks executable");

    // 1. Directly, then through the relay.
    check(engine_site_a(reinterpret_cast<const void*>(&outer_routine), 7) == 8 && seen.site == site_a && seen.raw == site_a,
          "a direct call: the detour sees the engine site");
    seen = {};
    check(engine_site_a(thunk(0), 7) == 8, "the routine's result through the relay");
    check(seen.raw != site_a, "through the relay the raw return address is the relay's (the case engine_caller exists for)");
    check(seen.site == site_a && seen.after == site_a, "through the relay engine_caller gives the detour the engine site");

    // 2. Nested relays.
    seen = {};
    nest = true;
    check(engine_site_a(thunk(0), 3) == 4 + 6, "nested results");
    nest = false;
    check(seen.inner == site_b, "the inner detour sees its own site through the inner relay");
    check(seen.site == site_a && seen.after == site_a, "the outer detour sees its site before and after the inner relay");

    // 3. Per thread.
    seen = {};
    parked = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    release = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    HANDLE thread = CreateThread(nullptr, 0, &other_thread, nullptr, 0, nullptr);
    check(parked && release && thread, "the second thread");
    park = true;
    engine_site_a(thunk(0), 1);
    park = false;
    WaitForSingleObject(thread, INFINITE);
    check(other_thread_site == site_b, "the other thread's detour sees its own site");
    check(seen.after == site_a, "the other thread's relay leaves this thread's caller as it was");

    // 4. No relay open.
    check(smt::engine_caller(site_b) == site_b && smt::engine_caller(seen.raw) == seen.raw && smt::engine_caller(nullptr) == nullptr,
          "with no relay open, engine_caller returns the address it is given");
    std::printf("engine_caller_test: passed\n");
    return 0;
}
