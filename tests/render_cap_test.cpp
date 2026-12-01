// Feature render_cap (bit 16384): the engine's RenderFrame and micro update, extracted from the installed executable.
// RenderFrame runs here for real (its engine calls go to counting stubs) behind the production detour
// (src/render_cap.cpp), driven by a fake clock: paused, every frame is drawn; running, at most max_fps a second;
// after the ticks stop, every frame again. The micro update is hooked and restored, never run.
// Usage: render_cap_test.exe <build-id> <render_cap.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "relocated_routine.hpp"
#include "render_cap.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

struct Routine { std::vector<unsigned char> code; std::vector<relocated::External> externals; };

static Routine read_routine(FILE* input) {
    Routine r;
    std::uint32_t size = 0, count = 0;
    check(std::fread(&size, 4, 1, input) == 1 && std::fread(&count, 4, 1, input) == 1 && size > 0 && size < 0x10000, "routine header");
    r.code.resize(size);
    check(std::fread(r.code.data(), 1, size, input) == size, "routine bytes");
    for (std::uint32_t i = 0; i < count; ++i) {
        relocated::External e{};
        check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 &&
              std::fread(&e.disp, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1 && e.disp + 4 <= size, "external");
        r.externals.push_back(e);
    }
    return r;
}

// ---- the engine world RenderFrame touches ---------------------------------------------------------------------------
// global 0x3341140 -> app object: +0x140 the renderer, +0x5d0 the "inside RenderFrame" byte it sets and restores.
// renderer: vtable slot 14 (+0x70) returns an object whose +0x60 holds an object with vtable slot 7 (+0x38).
const std::uint64_t rva_app = P(0x3341140), rva_once = P(0x3382038), rva_iat_once = P(0x23e84b8), rva_iat_counter = P(0x23e84b0),
                        rva_draw = P(0x1bfe850);
static unsigned char app[0x600];
static int draws = 0, presents = 0, flag_wrong = 0;
static void stub_draw(void* renderer, int) {
    ++draws;
    if (app[0x5d0] != 1) ++flag_wrong;  // RenderFrame marks itself as running while it draws
    (void)renderer;
}
static void* inner_object[2];
static void stub_present(void*) { ++presents; }
static void* inner_vtable[8] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, reinterpret_cast<void*>(&stub_present)};
static unsigned char middle[0x80];
static void* stub_view(void*) { return middle; }
static void* renderer_vtable[16];
static void* renderer[2] = {renderer_vtable, nullptr};
static int once_calls = 0;
static int __stdcall stub_once(void*) { ++once_calls; return 1; }  // one-time initialisation inside RenderFrame
static int __stdcall stub_counter(LARGE_INTEGER* out) { out->QuadPart = 1; return 1; }

static std::uint64_t now_ms = 0;
static std::uint64_t fake_clock() { return now_ms; }
static int ticks = 0;
// Opaque to the compiler, so every call goes through the hooked entry rather than an inlined copy.
__attribute__((noinline)) static void fake_micro_update(void*, void*, void*, void*) { ++ticks; asm volatile(""); }

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::render_cap), "named build offers the render cap");
    const auto& layout = build->render_cap;
    check(layout.max_fps == 10 && layout.running_window_ms == 250 && layout.call_sites >= 5, "reviewed policy and call-site evidence");
    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private render cap fixture");
    char magic[8];
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTRND01", 8), "fixture header");
    Routine frame = read_routine(input), tick = read_routine(input);
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    check(frame.code.size() == layout.render_frame.size && tick.code.size() == layout.micro_update.size, "routine sizes match the build");

    // Fingerprints through the production check, at base + rva in a fake image.
    constexpr std::size_t slot = 0x2000;
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 2 * slot, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    std::memcpy(image, frame.code.data(), frame.code.size());
    std::memcpy(image + slot, tick.code.data(), tick.code.size());
    smt::BuildAdapter local = *build;
    local.render_cap.render_frame.rva = 0;
    local.render_cap.micro_update.rva = slot;
    check(!smt::render_cap_routines_match(image, local), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, 2 * slot, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::render_cap_routines_match(image, local), "both routines match their reviewed bytes");
    int mutations = 0;
    for (std::size_t at : {std::size_t{0}, frame.code.size() / 2, slot + tick.code.size() / 3}) {
        image[at] ^= 0x01;
        check(!smt::render_cap_routines_match(image, local), "a modified routine is refused");
        image[at] ^= 0x01;
        ++mutations;
    }
    {
        smt::BuildAdapter off = local;
        off.render_cap.max_fps = 0;
        check(!smt::render_cap_routines_match(image, off), "a layout without a cap is refused");
        ++mutations;
    }

    // The pure policy, at 1000 clock ticks a second.
    const std::uint64_t hz = 1000;
    check(smt::render_cap_allows(500, 0, 450, hz, 10, 250), "no tick yet: every frame");
    check(!smt::render_cap_allows(500, 480, 450, hz, 10, 250), "running, 50 ms after a frame: dropped");
    check(smt::render_cap_allows(550, 480, 450, hz, 10, 250), "running, 100 ms after a frame: drawn");
    check(smt::render_cap_allows(800, 549, 790, hz, 10, 250), "251 ms after the last tick: not running, drawn");
    check(!smt::render_cap_allows(800, 550, 790, hz, 10, 250), "250 ms after the last tick: still running");
    check(smt::render_cap_allows(500, 480, 450, hz, 0, 250), "a zero cap never drops");

    // The micro update's real entry relocates under MinHook and is restored byte for byte; it is never run.
    check(MH_Initialize() == MH_OK, "MinHook");
    void* tick_entry = image + slot;
    void* trampoline = nullptr;
    check(MH_CreateHook(tick_entry, reinterpret_cast<void*>(&smt::micro_update_entry), &trampoline) == MH_OK &&
          MH_EnableHook(tick_entry) == MH_OK, "micro update entry hooks");
    check(std::memcmp(image + slot, tick.code.data(), 5) != 0, "the hook is in place");
    check(MH_DisableHook(tick_entry) == MH_OK && MH_RemoveHook(tick_entry) == MH_OK, "micro update unhooked");
    check(!std::memcmp(image + slot, tick.code.data(), tick.code.size()), "micro update restored byte for byte");

    // The real RenderFrame, relocated, behind the production detour. The tick hook sits on a fake micro update.
    relocated::Routine run;
    run.bind(rva_draw, reinterpret_cast<const void*>(&stub_draw));
    renderer_vtable[14] = reinterpret_cast<void*>(&stub_view);
    inner_object[0] = inner_vtable;
    void* inner = inner_object;
    std::memcpy(middle + 0x60, &inner, 8);
    void* renderer_pointer = renderer;
    std::memcpy(app + 0x140, &renderer_pointer, 8);
    auto* entry = run.load(frame.code.data(), frame.code.size(), layout.render_frame.rva, frame.externals);
    void* app_pointer = app;
    std::memcpy(run.data(rva_app), &app_pointer, 8);
    void* once = reinterpret_cast<void*>(&stub_once);
    void* counter = reinterpret_cast<void*>(&stub_counter);
    std::memcpy(run.data(rva_iat_once), &once, 8);
    std::memcpy(run.data(rva_iat_counter), &counter, 8);
    (void)rva_once;
    smt::configure_render_cap(layout, &fake_clock, hz);
    void* micro = reinterpret_cast<void*>(&fake_micro_update);
    check(MH_CreateHook(entry, reinterpret_cast<void*>(&smt::render_frame_entry), reinterpret_cast<void**>(&smt::original_render_frame)) == MH_OK &&
          MH_CreateHook(micro, reinterpret_cast<void*>(&smt::micro_update_entry), reinterpret_cast<void**>(&smt::original_micro_update)) == MH_OK &&
          MH_EnableHook(MH_ALL_HOOKS) == MH_OK, "production detours on RenderFrame and the tick");
    auto render = reinterpret_cast<void (*)(void*, void*, void*, void*)>(entry);
    void (*volatile micro_update)(void*, void*, void*, void*) = reinterpret_cast<void (*)(void*, void*, void*, void*)>(micro);

    // Paused: no tick. 50 frames 1 ms apart are all drawn, by the engine's own RenderFrame.
    app[0x5d0] = 0;
    for (int i = 0; i < 50; ++i) { now_ms = 1000 + i; render(nullptr, nullptr, nullptr, nullptr); }
    check(draws == 50 && presents == 50, "paused: every frame is drawn");
    check(app[0x5d0] == 0 && flag_wrong == 0, "RenderFrame sets its running byte while drawing and restores it");
    // Running: a tick every 50 ms for 2 s, a frame asked for every 5 ms (inside and between ticks).
    int asked = 0, expected = 0;
    std::uint64_t last_drawn = 1049;
    for (std::uint64_t t = 2000; t < 4000; t += 5) {
        now_ms = t;
        if (t % 50 == 0) micro_update(nullptr, nullptr, nullptr, nullptr);
        ++asked;
        if (t - last_drawn >= 100) { ++expected; last_drawn = t; }
        render(nullptr, nullptr, nullptr, nullptr);
    }
    check(ticks == 40, "every tick reaches the engine's micro update");
    if (draws - 50 != expected) std::fprintf(stderr, "drawn %d, expected %d, asked %d, detour dropped %llu drawn %llu\n", draws - 50, expected, asked,
                     static_cast<unsigned long long>(smt::render_cap_dropped()), static_cast<unsigned long long>(smt::render_cap_drawn()));
    check(draws - 50 == expected && expected >= 19 && expected <= 21, "running: at most 10 frames a second");
    check(smt::render_cap_dropped() == static_cast<std::uint64_t>(asked - expected), "every other frame is dropped and counted");
    // The ticks stop at 3950. Frames until 4200 stay capped; from 4201 every frame is drawn again.
    const int before = draws;
    for (std::uint64_t t = 4000; t <= 4200; t += 5) { now_ms = t; render(nullptr, nullptr, nullptr, nullptr); }
    const int capped_tail = draws - before;
    check(capped_tail <= 3, "within the running window the cap still holds");
    const int resumed = draws;
    for (std::uint64_t t = 4205; t < 4300; t += 5) { now_ms = t; render(nullptr, nullptr, nullptr, nullptr); }
    check(draws - resumed == 19, "after the window, paused again: every frame is drawn");
    check(app[0x5d0] == 0 && flag_wrong == 0 && presents == draws, "every drawn frame ran the engine's RenderFrame to the end");
    check(once_calls == 2 * draws, "both of RenderFrame's guarded one-time calls run for each drawn frame (the stand-in guard stays empty) and none for a dropped one");
    // Mutation: a shorter window from the layout is honoured, so the window is read from the build, not assumed.
    {
        smt::RenderCapLayout short_window = layout;
        short_window.running_window_ms = 50;
        smt::configure_render_cap(short_window, &fake_clock, hz);
        now_ms = 10000; micro_update(nullptr, nullptr, nullptr, nullptr);
        now_ms = 10010; render(nullptr, nullptr, nullptr, nullptr);
        const int at = draws;
        now_ms = 10060; render(nullptr, nullptr, nullptr, nullptr);
        check(draws == at + 1, "60 ms after the tick with a 50 ms window: not running, drawn");
        ++mutations;
    }
    check(MH_DisableHook(MH_ALL_HOOKS) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    const int unhooked = draws;
    render(nullptr, nullptr, nullptr, nullptr);
    check(draws == unhooked + 1, "restored RenderFrame draws directly");
    std::printf("PASS: render cap on %s: RenderFrame (%u call sites) and micro update fingerprints; the engine's RenderFrame "
                "behind the production detour drew %d frames (paused all, running %d of %d asked, resumed all); micro update "
                "hooked and restored; %d mutations caught.\n",
                build->id, layout.call_sites, draws, expected, asked, mutations);
}
