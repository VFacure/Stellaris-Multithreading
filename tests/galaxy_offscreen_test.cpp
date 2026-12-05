// Feature galaxy_offscreen_skip (second word, bit 21): the galaxy map system entry's prepare and update, the camera direction and
// the projection, extracted from the installed executable and run for real at their own RVAs in a fake image. Their
// callees are stubs at their RVAs: the state builder records a prepare, the update's first callee records an update
// (and fails the test if the entry's state was not built on that frame), the projection's transform is a pinhole camera
// that pans, and every other callee returns zero. The GUI frame counter, the view and its camera, the renderer and its
// viewport are the fake image's. The production prepare hook is installed with MinHook and the update's stagger run is
// the production mid-routine hook.
// Over many frames of panning, with entries handed to other systems now and then, every prepare and update is compared
// with a model of the rule: an on-screen entry works exactly when the engine's would, an off-screen one never works
// unless its refresh byte is set, and one that comes back on screen is prepared and updated on that same frame.
// Usage: galaxy_offscreen_test.exe <build-id> <galaxy_offscreen.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "galaxy_offscreen.hpp"
#include "mid_hook.hpp"
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>
#include <vector>
#include "ported.hpp"

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::fflush(stderr); std::_Exit(1); }
}
template <class T> static void put(unsigned char* p, T v) { std::memcpy(p, &v, sizeof v); }
template <class T> static T get(const unsigned char* p) { T v; std::memcpy(&v, p, sizeof v); return v; }

struct External { std::uint32_t kind, offset; std::uint64_t target; };
struct Code { std::uint64_t rva = 0; std::vector<unsigned char> bytes; std::vector<External> externals; };
enum { prepare_code, update_code, onscreen_code, direction_code, projection_code, code_count };

static const smt::GalaxyOffscreenLayout* L = nullptr;
static unsigned char* image = nullptr;
static std::size_t image_size = 0;

// ---- callees: a stub is a 5-byte jump at the callee's RVA to `mov rax, function ; jmp rax` in a spare page -----------
constexpr std::uint64_t spare_stubs = 0x1000, spare_end = 0x3000;
static int stubs_placed = 0;
static void place_stub(std::uint64_t rva, const void* function) {
    const std::uint64_t slot = spare_stubs + 16 * static_cast<std::uint64_t>(stubs_placed++);
    check(slot + 16 <= spare_end, "room for the stubs");
    unsigned char* s = image + slot;
    s[0] = 0x48; s[1] = 0xb8; std::memcpy(s + 2, &function, 8); s[10] = 0xff; s[11] = 0xe0;
    unsigned char* p = image + rva;
    const auto rel = static_cast<std::int32_t>(static_cast<std::int64_t>(slot) - static_cast<std::int64_t>(rva + 5));
    p[0] = 0xe9; std::memcpy(p + 1, &rel, 4);
}

// ---- the world -----------------------------------------------------------------------------------------------------
constexpr int entry_count = 640, frames = 400, workers = 4;
constexpr std::size_t entry_size = 0x940;
constexpr std::int32_t view_width = 1600, view_height = 900;
static unsigned char* entries = nullptr;
static unsigned char universal[0x2000], holder[0x100], system_object[0x100], frame_holder[0x200], frame_object[0x600], zero_int[16];
static unsigned char view_object[0x100], camera_object[0x400], renderer[0x100], viewport[0x100];
static void* universal_vtable[512];
static void* system_vtable[8];
static void* view_vtable[64];
static std::atomic<int> frame_now{0};
static float pan_x = 0, pan_y = 0;           // the camera pans by moving the pinhole's axis
constexpr float focal = 1.0f;                 // ndc = (x - eye - pan) / ((z - eye) * focal)
constexpr float eye[3] = {0.25f, -0.4f, 2.0f};  // the camera's position: systems nearer than z = 2 are behind it

static unsigned char* entry(int i) { return entries + static_cast<std::size_t>(i) * entry_size; }
static int index_of(const void* e) {
    const auto offset = static_cast<const unsigned char*>(e) - entries;
    check(offset >= 0 && offset % static_cast<std::ptrdiff_t>(entry_size) == 0 && offset / static_cast<std::ptrdiff_t>(entry_size) < entry_count,
          "a callee got a pointer that is not an entry");
    return static_cast<int>(offset / static_cast<std::ptrdiff_t>(entry_size));
}

static std::vector<std::atomic<int>> built(entry_count), updated(entry_count);
static std::atomic<int> violations{0};

static std::uint64_t stub_zero() { return 0; }
static std::uint64_t stub_one() { return 1; }
[[noreturn]] static void stub_trap() { check(false, "the engine called a routine the test does not expect"); std::_Exit(1); }
// The state builder (entry, state) and the update's first callee (entry, state).
static std::uint64_t stub_build(unsigned char* e, unsigned char* state) {
    check(state == e + 0x800, "the prepare passes the entry's state");
    built[index_of(e)].store(frame_now.load());
    return 0;
}
static std::uint64_t stub_apply(unsigned char* e, unsigned char* state) {
    check(state == e + 0x800, "the update passes the entry's state");
    const int i = index_of(e);
    if (built[i].load() != frame_now.load()) violations.fetch_add(1);  // an update that applies a state not built this frame
    updated[i].store(frame_now.load());
    return 0;
}
static void* stub_camera(void*) { return camera_object; }
// The projection's transform: (camera, world position, out ndc).
static void stub_ndc(const unsigned char* camera, const float* p, float* out) {
    check(camera == camera_object, "the projection gets the view's camera");
    out[0] = (p[0] - eye[0] - pan_x) / ((p[2] - eye[2]) * focal);
    out[1] = (p[1] - eye[1] - pan_y) / ((p[2] - eye[2]) * focal);
    out[2] = 0.5f;
}

static bool on_screen_model(int i) {
    const auto* p = reinterpret_cast<const float*>(entry(i) + L->entry_position_offset);
    if (!(p[2] - eye[2] > 0)) return false;
    const float nx = (p[0] - eye[0] - pan_x) / ((p[2] - eye[2]) * focal), ny = (p[1] - eye[1] - pan_y) / ((p[2] - eye[2]) * focal);
    const float x = (nx * 0.5f + 0.5f) * view_width, y = (0.5f - ny * 0.5f) * view_height, m = static_cast<float>(L->margin_px);
    return x >= -m && x <= view_width + m && y >= -m && y <= view_height + m;
}

static std::mt19937_64 rng(0xb30);
static float uniform(float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng); }

static void build_world() {
    for (auto& slot : universal_vtable) slot = reinterpret_cast<void*>(&stub_zero);
    // Every child widget is the universal object: a vtable of zero stubs over zeros. The one the update reads through
    // (+0x7f8) is a holder whose +8 is the universal object, an empty list.
    put<void*>(universal, universal_vtable);
    put<void*>(holder, universal_vtable);
    put<void*>(holder + 8, universal);
    for (auto& slot : system_vtable) slot = reinterpret_cast<void*>(&stub_zero);
    system_vtable[1] = reinterpret_cast<void*>(&stub_one);  // the system is shown
    put<void*>(system_object, system_vtable);
    for (auto& slot : view_vtable) slot = reinterpret_cast<void*>(&stub_trap);
    view_vtable[L->camera_slot / 8] = reinterpret_cast<void*>(&stub_camera);
    put<void*>(view_object, view_vtable);
    // The camera looks down +z from the origin: its direction is the column at +8, +0x18, +0x28.
    put<float>(camera_object + 8, 0.0f); put<float>(camera_object + 0x18, 0.0f); put<float>(camera_object + 0x28, 1.0f);
    for (int k = 0; k < 3; ++k) put<float>(camera_object + L->camera_position_offset + 4 * k, eye[k]);
    put<void*>(renderer + L->viewport_object_offset, viewport);
    put<std::int32_t>(viewport + L->viewport_size_offset, view_width);
    put<std::int32_t>(viewport + L->viewport_size_offset + 4, view_height);
    put<void*>(frame_holder + L->frame_object_offset, frame_object);
    put<void*>(image + L->frame_global_rva, frame_holder);
    put<void*>(image + L->view_global_rva, view_object);
    put<void*>(image + L->renderer_global_rva, renderer);
    entries = static_cast<unsigned char*>(VirtualAlloc(nullptr, entry_count * entry_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(entries != nullptr, "allocate the entries");
    for (int i = 0; i < entry_count; ++i) {
        unsigned char* e = entry(i);
        for (const std::size_t field : {0x8, 0x790, 0x7a8, 0x7c8, 0x7d8, 0x7e0, 0x7e8, 0x7f0}) put<void*>(e + field, universal);
        put<void*>(e + 0x7f8, holder);
        put<std::uint32_t>(e + L->system_id_offset, 0x1000000u + static_cast<std::uint32_t>(i * 7 + (i >> 3)));
        // Some systems behind the camera (far behind, or nearer than its z), the rest over a field four screens wide.
        const float z = i % 23 == 0 ? -uniform(1, 5) : uniform(1.2f, 7);
        put<float>(e + L->entry_position_offset, eye[0] + uniform(-4, 4) * std::fabs(z - eye[2]));
        put<float>(e + L->entry_position_offset + 4, eye[1] + uniform(-4, 4) * std::fabs(z - eye[2]));
        put<float>(e + L->entry_position_offset + 8, z);
        built[i] = -1; updated[i] = -1;
    }
}

using EntryCall = void (*)(void*);
static EntryCall prepare_call = nullptr, update_call = nullptr;

// Runs one frame's two parallel-fors: every entry's prepare, then every entry's update, on `threads` threads, each entry
// on one thread per phase, as the engine's bodies hand them out.
static void run_phase(EntryCall call, int threads) {
    if (threads == 1) { for (int i = 0; i < entry_count; ++i) call(entry(i)); return; }
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t)
        pool.emplace_back([=] { for (int i = t; i < entry_count; i += threads) call(entry(i)); });
    for (auto& th : pool) th.join();
}

struct Totals { long skipped = 0, refreshed = 0, prepared = 0, updated = 0, offscreen_due = 0; };
// engine: nothing hooked. feature: both hooks. all_on: both hooks, no view object (every entry counts as on screen).
// ahead_on: both hooks, a zero viewport (every entry in front of the camera counts as on screen). prepare_off: the
// update's run only, the prepare the engine's.
enum class Mode { engine, feature, all_on, ahead_on, prepare_off };
static bool ahead(int i) { return get<float>(entry(i) + L->entry_position_offset + 8) - eye[2] > 0; }
static std::vector<char> stale_model(entry_count, 0);

static Totals run_frames(Mode mode, int threads, int count, bool reassign) {
    Totals totals;
    for (int f = 0; f < count; ++f) {
        const int frame = frame_now.load() + 1;
        frame_now.store(frame);
        put<std::uint64_t>(frame_object + L->frame_counter_offset, static_cast<std::uint64_t>(frame));
        pan_x = 3.0f * std::sin(frame * 0.05f);
        pan_y = 2.0f * std::cos(frame * 0.037f);
        std::vector<char> forced(entry_count), on(entry_count), due(entry_count);
        for (int i = 0; i < entry_count; ++i) {
            if (reassign && std::uniform_int_distribution<int>(0, 60)(rng) == 0) entry(i)[L->refresh_offset] = 1;
            forced[i] = entry(i)[L->refresh_offset] != 0;
            on[i] = mode == Mode::all_on || (mode == Mode::ahead_on ? ahead(i) : on_screen_model(i));
            due[i] = ((static_cast<std::uint8_t>(get<std::uint32_t>(entry(i) + L->system_id_offset)) + frame) & 3) == 0;
        }
        run_phase(prepare_call, threads);
        run_phase(update_call, threads);
        for (int i = 0; i < entry_count; ++i) {
            const bool stale = stale_model[i];
            bool build, update, stale_after = stale;
            if (mode == Mode::engine) {
                build = update = forced[i] || due[i];
            } else if (mode == Mode::prepare_off) {
                build = forced[i] || due[i];
                update = forced[i] || (due[i] && !stale);
            } else if (forced[i]) {
                build = update = true;
                stale_after = false;
            } else if (stale) {
                build = update = on[i];
                stale_after = !on[i];
            } else {
                build = update = due[i] && on[i];
                stale_after = due[i] && !on[i];
            }
            if (mode == Mode::engine && due[i] && !on_screen_model(i)) ++totals.offscreen_due;
            const bool did_build = built[i].load() == frame, did_update = updated[i].load() == frame;
            if (did_build != build || did_update != update) {
                std::fprintf(stderr, "frame %d entry %d (forced %d due %d on %d stale %d): built %d/%d updated %d/%d\n", frame, i,
                             forced[i], due[i], on[i], stale, did_build, build, did_update, update);
                check(false, "a prepare or update differs from the rule");
            }
            check(!entry(i)[L->refresh_offset], "the refresh byte is clear after the update");
            if (mode != Mode::engine) check(smt::galaxy_offscreen_is_stale(entry(i)) == stale_after, "the stale set matches the rule");
            totals.prepared += build;
            totals.updated += update;
            stale_model[i] = stale_after;
        }
    }
    check(violations.load() == 0, "no update applied a state that was not built on its frame");
    return totals;
}

// A fault inside the fake image names its RVA, so a failure points at the engine instruction that met the test's world. A
// vectored handler sees it first: code in the fake image has no unwind data.
static LONG WINAPI report_fault(EXCEPTION_POINTERS* info) {
    const auto at = reinterpret_cast<std::uintptr_t>(info->ExceptionRecord->ExceptionAddress);
    const auto base = reinterpret_cast<std::uintptr_t>(image);
    if (image && at >= base && at < base + image_size)
        std::fprintf(stderr, "FAIL: fault %#lx at RVA %#llx (rcx %#llx rsi %#llx)\n", info->ExceptionRecord->ExceptionCode,
                     static_cast<unsigned long long>(at - base), static_cast<unsigned long long>(info->ContextRecord->Rcx),
                     static_cast<unsigned long long>(info->ContextRecord->Rsi));
    else
        std::fprintf(stderr, "FAIL: fault %#lx at %#llx outside the fake image\n", info->ExceptionRecord->ExceptionCode,
                     static_cast<unsigned long long>(at));
    std::fflush(stderr);
    std::_Exit(1);
}

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(1, &report_fault);
    check(argc == 3, "usage: galaxy_offscreen_test <build-id> <galaxy_offscreen.bin>");
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build != nullptr, "known build id");
    check((build->features2 & smt::bit(smt::Feature2::galaxy_offscreen_skip)) != 0, "the build offers galaxy_offscreen_skip");
    L = &build->galaxy_offscreen;
    image_size = build->image_size;

    FILE* input = std::fopen(argv[2], "rb");
    check(input != nullptr, "open the private galaxy off-screen fixture");
    char magic[8];
    std::uint32_t routine_count = 0;
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTGOS01", 8) && std::fread(&routine_count, 4, 1, input) == 1 &&
          routine_count == code_count, "fixture header");
    Code code[code_count];
    for (auto& c : code) {
        std::uint32_t size = 0, externals = 0;
        check(std::fread(&c.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "routine header");
        c.bytes.resize(size);
        check(std::fread(c.bytes.data(), 1, size, input) == size && std::fread(&externals, 4, 1, input) == 1, "routine bytes");
        c.externals.resize(externals);
        for (auto& e : c.externals)
            check(std::fread(&e.kind, 4, 1, input) == 1 && std::fread(&e.offset, 4, 1, input) == 1 && std::fread(&e.target, 8, 1, input) == 1,
                  "external");
    }
    std::uint32_t block_count = 0;
    check(std::fread(&block_count, 4, 1, input) == 1, "constant count");
    struct Block { std::uint64_t rva; std::vector<unsigned char> bytes; };
    std::vector<Block> blocks(block_count);
    for (auto& b : blocks) {
        std::uint32_t size = 0;
        check(std::fread(&b.rva, 8, 1, input) == 1 && std::fread(&size, 4, 1, input) == 1, "constant header");
        b.bytes.resize(size);
        check(std::fread(b.bytes.data(), 1, size, input) == size, "constant bytes");
    }
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    const smt::Routine* named[code_count] = {&L->prepare, &L->update, &L->onscreen, &L->direction, &L->projection};
    for (int k = 0; k < code_count; ++k)
        check(code[k].rva == named[k]->rva && smt::routine_matches(*named[k], code[k].bytes.data(), code[k].bytes.size()),
              "fixture routines are the build's routines");

    image = static_cast<unsigned char*>(VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    check(image != nullptr, "allocate the fake image");
    for (const auto& c : code) std::memcpy(image + c.rva, c.bytes.data(), c.bytes.size());
    for (const auto& b : blocks) std::memcpy(image + b.rva, b.bytes.data(), b.bytes.size());
    check(smt::galaxy_offscreen_routines_match(image, *L), "the fake image holds the reviewed routines and run");

    // Every direct callee of the routines that run is a stub; the ones the test reads are named.
    const auto inside_code = [&](std::uint64_t rva) {
        for (const auto& c : code) if (rva >= c.rva && rva < c.rva + c.bytes.size()) return true;
        return false;
    };
    std::vector<std::uint64_t> stubbed;
    const std::uint64_t state_builder = P(0x178d7c0), first_update_callee = P(0x178b1a0), transform = P(0x1c2ad40);
    for (const int k : {prepare_code, update_code, direction_code, projection_code})
        for (const auto& e : code[k].externals) {
            if (e.kind > 1 || inside_code(e.target)) continue;
            bool seen = false;
            for (const auto s : stubbed) seen |= s == e.target;
            if (seen) continue;
            stubbed.push_back(e.target);
            const void* function = e.target == state_builder ? reinterpret_cast<const void*>(&stub_build)
                                 : e.target == first_update_callee ? reinterpret_cast<const void*>(&stub_apply)
                                 : e.target == transform ? reinterpret_cast<const void*>(&stub_ndc)
                                 : k == direction_code ? reinterpret_cast<const void*>(&stub_trap)
                                 : reinterpret_cast<const void*>(&stub_zero);
            place_stub(e.target, function);
        }
    // The update's globals: no system registry (the null system is shown), and a zero for the one it dereferences.
    put<void*>(image + P(0x33408f0), system_object);
    put<void*>(image + P(0x3381738), zero_int);
    build_world();
    FlushInstructionCache(GetCurrentProcess(), image, image_size);
    prepare_call = reinterpret_cast<EntryCall>(image + L->prepare.rva);
    update_call = reinterpret_cast<EntryCall>(image + L->update.rva);

    // 1. The engine alone: every due or refreshed entry is prepared and updated, on or off screen.
    const Totals engine = run_frames(Mode::engine, 1, 40, true);
    check(engine.offscreen_due > 0 && engine.prepared > 0, "the engine prepares off-screen systems");

    // 2. The feature. With the run alone and nothing stale, the update is the engine's.
    smt::configure_galaxy_offscreen(image, *L);
    smt::MidHookSpec spec = smt::galaxy_offscreen_update_spec(image, *L);
    smt::MidHook hook;
    check(smt::prepare_mid_hooks(&spec, 1, &hook), "prepare the update's run");
    check(smt::apply_mid_hooks(&hook, 1), "write the update's run");
    run_frames(Mode::prepare_off, 1, 12, true);
    check(MH_Initialize() == MH_OK, "MinHook");
    check(MH_CreateHook(image + L->prepare.rva, reinterpret_cast<void*>(&smt::galaxy_prepare_entry),
                        reinterpret_cast<void**>(&smt::original_galaxy_prepare)) == MH_OK &&
          MH_EnableHook(image + L->prepare.rva) == MH_OK, "hook the prepare");
    const Totals one = run_frames(Mode::feature, 1, frames, true);
    const Totals many = run_frames(Mode::feature, workers, frames, true);
    check(smt::galaxy_offscreen_skipped() > 0 && smt::galaxy_offscreen_refreshed() > 0 && smt::galaxy_offscreen_updates_skipped() > 0,
          "prepares and updates were skipped, and stale entries refreshed");
    check(smt::galaxy_offscreen_prepared_on_screen() > 0 && smt::galaxy_offscreen_unreadable() == 0,
          "due entries in view are counted as prepared on screen, and a readable camera counts nothing unreadable");
    std::printf("engine: %ld due prepares off screen in 40 frames; feature: %ld + %ld prepares, %llu skipped, %llu updates "
                "skipped, %llu stale entries refreshed on return\n", engine.offscreen_due, one.prepared, many.prepared,
                static_cast<unsigned long long>(smt::galaxy_offscreen_skipped()),
                static_cast<unsigned long long>(smt::galaxy_offscreen_updates_skipped()),
                static_cast<unsigned long long>(smt::galaxy_offscreen_refreshed()));

    // 3. What the test cannot read counts as on screen: a zero viewport (behind the camera is still off), then no view
    // object at all. Stale entries come back.
    const auto skipped_before = smt::galaxy_offscreen_skipped();
    const auto unreadable_before = smt::galaxy_offscreen_unreadable();
    put<std::int32_t>(viewport + L->viewport_size_offset, 0);
    run_frames(Mode::ahead_on, workers, 8, true);
    check(smt::galaxy_offscreen_skipped() > skipped_before, "a zero viewport still skips systems behind the camera");
    check(smt::galaxy_offscreen_unreadable() > unreadable_before, "a zero viewport is counted as unreadable");
    put<std::int32_t>(viewport + L->viewport_size_offset, view_width);
    run_frames(Mode::feature, 1, 40, true);
    put<void*>(image + L->view_global_rva, nullptr);
    const auto skipped_view = smt::galaxy_offscreen_skipped();
    const auto unreadable_view = smt::galaxy_offscreen_unreadable();
    run_frames(Mode::all_on, 1, 8, true);
    check(smt::galaxy_offscreen_skipped() == skipped_view, "no view object skips nothing");
    check(smt::galaxy_offscreen_unreadable() > unreadable_view, "no view object is counted as unreadable");
    put<void*>(image + L->view_global_rva, view_object);
    run_frames(Mode::feature, workers, 40, true);

    // 4. The prepare unhooked: stale entries stay skipped by the update only; then the run restores to the engine's bytes.
    check(MH_DisableHook(image + L->prepare.rva) == MH_OK, "unhook the prepare");
    run_frames(Mode::prepare_off, 1, 8, true);
    check(smt::apply_mid_hooks(&hook, 1, true), "restore the update's run");
    check(std::memcmp(image + L->run.site, L->run.original, L->run.length) == 0, "the run holds its original bytes again");
    run_frames(Mode::engine, workers, 8, true);
    std::printf("PASS galaxy_offscreen_skip: %d entries, %d frames on 1 and %d threads; game was not launched\n", entry_count, frames,
                workers);
    return 0;
}
