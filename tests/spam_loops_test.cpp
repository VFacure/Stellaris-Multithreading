// The spam guard's retry loops (spam_guard.hpp): the governor on stand-in loops, then the engine's own four control
// runs (tools/spam_loops.py --fixture), each run plain and through its mid-routine hook. The game is not launched.
//
//   spam_loops_test.exe <build id> <spam_loops.bin>
#include "build_adapter.hpp"
#include "mid_hook.hpp"
#include "spam_guard.hpp"
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static std::string stage = "start";
static void check(bool ok, const std::string& message) {
    if (ok) return;
    std::printf("FAIL (%s): %s\n", stage.c_str(), message.c_str());
    std::exit(1);
}

// ---- The world the governor reads ----------------------------------------------------------------------------------
static std::int32_t today = 100;
static std::uint32_t epoch = 1;
static bool single_player = true;
static std::vector<std::string> lines;
static std::int64_t test_day_key(void*) { return (static_cast<std::int64_t>(epoch) << 32) | (today + 1); }
static void capture(const char* line) { lines.emplace_back(line); }
static void configure(bool detect = true, bool cut = true) {
    smt::SpamGuardSettings s;
    s.detect = detect;
    s.cut = cut;
    smt::SpamWorld world{};
    world.day_key = &test_day_key;
    world.allowed = [](void*) { return single_player; };
    world.sink = &capture;
    smt::configure_spam_guard(s, world);
    lines.clear();
}
static std::size_t count_lines(const char* text) {
    std::size_t n = 0;
    for (const auto& l : lines) n += l.find(text) != std::string::npos;
    return n;
}

// ---- Part A: stand-in loops through spam_govern_try ----------------------------------------------------------------
// The caller (the scope) is read from rdi of the context, standing in for the unwound return address.
static std::uint64_t rdi_caller(const smt::MidContext& c, const unsigned char*) { return c.gpr[smt::MidContext::rdi]; }
static unsigned char standin_site[16];
static std::size_t add_standin() {
    smt::SpamLoop loop{};
    loop.kind = smt::SpamLoopKind::name_unique;
    loop.site = standin_site;
    loop.bound = 100;
    loop.caller = &rdi_caller;
    const std::size_t i = smt::add_spam_loop(loop);
    check(i < smt::spam_operation_capacity, "the stand-in loop registers");
    return i;
}
// One call of the loop from `scope`: tries until `success_at` (0: never; the engine's bound ends it). Returns the tries
// made; `stopped` says the guard ended it.
static std::uint32_t call(std::size_t index, std::uint64_t scope, std::uint32_t success_at, bool* stopped = nullptr) {
    smt::MidContext c{};
    c.gpr[smt::MidContext::rdi] = scope;
    if (stopped) *stopped = false;
    for (std::uint32_t t = 1;; ++t) {
        const bool exhausted = t >= 100;
        if (smt::spam_govern_try(index, t, exhausted, c)) {
            if (stopped) *stopped = true;
            return t;
        }
        if (exhausted || t == success_at) return t;
    }
}

// The production scope: the caller found by unwinding from a point inside a routine with its registers there.
__attribute__((noinline)) static std::uint64_t unwound_caller(std::uint64_t* expected) {
    CONTEXT here{};
    RtlCaptureContext(&here);
    smt::MidContext c{};
    const DWORD64 registers[] = {here.Rax, here.Rcx, here.Rdx, here.Rbx, here.Rsp, here.Rbp, here.Rsi, here.Rdi,
                                 here.R8,  here.R9,  here.R10, here.R11, here.R12, here.R13, here.R14, here.R15};
    for (std::size_t i = 0; i < 16; ++i) c.gpr[i] = registers[i];
    *expected = reinterpret_cast<std::uint64_t>(__builtin_return_address(0)) -
                reinterpret_cast<std::uint64_t>(GetModuleHandleW(nullptr));
    return smt::spam_loop_caller(c, reinterpret_cast<const unsigned char*>(here.Rip));
}

static void governor_tests() {
    stage = "caller";
    std::uint64_t expected = 0;
    const std::uint64_t found = unwound_caller(&expected);
    check(found == expected && expected != 0, "the unwound caller is the routine's return address, as an offset");

    stage = "heavy valid use";
    configure();
    std::size_t loop = add_standin();
    // A busy call site: 3,000 calls a day that each need up to 99 tries, for 40 days, never trips and is never stopped.
    std::uint32_t seed = 12345;
    for (today = 100; today < 140; ++today)
        for (int n = 0; n < 3000; ++n) {
            seed = seed * 1103515245u + 12345u;
            bool stopped = false;
            const std::uint32_t want = 1 + (seed >> 16) % 99;
            check(call(loop, 7, want, &stopped) == want && !stopped, "a converging call runs every try it needs");
        }
    check(smt::spam_totals(loop).trips == 0 && !smt::spam_scope_cut(loop, 7) && count_lines("call site") == 0,
          "heavy valid use never trips");

    stage = "spin";
    configure();
    loop = add_standin();
    today = 200;
    for (int n = 0; n < 9; ++n) check(call(loop, 0x5a5a, 0) == 100, "a spinning call runs the engine's 100 tries");
    check(!smt::spam_scope_cut(loop, 0x5a5a), "nine calls that run out (900 tries) do not trip");
    check(call(loop, 0x5a5a, 0) == 100 && smt::spam_scope_cut(loop, 0x5a5a), "the tenth trips (1,000 tries)");
    check(count_lines("call site 0x5a5a tripped after 1000 tries") == 1, "the trip is logged with the call site");
    bool stopped = false;
    check(call(loop, 0x5a5a, 0, &stopped) == 2 && stopped, "a cut call site gets 2 tries, then the engine's exhaustion");
    check(call(loop, 0x77, 60, &stopped) == 60 && !stopped, "another call site is untouched");
    ++today;
    check(call(loop, 0x5a5a, 0, &stopped) == 2 && stopped, "the cut holds the next day");
    // A call that ends before its bound reached its goal; the next call on the thread shows it, and the cut lifts.
    check(call(loop, 0x5a5a, 1, &stopped) == 1 && !stopped, "a call that succeeds at its first try");
    check(call(loop, 0x5a5a, 50, &stopped) == 50 && !stopped && !smt::spam_scope_cut(loop, 0x5a5a),
          "the goal lifts the cut and the next call runs in full");
    check(count_lines("cut lifted: a call reached its goal") == 1, "the lift is logged");
    // A load forgets every call site.
    for (int n = 0; n < 10; ++n) call(loop, 0x99, 0);
    check(smt::spam_scope_cut(loop, 0x99), "tripped again");
    ++epoch;
    check(call(loop, 0x99, 0, &stopped) == 100 && !stopped && !smt::spam_scope_cut(loop, 0x99), "a load lifts every cut");

    stage = "detector";
    configure(true, false);
    loop = add_standin();
    for (int n = 0; n < 30; ++n) check(call(loop, 0x31, 0, &stopped) == 100 && !stopped, "cut = off never stops a call");
    check(!smt::spam_scope_cut(loop, 0x31) && smt::spam_totals(loop).trips == 0, "cut = off never cuts");
    check(count_lines("call site 0x31 is spamming: 1000 tries today without reaching its goal; observed, not cut") == 1 &&
          count_lines("call site") == 1, "one observed line a day, at the threshold");
    ++today;
    for (int n = 0; n < 10; ++n) call(loop, 0x31, 0);
    check(count_lines("is spamming") == 2, "and again the next day");

    stage = "quiet";
    configure(false, true);
    loop = add_standin();
    for (int n = 0; n < 10; ++n) call(loop, 0x41, 0);
    check(smt::spam_scope_cut(loop, 0x41) && call(loop, 0x41, 0, &stopped) == 2 && stopped, "detect = off still cuts");
    check(lines.empty(), "detect = off writes no per-scope line");

    stage = "rate limit";
    configure();
    loop = add_standin();
    for (std::uint64_t scope = 1; scope <= 40; ++scope)
        for (int n = 0; n < 10; ++n) call(loop, 0x1000 + scope, 0);
    check(smt::spam_totals(loop).trips == 40 && count_lines("tripped") == smt::spam_event_lines,
          "forty call sites trip, eight lines are written in the window");

    stage = "multiplayer";
    configure();
    loop = add_standin();
    single_player = false;
    for (int n = 0; n < 20; ++n) check(call(loop, 0x51, 0, &stopped) == 100 && !stopped, "multiplayer: the engine alone");
    check(smt::spam_totals(loop).calls == 0 && !smt::spam_scope_cut(loop, 0x51), "multiplayer: nothing counted");
    single_player = true;
}

// ---- Part B: the engine's control runs -----------------------------------------------------------------------------
extern "C" {
struct LoopRegs { std::uint64_t rax, rbx, rbp, rsi, r15, landed; };
void sl_run(LoopRegs* regs, const void* entry);
void sl_again();
void sl_done();
std::uint64_t sl_saved_rsp = 0;
LoopRegs* sl_regs = nullptr;
}
asm(R"(
.intel_syntax noprefix
.text
.globl sl_run
sl_run:
    push rbx
    push rbp
    push rsi
    push rdi
    push r12
    push r13
    push r14
    push r15
    sub rsp, 0x28
    mov [rip+sl_saved_rsp], rsp
    mov [rip+sl_regs], rcx
    mov rax, [rcx]
    mov rbx, [rcx+8]
    mov rbp, [rcx+16]
    mov rsi, [rcx+24]
    mov r15, [rcx+32]
    jmp rdx
.globl sl_again
sl_again:
    mov rcx, [rip+sl_regs]
    mov qword ptr [rcx+40], 1
    jmp sl_store
.globl sl_done
sl_done:
    mov rcx, [rip+sl_regs]
    mov qword ptr [rcx+40], 2
sl_store:
    mov [rcx], rax
    mov [rcx+8], rbx
    mov [rcx+16], rbp
    mov [rcx+24], rsi
    mov [rcx+32], r15
    mov rsp, [rip+sl_saved_rsp]
    add rsp, 0x28
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    ret
.att_syntax prefix
)");

namespace {
constexpr std::size_t page = 0x1000;
struct Image {
    unsigned char* base = nullptr;
    explicit Image(std::size_t size) {
        base = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS));
        check(base != nullptr, "reserve the fake image");
    }
    unsigned char* commit(std::uintptr_t rva, std::size_t bytes) {
        const std::uintptr_t low = rva & ~(page - 1), high = (rva + bytes + page - 1) & ~(page - 1);
        check(VirtualAlloc(base + low, high - low, MEM_COMMIT, PAGE_EXECUTE_READWRITE) == base + low, "commit fake image pages");
        return base + rva;
    }
};
struct FixtureLoop { std::uint32_t kind, length, window; std::uint64_t site, resume, again, done, lea, rva; std::uint32_t size; };

// `jmp [rip+0]` to a landing pad: no register is touched.
void pad(unsigned char* at, void (*to)()) {
    const unsigned char jump[6] = {0xff, 0x25, 0, 0, 0, 0};
    std::memcpy(at, jump, 6);
    const auto target = reinterpret_cast<std::uint64_t>(to);
    std::memcpy(at + 6, &target, 8);
}

std::uint64_t name_unique_frame[32];   // rbp of name_unique: [rbp+0x60] is what the run loads into rbx
LoopRegs regs_for(smt::SpamLoopKind kind, std::uint32_t counter) {
    LoopRegs r{};
    r.rax = 0x1111111111111111ull;
    r.rbx = 0x2222222200000000ull | counter;
    r.rbp = reinterpret_cast<std::uint64_t>(name_unique_frame);
    r.rsi = 0x3333333333333333ull;
    r.r15 = 0x4444444400000000ull | counter;
    if (kind == smt::SpamLoopKind::name_pick || kind == smt::SpamLoopKind::species_traits) r.r15 = 0x4444;
    else r.rbx = 0x2222;
    return r;
}
// The counter values of one call, in order: what the run sees at each try.
std::vector<std::uint32_t> one_call(smt::SpamLoopKind kind, std::uint32_t tries) {
    std::vector<std::uint32_t> values;
    for (std::uint32_t t = 0; t < tries; ++t) {
        switch (kind) {
        case smt::SpamLoopKind::name_pick:                  // ebx before its inc: 0, 1, ...
        case smt::SpamLoopKind::name_unique: values.push_back(t); break;   // r15d before its inc
        case smt::SpamLoopKind::species_name: values.push_back(t + 1); break;  // r15d, already counted
        case smt::SpamLoopKind::species_traits: values.push_back(100 - t); break;  // ebx, the tries left
        }
    }
    return values;
}
// species_traits' run is at the loop's top: it sees 100 tries left before the first try, so a whole call is 101 runs and
// the second try is decided at its third run. The other runs follow a try: 100 runs, the second try at the second.
std::size_t whole(smt::SpamLoopKind kind) { return kind == smt::SpamLoopKind::species_traits ? 101 : 100; }
std::size_t second_try(smt::SpamLoopKind kind) { return kind == smt::SpamLoopKind::species_traits ? 2 : 1; }
}

static void engine_tests(const char* build_id, const char* fixture) {
    stage = "fixture";
    const smt::BuildAdapter* build = smt::find_build_id(build_id);
    check(build != nullptr, "known build id");
    const smt::SpamGuardLayout& layout = build->spam_guard;
    check(layout.loop_count == 4, "the build offers the four retry loops");
    std::ifstream file(fixture, std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    check(data.size() > 12 && std::memcmp(data.data(), "SMTSPL02", 8) == 0, "fixture header");
    std::uint32_t count = 0;
    std::memcpy(&count, data.data() + 8, 4);
    check(count == 4, "four loops in the fixture");
    Image image(0x800000);
    std::vector<FixtureLoop> loops;
    std::size_t at = 12;
    for (std::uint32_t i = 0; i < count; ++i) {
        FixtureLoop f{};
        check(at + 64 <= data.size(), "loop header");
        std::memcpy(&f.kind, data.data() + at, 4);
        std::memcpy(&f.length, data.data() + at + 4, 4);
        std::memcpy(&f.window, data.data() + at + 8, 4);
        std::memcpy(&f.site, data.data() + at + 12, 8);
        std::memcpy(&f.resume, data.data() + at + 20, 8);
        std::memcpy(&f.again, data.data() + at + 28, 8);
        std::memcpy(&f.done, data.data() + at + 36, 8);
        std::memcpy(&f.lea, data.data() + at + 44, 8);
        std::memcpy(&f.rva, data.data() + at + 52, 8);
        std::memcpy(&f.size, data.data() + at + 60, 4);
        at += 64;
        check(at + f.size <= data.size() && f.rva + f.size < 0x800000, "routine bytes");
        std::memcpy(image.commit(f.rva, f.size + 32), data.data() + at, f.size);
        at += f.size;
        const smt::SpamLoopLayout& l = layout.loops[i];
        check(l.kind == f.kind && l.run.site == f.site && l.run.length == f.length && l.again == f.again && l.done == f.done &&
              l.lea_target == f.lea && l.run.routine.rva == f.rva && l.run.routine.size == f.size && l.bound == 100 &&
              f.resume == f.site + f.length, "the fixture agrees with the build adapter");
        loops.push_back(f);
    }
    check(at == data.size(), "nothing else in the fixture");

    stage = "hash check";
    check(smt::spam_loops_match(image.base, layout), "the routines and runs hold their reviewed bytes");
    image.base[loops[2].rva + 3] ^= 1;
    check(!smt::spam_loops_match(image.base, layout), "a changed routine is refused");
    image.base[loops[2].rva + 3] ^= 1;
    // The landing pads, written after the check: where each loop tries again and where it ends.
    for (const FixtureLoop& f : loops) {
        pad(image.base + f.again, &sl_again);
        pad(image.base + f.done, &sl_done);
    }
    name_unique_frame[0x60 / 8] = 0x0123456789abcdefull;

    // Plain runs: every counter value of a whole call, through the engine's own bytes.
    stage = "plain";
    std::vector<LoopRegs> plain[4];
    for (std::size_t i = 0; i < 4; ++i) {
        const auto kind = static_cast<smt::SpamLoopKind>(loops[i].kind);
        for (std::uint32_t v : one_call(kind, 101)) {
            LoopRegs r = regs_for(kind, v);
            sl_run(&r, image.base + loops[i].site);
            check(r.landed == 1 || r.landed == 2, "the run lands on a pad");
            plain[i].push_back(r);
        }
        const std::size_t last = whole(kind) - 1;
        check(plain[i][last - 1].landed == 1 && plain[i][last].landed == 2, std::string(smt::spam_loop_name(kind)) +
              ": the engine tries again until its bound, then takes its exhaustion branch");
    }

    // The hooks, through the production path.
    stage = "hooked";
    configure();
    smt::MidHookSpec specs[smt::spam_loop_capacity];
    check(smt::spam_loop_specs(image.base, layout, specs) == 4, "four specs");
    smt::MidHook hooks[smt::spam_loop_capacity];
    check(smt::prepare_mid_hooks(specs, 4, hooks) && smt::apply_mid_hooks(hooks, 4), "the four runs are written");
    const auto same = [](const LoopRegs& a, const LoopRegs& b) {
        return a.landed == b.landed && a.rax == b.rax && a.rbx == b.rbx && a.rbp == b.rbp && a.rsi == b.rsi && a.r15 == b.r15;
    };
    const auto run = [&](std::size_t i, std::uint32_t v) {
        LoopRegs r = regs_for(static_cast<smt::SpamLoopKind>(loops[i].kind), v);
        sl_run(&r, image.base + loops[i].site);
        return r;
    };
    for (std::size_t i = 0; i < 4; ++i) {
        const auto kind = static_cast<smt::SpamLoopKind>(loops[i].kind);
        const std::string name = smt::spam_loop_name(kind);
        const auto values = one_call(kind, 101);
        // Ten calls that run out: each step lands where the engine's does, with the same registers; then it trips.
        for (int n = 0; n < 10; ++n)
            for (std::size_t s = 0; s < whole(kind); ++s)
                check(same(run(i, values[s]), plain[i][s]), name + ": a hooked run equals the engine's, run " + std::to_string(s));
        check(smt::spam_scope_cut(i, 0) && smt::spam_totals(i).trips == 1, name + ": ten calls that run out trip it");
        // A cut call: two tries, then the engine's own exhaustion branch with the call's real counter.
        for (std::size_t s = 0; s < second_try(kind); ++s) check(same(run(i, values[s]), plain[i][s]), name + ": a cut call's first try runs");
        LoopRegs second = run(i, values[second_try(kind)]);
        LoopRegs expect = plain[i][second_try(kind)];
        expect.landed = 2;
        check(same(second, expect), name + ": its second try ends through the exhaustion branch, registers as the engine's");
        // A converging call (one try, then the next call starts) lifts the cut and runs in full again.
        check(same(run(i, values[0]), plain[i][0]), name + ": one try");
        for (std::size_t s = 0; s < 60; ++s) check(same(run(i, values[s]), plain[i][s]), name + ": a converging call is untouched");
        check(!smt::spam_scope_cut(i, 0), name + ": its goal lifted the cut");
    }

    stage = "detector on the engine";
    configure(true, false);
    check(smt::spam_loop_specs(image.base, layout, specs) == 4, "re-registered in the same slots");
    for (std::size_t i = 0; i < 4; ++i) {
        const auto kind = static_cast<smt::SpamLoopKind>(loops[i].kind);
        const auto values = one_call(kind, 101);
        for (int n = 0; n < 15; ++n)
            for (std::size_t s = 0; s < whole(kind); ++s)
                check(same(run(i, values[s]), plain[i][s]), "cut = off: every run equals the engine's");
        check(!smt::spam_scope_cut(i, 0), "cut = off: never cut");
    }
    check(count_lines("observed, not cut") == 4, "one observed line per loop");
    check(smt::apply_mid_hooks(hooks, 4, true), "the runs are restored");
    for (std::size_t i = 0; i < 4; ++i)
        check(std::memcmp(image.base + loops[i].site, layout.loops[i].run.original, loops[i].length) == 0, "original bytes back");
}

int main(int argc, char** argv) {
    check(argc == 3, "usage: spam_loops_test <build id> <spam_loops.bin>");
    governor_tests();
    engine_tests(argv[1], argv[2]);
    std::printf("PASS: spam guard retry loops: heavy valid use never trips (3,000 calls a day for 40 days); ten calls that "
                "run out trip a call site, cut to 2 tries, lifted by a goal or a load, other call sites untouched; "
                "cut = off only observes, detect = off is silent, lines rate-limited, multiplayer untouched; the "
                "engine's name_pick, name_unique, species_name and species_traits runs: hooked equals plain at every "
                "try, a cut call leaves through the engine's exhaustion branch. Game not launched.\n");
    return 0;
}
