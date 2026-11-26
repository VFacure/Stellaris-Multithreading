// Feature fleet_reinforce_throttle (bit 33554432): the fleet manager's template grid update and the view update that
// calls it, extracted from the installed executable. The fingerprints are checked at the routines' own RVAs in a fake
// image. The grid update itself (1 KB of GUI code) is not run: a stand-in takes the same four registers behind the
// production detour. The view update is played the way 0x125b660 runs: it sets its expensive-frame flag one frame in
// eight, calls the grid update from the reviewed site with the controller inside the view, runs its expensive pass if
// the flag is still set, and clears the flag at the end.
// Usage: fleet_reinforce_throttle_test.exe <build-id> <fleet_reinforce_throttle.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "fleet_reinforce_throttle.hpp"
#include "gui_cache.hpp"
#include "smt_api.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}

static unsigned char view[0x4000];
static void* seen[4];
__attribute__((noinline)) static std::uint64_t stand_in_grid(void* controller, void* templates, void* window, void* grid) {
    seen[0] = controller; seen[1] = templates; seen[2] = window; seen[3] = grid;
    asm volatile("");
    return 0x1234567890abcdefull;
}

// sub rsp,28h ; mov rax,target ; call rax ; add rsp,28h ; ret. The call returns to stub+16.
static unsigned char* make_site(unsigned char* at, void* target) {
    unsigned char* p = at;
    *p++ = 0x48; *p++ = 0x83; *p++ = 0xec; *p++ = 0x28;
    *p++ = 0x48; *p++ = 0xb8; std::memcpy(p, &target, 8); p += 8;
    *p++ = 0xff; *p++ = 0xd0;
    *p++ = 0x48; *p++ = 0x83; *p++ = 0xc4; *p++ = 0x28;
    *p++ = 0xc3;
    return at + 16;
}

static std::uint64_t now_ms = 0;
static std::uint64_t fake_clock() { return now_ms; }
using Grid = std::uint64_t (*)(void*, void*, void*, void*);

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::fleet_reinforce_throttle), "named build offers the reinforce throttle");
    const auto& layout = build->fleet_reinforce_throttle;
    check(layout.interval_ms == 1000 && layout.controller_offset == 0x690 && layout.flag_offset == 0x32f0 && layout.site_count == 1,
          "reviewed policy and layout");
    check(layout.flag_offset < sizeof(view) && layout.controller_offset < sizeof(view), "the stand-in view holds both fields");
    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private fixture");
    char magic[8];
    std::uint32_t size = 0, sites = 0, length = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTRNF01", 8), "fixture header");
    check(std::fread(&size, 4, 1, input) == 1 && size == layout.grid_update.size, "grid update header");
    std::vector<unsigned char> grid(size);
    check(std::fread(grid.data(), 1, size, input) == size, "grid update bytes");
    check(std::fread(&sites, 4, 1, input) == 1 && sites == 1, "site count");
    std::uint64_t site = 0, span_rva = 0;
    check(std::fread(&site, 8, 1, input) == 1 && std::fread(&span_rva, 8, 1, input) == 1 && std::fread(&length, 4, 1, input) == 1 &&
          length < 0x10000, "site header");
    std::vector<unsigned char> span(length);
    check(std::fread(span.data(), 1, length, input) == length && std::fgetc(input) == EOF, "site span and end");
    std::fclose(input);
    check(site == layout.sites[0].site && span_rva == layout.sites[0].routine.rva, "fixture site is the build's site");

    // Fingerprints through the production check.
    std::uint64_t top = layout.grid_update.rva + layout.grid_update.size;
    if (span_rva + span.size() > top) top = span_rva + span.size();
    const std::size_t image_size = (top + 0xfff) & ~std::uint64_t{0xfff};
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    std::memcpy(image + layout.grid_update.rva, grid.data(), grid.size());
    std::memcpy(image + span_rva, span.data(), span.size());
    check(!smt::fleet_reinforce_throttle_routines_match(image, *build), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, image_size, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::fleet_reinforce_throttle_routines_match(image, *build), "the grid update and the view update match");
    int mutations = 0;
    // The grid update, the view update's flag store (0x125b814 on 4.6.0), its flag clear, and the call's target.
    for (std::uint64_t at : {layout.grid_update.rva + 0x40, span_rva + 0x1b6, span_rva + span.size() - 0x40, site + 2}) {
        image[at] ^= 0x01;
        check(!smt::fleet_reinforce_throttle_routines_match(image, *build), "a modified routine or call target is refused");
        image[at] ^= 0x01;
        ++mutations;
    }
    {
        smt::BuildAdapter off = *build;
        off.fleet_reinforce_throttle.interval_ms = 0;
        check(!smt::fleet_reinforce_throttle_routines_match(image, off), "a layout without an interval is refused");
        off = *build;
        off.fleet_reinforce_throttle.controller_offset = 0;
        check(!smt::fleet_reinforce_throttle_routines_match(image, off), "a layout without the controller is refused");
        mutations += 2;
    }

    // The stand-in behind the production detour, called from a stub registered as the site.
    auto* stubs = static_cast<unsigned char*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(stubs, "site stub");
    void* target = reinterpret_cast<void*>(&stand_in_grid);
    const auto call_site = reinterpret_cast<Grid>(stubs);
    const unsigned char* site_return = make_site(stubs, target);
    FlushInstructionCache(GetCurrentProcess(), stubs, 0x1000);
    const auto* base = image;
    const smt::GuiCallSite test_site{reinterpret_cast<std::uintptr_t>(site_return) - 5 - reinterpret_cast<std::uintptr_t>(base), {}};
    smt::ReinforceThrottleLayout test_layout = layout;
    test_layout.sites = &test_site;
    smt::configure_fleet_reinforce_throttle(base, test_layout, &fake_clock);
    check(MH_Initialize() == MH_OK && MH_CreateHook(target, reinterpret_cast<void*>(&smt::grid_update_entry),
                                                     reinterpret_cast<void**>(&smt::original_grid_update)) == MH_OK &&
          MH_EnableHook(target) == MH_OK, "production detour on the stand-in grid update");
    unsigned char* flag = view + layout.flag_offset;
    void* controller = view + layout.controller_offset;
    void* a = reinterpret_cast<void*>(0x1111), *b = reinterpret_cast<void*>(0x2222), *c = reinterpret_cast<void*>(0x3333);
    Grid volatile direct = &stand_in_grid;

    // One view update, as 0x125b660 runs it. Returns whether the expensive pass ran.
    int frame = 0;
    auto view_update = [&]() {
        if (!*flag) *flag = (frame++ % 8) == 0;
        const std::uint64_t r = call_site(controller, a, b, c);
        check(r == 0x1234567890abcdefull && seen[0] == controller && seen[1] == a && seen[2] == b && seen[3] == c,
              "the grid update gets its four registers and its result is returned");
        const bool expensive = *flag != 0;
        *flag = 0;
        return expensive;
    };

    // Other callers never touch the flag.
    *flag = 1;
    direct(controller, a, b, c);
    check(*flag == 1, "another caller of the grid update leaves the flag alone");
    *flag = 0;
    // The window opened: the first expensive frame passes.
    now_ms = 100000;
    check(view_update() && smt::fleet_reinforce_throttle_passed() == 1, "the first expensive frame runs its pass");
    // Ten seconds at 60 frames a second: one in eight frames is expensive, at most one pass a second.
    int passes = 1, expensive_frames = 1;
    std::uint64_t last = now_ms;
    for (int i = 0; i < 600; ++i) {
        now_ms += 16;
        const bool was_due = frame % 8 == 0;
        if (view_update()) {
            ++passes;
            check(now_ms - last >= 1000, "never two passes within a second");
            last = now_ms;
        }
        expensive_frames += was_due;
    }
    if (passes < 9 || passes > 11)
        std::fprintf(stderr, "passes %d of %d expensive frames\n", passes, expensive_frames);
    check(passes >= 9 && passes <= 11, "about one pass a second");
    check(smt::fleet_reinforce_throttle_held() == static_cast<std::uint64_t>(expensive_frames - passes) &&
          smt::fleet_reinforce_throttle_passed() == static_cast<std::uint64_t>(passes), "every expensive frame held or passed, counted");
    // A frame without the flag is left alone and not counted.
    {
        const auto held = smt::fleet_reinforce_throttle_held(), passed_now = smt::fleet_reinforce_throttle_passed();
        *flag = 0;
        call_site(controller, a, b, c);
        check(*flag == 0 && smt::fleet_reinforce_throttle_held() == held && smt::fleet_reinforce_throttle_passed() == passed_now,
              "a frame without the flag is not counted");
    }
    // The window closed for a while: the next expensive frame passes at once.
    now_ms += 5000;
    *flag = 1;
    call_site(controller, a, b, c);
    check(*flag == 1, "after a pause, the next expensive frame passes");
    *flag = 0;
    // Another thread through the site: left alone.
    now_ms += 10;
    struct Ask { Grid site; void* controller; } ask{call_site, controller};
    *flag = 1;
    HANDLE thread = CreateThread(nullptr, 0, [](void* p) -> DWORD {
        auto* q = static_cast<Ask*>(p);
        q->site(q->controller, nullptr, nullptr, nullptr);
        return 0;
    }, &ask, 0, nullptr);
    check(thread && WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0, "second thread");
    CloseHandle(thread);
    check(*flag == 1, "a second thread never clears the flag");
    // The same thread within the interval: held.
    call_site(controller, a, b, c);
    check(*flag == 0, "the GUI thread within the interval holds the pass back");
    // The boundary: 999 ms after a pass is held, 1000 ms passes.
    now_ms += 5000;
    *flag = 1; call_site(controller, a, b, c); check(*flag == 1, "a pass");
    now_ms += 999;
    *flag = 1; call_site(controller, a, b, c); check(*flag == 0, "999 ms later: held");
    now_ms += 1;
    *flag = 1; call_site(controller, a, b, c); check(*flag == 1, "1000 ms later: passes");
    // A fresh start with the clock still under one interval: the first expensive frame passes all the same.
    smt::configure_fleet_reinforce_throttle(base, test_layout, &fake_clock);
    now_ms = 300;
    *flag = 1; call_site(controller, a, b, c); check(*flag == 1, "the first pass after start-up, whatever the clock reads");
    *flag = 0;
    // Mutation: a wrong flag offset in the layout clears some other byte and leaves the pass running.
    {
        smt::ReinforceThrottleLayout wrong = test_layout;
        wrong.flag_offset = layout.flag_offset + 1;
        smt::configure_fleet_reinforce_throttle(base, wrong, &fake_clock);
        now_ms += 5000;
        frame = 0;
        int ran = 0;
        for (int i = 0; i < 64; ++i) { now_ms += 16; ran += view_update(); view[layout.flag_offset + 1] = 0; }
        check(ran > 2, "mutation: a wrong flag offset throttles nothing");
        ++mutations;
        smt::configure_fleet_reinforce_throttle(base, test_layout, &fake_clock);
    }
    check(MH_DisableHook(target) == MH_OK && MH_RemoveHook(target) == MH_OK && MH_Uninitialize() == MH_OK, "unhooked");
    std::printf("PASS: fleet reinforce throttle on %s: grid update and fleet manager view update fingerprinted; over 10 s at 60 "
                "frames a second, %d of %d expensive frames ran their pass, never two within a second; registers and result "
                "passed through; other callers, other threads and unflagged frames left alone; %d mutations caught.\n",
                build->id, passes, expensive_frames, mutations);
}
