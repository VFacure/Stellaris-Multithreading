// Feature frame_day_batch (second word, bit 24): the production hook on the tick runner, driven by the engine's
// own CInGameIdler::CheckTick (extracted from the installed executable, the tick_batch fixture), with and without
// tick_batch's production hook in front of it. A stand-in tick runner runs the posted commands in order: each tick
// command advances the tick of the day, the day turns over at tick 10, and on the AI tick (4) the AI posts a command,
// which the next run executes first. A frame is the idler frame's order: the tick runner (hooked), the idler's slot
// +0x118, then the GUI pass, whose CheckTick queues the next batch.
//
// Checked:
// - at the fastest speed a frame runs one whole day (one GUI pass a day instead of two with tick_batch, five without),
//   never more than 10 ticks between GUI passes, every day reaches the GUI, and each run is followed by slot +0x118 and
//   CheckTick before the next run, as between two frames; the AI's commands run before the next tick;
// - the budget: a slow day stops the extra rounds, and the GUI keeps its pace;
// - no extra round at slower speeds, in multiplayer, with g_nTicksPerTurn above 1, paused or stopped, for another idler
//   class or session, with no in-game idler or game state, when the game state changes, or inside a nested call;
// - the start-up check: each of the four routines and each vtable slot in a fake image, and the layout's fields.
// Usage: frame_day_batch_test.exe <build-id> <tick_batch.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "frame_day_batch.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include "tick_batch.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
#include "ported.hpp"

static std::string stage = "start";
static void check(bool ok, const std::string& message) {
    if (!ok) { std::fprintf(stderr, "FAIL (%s): %s\n", stage.c_str(), message.c_str()); std::exit(1); }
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

// ---- the engine world CheckTick touches (4.6.0; as in tick_batch_test) ----------------------------------------------
const std::uint64_t rva_state = P(0x3340908), rva_app = P(0x3341138), rva_min_players = P(0x3337078), rva_network = P(0x3457b18),
                        rva_turn_times = P(0x2588630), rva_ten = P(0x2588320), rva_commands = P(0x3341a9c), rva_per_turn = P(0x2a1c844),
                        rva_new = P(0x21da170), rva_post = P(0x68d690);
constexpr float turn_times[5] = {0.3f, 0.15f, 0.075f, 0.04f, 0.0f};

// The command queue: CheckTick posts tick commands ('T'); the AI posts its command ('A') on the AI tick. A run executes
// what was queued when it began; what is posted during a run waits for the next run, as the engine's AI commands do.
static std::deque<char> queue;
static void* stub_new(std::size_t size) { return std::calloc(1, size); }
static void stub_post(void* command, int) { queue.push_back('T'); std::free(command); }

static unsigned char state[0x200], other_state[0x200], app[0x200], view_holder[0x80], view[0xb00], network[0x400], players[0x68 * 4];
static void* view_vtable[16];
static void* stub_view(void*) { return view; }

struct Engine {
    relocated::Routine run;
    unsigned char* entry = nullptr;
    std::int32_t* commands = nullptr;
    std::int32_t* per_turn = nullptr;
    void load(const Routine& r, std::uint64_t rva) {
        void* p = state;
        std::memcpy(run.data(rva_state), &p, 8);
        p = app;
        std::memcpy(run.data(rva_app), &p, 8);
        p = network;
        std::memcpy(run.data(rva_network), &p, 8);
        std::memset(run.data(rva_min_players), 0, 4);
        std::memcpy(run.data(rva_turn_times), turn_times, sizeof turn_times);
        const std::int32_t ten = 10, two = 2, one = 1;
        std::memcpy(run.data(rva_ten), &ten, 4);
        commands = reinterpret_cast<std::int32_t*>(run.data(rva_commands));
        *commands = two;
        per_turn = reinterpret_cast<std::int32_t*>(run.data(rva_per_turn));
        *per_turn = one;
        run.bind(rva_new, reinterpret_cast<const void*>(&stub_new));
        run.bind(rva_post, reinterpret_cast<const void*>(&stub_post));
        entry = run.load(r.code.data(), r.code.size(), rva, r.externals);
    }
    unsigned char** state_slot() { return reinterpret_cast<unsigned char**>(run.data(rva_state)); }
};

// ---- the stand-in idler, its session, the tick runner and the log -----------------------------------------------------
static std::int32_t get32(const unsigned char* p) { std::int32_t v; std::memcpy(&v, p, 4); return v; }
static void put32(unsigned char* p, std::int32_t v) { std::memcpy(p, &v, 4); }
static std::int32_t tick_of_day() { return get32(state + 8); }
static std::int32_t day() { return get32(state + 0xc4); }
static std::int64_t absolute() { return std::int64_t{day()} * 10 + tick_of_day(); }

struct alignas(16) Idler { unsigned char bytes[0xc00]; };
static Idler idler{};
static void* in_game_idler = nullptr;
static unsigned char session[0x40];
static void* idler_vtable[0x40];
static std::string events;              // R run, S slot +0x118, C CheckTick, G a GUI pass
static std::uint64_t fake_ms = 0;
static std::uint64_t ms_per_tick = 0;
static std::vector<std::int64_t> ai_posted;   // the absolute tick each AI command was posted at, in order
static std::size_t ai_done = 0;
static int nested_calls = 0;            // >0: the run calls the hook once more from inside (a nested frame)
static bool swap_state = false;         // the run replaces the game state (a load)
static unsigned char** state_global = nullptr;

static int runner_depth = 0;            // >0 while a run executes: slot +0x118 and CheckTick must never run then
static void stub_runner(void* s) {
    check(s == session, "the tick runner gets the frame's session");
    events += 'R';
    struct Depth { Depth() { ++runner_depth; } ~Depth() { --runner_depth; } } depth;
    // A nested call, before this run executes anything: it may only run, never add a round inside this run.
    if (nested_calls > 0) { --nested_calls; smt::tick_runner_entry(s); }
    std::deque<char> now;
    now.swap(queue);
    for (char c : now) {
        if (c == 'A') {
            check(ai_done < ai_posted.size() && ai_posted[ai_done] == absolute(), "an AI command runs before the next tick");
            ++ai_done;
            continue;
        }
        std::int32_t t = tick_of_day() + 1, d = day();
        if (t == 10) { t = 0; ++d; }
        put32(state + 8, t);
        put32(state + 0xc4, d);
        fake_ms += ms_per_tick;
        if (t == 4) { queue.push_back('A'); ai_posted.push_back(absolute()); }
    }
    if (swap_state) { *state_global = other_state; swap_state = false; }
}
static void stub_after_run(void* self) {
    check(self == idler.bytes && runner_depth == 0, "slot +0x118 gets the idler, outside any run");
    events += 'S';
}
static smt::FrameCheckTick engine_check_tick = nullptr;
static std::uint64_t logged_check_tick(void* self, float seconds) {
    check(runner_depth == 0, "CheckTick runs outside any run");
    events += 'C';
    return engine_check_tick(self, seconds);
}
static std::uint64_t test_clock() { return fake_ms; }

static std::vector<std::int64_t> gui_seen;
static std::vector<std::string> pass_lines;
static void capture_line(const char* line) { pass_lines.emplace_back(line); }
// The GUI pass of the frame before the first one: the first batch is queued, unlogged.
static void prime() { engine_check_tick(idler.bytes, 1.0f / 60); }
// AI commands posted and not yet run are still in the queue; every other one ran before the next tick (stub_runner).
static bool ai_accounted() {
    std::size_t pending = 0;
    for (char c : queue) pending += c == 'A';
    return ai_done + pending == ai_posted.size();
}
// One frame of the idler: the tick runner through the hook (or plain), slot +0x118, then the GUI pass's CheckTick.
static void frame(bool hooked) {
    if (hooked) smt::tick_runner_entry(session); else stub_runner(session);
    stub_after_run(idler.bytes);
    events += 'G';
    gui_seen.push_back(absolute());
    logged_check_tick(idler.bytes, 1.0f / 60);
}

static void reset_world(std::int32_t tick, std::int32_t at_day) {
    queue.clear(); events.clear(); gui_seen.clear(); ai_posted.clear(); ai_done = 0;
    put32(state + 8, tick); put32(state + 0xc4, at_day);
    fake_ms = 0;
}
static void set_speed(std::int32_t speed) { put32(idler.bytes + 0x590, speed); }

// Frames until `days` days have passed; returns the frame count.
static int run_days(bool hooked, int days) {
    prime();
    const std::int32_t start = day();
    int frames = 0;
    while (day() - start < days) { frame(hooked); check(++frames < 100000, "the game advances"); }
    return frames;
}

// The order between GUI passes: every run is followed by S then C, and nothing else happens.
static void check_order(const std::string& what) {
    std::string flat;
    for (char c : events) if (c != 'G') flat += c;
    check(flat.size() % 3 == 0, what + ": whole rounds");
    for (std::size_t i = 0; i < flat.size(); i += 3) check(flat.compare(i, 3, "RSC") == 0, what + ": run, slot +0x118, CheckTick");
}
static int max_ticks_between_gui() {
    int most = 0;
    for (std::size_t i = 1; i < gui_seen.size(); ++i) most = std::max(most, static_cast<int>(gui_seen[i] - gui_seen[i - 1]));
    return most;
}

// ---- the start-up check in a fake image --------------------------------------------------------------------------------
static std::string hex_of(const unsigned char* p, std::size_t n) { char h[65]; check(smt::sha256_memory(p, n, h), "sha"); return h; }

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::tick_batch) && (build->features2 & smt::bit(smt::Feature2::frame_day_batch)),
          "the named build offers tick_batch and frame_day_batch");
    const auto& l = build->frame_day_batch;
    const auto& t = build->tick_batch;
    check(l.tick_runner.rva == P(0x1dc7a0) && l.idler_frame.rva == P(0x3ce320) && l.per_frame.rva == P(0xa321e0) &&
          l.after_run.rva == P(0xa31f10) && l.idler_global_rva == P(0x3341140) && l.idler_vtable_rva == P(0x2588648) &&
          l.frame_slot == 0x58 && l.per_frame_slot == 0x110 && l.after_run_slot == 0x118 && l.session_offset == 0x140 &&
          l.state_day_offset == 0xc4 && l.budget_ms == 100, "reviewed layout");
    check(t.game_state_global_rva == rva_state && t.turn_times_rva == rva_turn_times && t.ticks_per_turn_rva == rva_per_turn &&
          t.state_tick_offset == 8 && t.idler_speed_offset == 0x590 && t.idler_multiplayer_offset == 0x180 &&
          t.speed_count == 5 && t.day_ticks == 10 && t.ai_tick == 4, "tick_batch's reviewed layout");

    stage = "start-up check";
    // 1. The start-up check: four routines of stand-in bytes and the vtable at their RVAs, in a fake image.
    int refusals = 0;
    {
        const std::size_t span = 0x2600000;
        auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, span, MEM_RESERVE, PAGE_NOACCESS));
        check(image, "reserve the fake image");
        smt::BuildAdapter local = *build;
        auto& fl = local.frame_day_batch;
        smt::Routine* routines[] = {&fl.tick_runner, &fl.idler_frame, &fl.per_frame, &fl.after_run};
        std::string digests[4];
        unsigned seed = 7;
        auto commit = [&](std::uintptr_t rva, std::size_t size, DWORD protect) {
            const std::uintptr_t first = rva & ~std::uintptr_t{0xfff}, last = (rva + size + 0xfff) & ~std::uintptr_t{0xfff};
            check(VirtualAlloc(image + first, last - first, MEM_COMMIT, protect) != nullptr, "commit fake pages");
        };
        for (int i = 0; i < 4; ++i) {
            commit(routines[i]->rva, routines[i]->size, PAGE_READWRITE);
            for (std::size_t b = 0; b < routines[i]->size; ++b) image[routines[i]->rva + b] = static_cast<unsigned char>((seed = seed * 1103515245u + 12345u) >> 16);
            digests[i] = hex_of(image + routines[i]->rva, routines[i]->size);
            routines[i]->sha256 = digests[i].c_str();
        }
        commit(fl.idler_vtable_rva, 0x140, PAGE_READWRITE);
        const struct { std::uint32_t slot; std::uintptr_t rva; } slots[] = {
            {fl.frame_slot, fl.idler_frame.rva}, {fl.per_frame_slot, fl.per_frame.rva}, {fl.after_run_slot, fl.after_run.rva}};
        for (const auto& s : slots) { const auto v = reinterpret_cast<std::uintptr_t>(image + s.rva); std::memcpy(image + fl.idler_vtable_rva + s.slot, &v, 8); }
        check(!smt::frame_day_batch_routines_match(image, local), "data memory is refused");
        DWORD old;
        for (int i = 0; i < 4; ++i) {
            const std::uintptr_t first = routines[i]->rva & ~std::uintptr_t{0xfff};
            const std::uintptr_t last = (routines[i]->rva + routines[i]->size + 0xfff) & ~std::uintptr_t{0xfff};
            check(VirtualProtect(image + first, last - first, PAGE_EXECUTE_READ, &old), "executable routines");
        }
        check(smt::frame_day_batch_routines_match(image, local), "the four routines and the three slots match");
        for (int i = 0; i < 4; ++i) {
            unsigned char* at = image + routines[i]->rva + routines[i]->size / 2;
            const std::uintptr_t page = reinterpret_cast<std::uintptr_t>(at) & ~std::uintptr_t{0xfff};
            check(VirtualProtect(reinterpret_cast<void*>(page), 0x1000, PAGE_EXECUTE_READWRITE, &old), "writable for the flip");
            *at ^= 0x01;
            check(!smt::frame_day_batch_routines_match(image, local), "a modified routine is refused");
            *at ^= 0x01;
            check(VirtualProtect(reinterpret_cast<void*>(page), 0x1000, PAGE_EXECUTE_READ, &old), "executable again");
            ++refusals;
        }
        for (const auto& s : slots) {
            unsigned char* at = image + fl.idler_vtable_rva + s.slot;
            at[0] ^= 0x10;
            check(!smt::frame_day_batch_routines_match(image, local), "a vtable slot naming another routine is refused");
            at[0] ^= 0x10;
            ++refusals;
        }
        for (int field = 0; field < 8; ++field) {
            smt::BuildAdapter off = local;
            if (field == 0) off.frame_day_batch.budget_ms = 0;
            if (field == 1) off.frame_day_batch.session_offset = 0;
            if (field == 2) off.frame_day_batch.state_day_offset = 0;
            if (field == 3) off.frame_day_batch.idler_global_rva = 0;
            if (field == 4) off.frame_day_batch.after_run_slot = 0x11c;
            if (field == 5) off.tick_batch.check_tick.size = 0;
            if (field == 6) off.tick_batch.day_ticks = 11;
            if (field == 7) off.frame_day_batch.after_run.size = 0;
            check(!smt::frame_day_batch_routines_match(image, off), "a layout the hook cannot use is refused");
            ++refusals;
        }
        check(smt::frame_day_batch_routines_match(image, local), "the restored image matches again");
        VirtualFree(image, 0, MEM_RELEASE);
    }

    stage = "pure decision";
    // 2. The pure decision.
    check(smt::frame_day_continues(0.0f, false, 1, true, 4, 10, 0, 100) && smt::frame_day_continues(0.0f, false, 1, true, 9, 10, 99, 100),
          "the fastest speed, mid-day, within the budget: another round");
    check(!smt::frame_day_continues(0.04f, false, 1, true, 4, 10, 0, 100) && !smt::frame_day_continues(0.0f, true, 1, true, 4, 10, 0, 100) &&
          !smt::frame_day_continues(0.0f, false, 2, true, 4, 10, 0, 100) && !smt::frame_day_continues(0.0f, false, 1, false, 4, 10, 0, 100) &&
          !smt::frame_day_continues(0.0f, false, 1, true, 0, 10, 0, 100) && !smt::frame_day_continues(0.0f, false, 1, true, 10, 10, 0, 100) &&
          !smt::frame_day_continues(0.0f, false, 1, true, -1, 10, 0, 100) && !smt::frame_day_continues(0.0f, false, 1, true, 4, 10, 100, 100),
          "slower speeds, multiplayer, ticks_per_turn, no progress, the day boundary, odd ticks and the budget: none");

    // 3. The engine's CheckTick, relocated twice: plain, and behind tick_batch's production hook.
    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private tick_batch fixture");
    char magic[8];
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTTKB01", 8), "fixture header");
    Routine tick = read_routine(input);
    (void)read_routine(input);
    std::fclose(input);
    check(tick.code.size() == t.check_tick.size, "CheckTick's size matches the build");
    view_vtable[0x70 / 8] = reinterpret_cast<void*>(&stub_view);
    void* vt = view_vtable;
    std::memcpy(view_holder, &vt, 8);
    void* holder = view_holder;
    std::memcpy(app + 0x140, &holder, 8);
    view[0xa08] = 1;
    state[0xa0] = other_state[0xa0] = 1;
    const std::int32_t player_count = 1;
    std::memcpy(state + 0x24, &player_count, 4);
    void* list = players;
    std::memcpy(state + 0x18, &list, 8);
    Engine plain, batched;
    plain.load(tick, t.check_tick.rva);
    batched.load(tick, t.check_tick.rva);
    check(MH_Initialize() == MH_OK, "MinHook");
    void* trampoline = nullptr;
    check(MH_CreateHook(batched.entry, reinterpret_cast<void*>(&smt::check_tick_entry), &trampoline) == MH_OK &&
          MH_EnableHook(batched.entry) == MH_OK, "CheckTick's entry hooks (tick_batch)");
    smt::original_check_tick = reinterpret_cast<smt::CheckTick>(trampoline);
    smt::configure_tick_batch(t, {reinterpret_cast<unsigned char* const*>(batched.run.data(rva_state)),
                                  reinterpret_cast<const float*>(batched.run.data(rva_turn_times)), batched.commands, batched.per_turn});

    // The idler: its vtable with slot +0x118, its session, and the in-game idler global.
    idler_vtable[l.after_run_slot / 8] = reinterpret_cast<void*>(&stub_after_run);
    void* table = idler_vtable;
    std::memcpy(idler.bytes, &table, 8);
    void* sess = session;
    std::memcpy(idler.bytes + l.session_offset, &sess, 8);
    in_game_idler = idler.bytes;
    smt::original_tick_runner = &stub_runner;
    auto arm = [&](Engine& engine) {
        state_global = engine.state_slot();
        engine_check_tick = reinterpret_cast<smt::FrameCheckTick>(engine.entry);
        const smt::FrameDayWorld world{engine.state_slot(), reinterpret_cast<const float*>(engine.run.data(rva_turn_times)),
                                       engine.per_turn, &in_game_idler, reinterpret_cast<std::uintptr_t>(idler_vtable),
                                       &logged_check_tick};
        smt::configure_frame_day_batch(*build, world, &test_clock, 1000);
    };

    stage = "fastest, tick_batch on";
    // 4. The fastest speed, with tick_batch: one frame a day instead of two.
    set_speed(4);
    arm(batched);
    reset_world(0, 100);
    check(run_days(false, 30) == 60, "with tick_batch alone, a day takes two frames");
    reset_world(0, 100);
    const int frames = run_days(true, 30);
    check(frames == 30, "with frame_day_batch, a day takes one frame (" + std::to_string(frames) + ")");
    check(max_ticks_between_gui() == 10, "never more than a day's 10 ticks between two GUI passes");
    for (std::size_t i = 1; i < gui_seen.size(); ++i) check(gui_seen[i] % 10 == 0, "every GUI pass sees a day boundary");
    check_order("tick_batch on");
    check(ai_accounted() && ai_posted.size() >= 30, "every AI command ran, each before the next tick");
    check(smt::frame_day_rounds() == 30 && smt::frame_day_frames() == 30, "one added round per frame (4 then 6 ticks)");
    for (std::int32_t start = 1; start < 10; ++start) {      // from any tick, the frame stops at the next day boundary
        reset_world(start, 200);
        prime();
        frame(true);
        check(gui_seen.back() == 2010, "from tick " + std::to_string(start) + ", the frame ends at the day boundary");
        check_order("from any tick");
    }

    stage = "fastest, tick_batch off";
    // 5. The fastest speed, tick_batch off: the engine's 2 ticks a round, five rounds a frame, still one day.
    arm(plain);
    reset_world(0, 100);
    check(run_days(false, 30) == 150, "the engine alone takes five frames a day");
    reset_world(0, 100);
    check(run_days(true, 30) == 30, "with frame_day_batch alone, a day takes one frame");
    check(max_ticks_between_gui() == 10, "never more than 10 ticks between GUI passes, tick_batch off");
    check_order("tick_batch off");
    check(ai_accounted(), "AI commands run before the next tick, tick_batch off");

    stage = "budget";
    // 6. The budget: slow ticks stop the extra rounds.
    arm(batched);
    ms_per_tick = 30;                                        // 4 ticks = 120 ms > 100: no extra round
    reset_world(0, 100);
    check(run_days(true, 10) == 20, "a slow day keeps two frames a day");
    check_order("budget, slow");
    ms_per_tick = 15;                                        // 4 ticks = 60 ms: one more round, then the day ends
    reset_world(0, 100);
    check(run_days(true, 10) == 10, "a quicker day fits one frame");
    arm(plain);
    ms_per_tick = 13;                                        // 2-tick rounds at 26, 52, 78, 104 ms: four rounds, 8 ticks
    reset_world(0, 100);
    prime();
    frame(true);
    check(gui_seen.back() == 1008, "the budget stops the rounds before the day ends (" + std::to_string(gui_seen.back()) + ")");
    ms_per_tick = 0;

    stage = "GUI pass counts";
    // 6b. Every hooked frame is one GUI pass, counted against the day it ends on; a line closes every 30 days.
    smt::set_frame_day_sink(&capture_line);
    auto logged_passes = [] {
        std::uint64_t total = 0;
        for (const std::string& l : pass_lines) {
            const std::size_t at = l.find("): GUI passes ");
            const std::size_t open = l.rfind('(', at);
            check(at != std::string::npos && open != std::string::npos, "a line names its days and passes: " + l);
            total += static_cast<std::uint64_t>(std::stod(l.substr(at + 14)) * std::stoi(l.substr(open + 1)) + 0.5);
        }
        return total;
    };
    arm(batched);                                            // configure: the counts start empty
    pass_lines.clear();
    reset_world(0, 300);
    int driven = run_days(true, 61);
    check(pass_lines.size() == 2, "two 30-day windows in 61 days (" + std::to_string(pass_lines.size()) + " lines)");
    for (const std::string& l : pass_lines)
        check(l.find("(30): GUI passes 1.00/day, max 1/day, rounds 30, budget stops 0") != std::string::npos,
              "one GUI pass a day, one added round each, no budget stop: " + l);
    check(logged_passes() + smt::frame_day_stats().passes == static_cast<std::uint64_t>(driven),
          "the counted passes are the frames driven (" + std::to_string(driven) + ")");
    arm(batched);
    pass_lines.clear();
    ms_per_tick = 30;                                        // 4 ticks = 120 ms: each day stops once on the budget
    reset_world(0, 400);
    driven = run_days(true, 61);
    check(pass_lines.size() == 2 && pass_lines[1].find("(30): GUI passes 2.00/day, max 2/day, rounds 0, budget stops 30") !=
          std::string::npos, "a slow day: two GUI passes, one budget stop (" + (pass_lines.empty() ? std::string("none") : pass_lines.back()) + ")");
    check(logged_passes() + smt::frame_day_stats().passes == static_cast<std::uint64_t>(driven),
          "the counted passes are the frames driven, slow (" + std::to_string(driven) + ")");
    reset_world(0, 100);                                     // a load back in time starts a new window, no line
    const std::size_t before_load = pass_lines.size();
    run_days(true, 5);
    check(pass_lines.size() == before_load && smt::frame_day_stats().window_start <= 101, "a load starts a new window");
    smt::set_frame_day_sink(nullptr);
    ms_per_tick = 0;

    stage = "no extra round";
    // 7. No extra round: slower speeds, multiplayer, ticks_per_turn, stopped, another idler, no state, a load, nesting.
    arm(batched);
    auto frames_for = [&](int days) { reset_world(0, 100); return run_days(true, days); };
    for (std::int32_t speed = 0; speed < 4; ++speed) {
        set_speed(speed);
        reset_world(0, 100);                                 // the engine's batches of 2 from tick 0 never cross tick 4
        const std::uint64_t rounds = smt::frame_day_rounds();
        for (int f = 0; f < 200; ++f) frame(true);
        check(smt::frame_day_rounds() == rounds, "no extra round at speed " + std::to_string(speed));
    }
    set_speed(4);
    {
        const std::uint64_t rounds = smt::frame_day_rounds();
        idler.bytes[0x180] = 1;
        check(frames_for(3) == 15 && smt::frame_day_rounds() == rounds, "multiplayer: the engine's frames");
        idler.bytes[0x180] = 0;
        // g_nTicksPerTurn above 1 (CheckTick's other path is not bound here, so the batch is queued by hand).
        *batched.per_turn = 2;
        reset_world(0, 100);
        queue.assign(4, 'T');
        smt::tick_runner_entry(session);
        check(events == "R" && smt::frame_day_rounds() == rounds, "g_nTicksPerTurn above 1: no extra round");
        *batched.per_turn = 1;
        idler.bytes[0x594] = 1;                              // a stopped queue: CheckTick queues nothing
        reset_world(4, 100);
        queue.push_back('T');                                // the last tick queued before the stop runs
        frame(true);                                         // it progressed: one round, whose CheckTick queues nothing
        const std::string stopped = events;
        const std::uint64_t after_stop = smt::frame_day_rounds();
        check(stopped == "RSCRSGC" && after_stop == rounds + 1, "stopped: the round after the last tick finds nothing");
        frame(true);
        check(smt::frame_day_rounds() == after_stop && events == stopped + "RSGC", "stopped: one run a frame, no extra slot call");
        idler.bytes[0x594] = 0;
        void* wrong[0x40] = {};
        void* w = wrong;
        std::memcpy(idler.bytes, &w, 8);
        const std::uint64_t base_rounds = smt::frame_day_rounds();
        check(frames_for(3) == 6 && smt::frame_day_rounds() == base_rounds, "another idler class: no extra round");
        std::memcpy(idler.bytes, &table, 8);
        void* other_session = view;
        std::memcpy(idler.bytes + l.session_offset, &other_session, 8);
        check(frames_for(3) == 6 && smt::frame_day_rounds() == base_rounds, "another session: no extra round");
        std::memcpy(idler.bytes + l.session_offset, &sess, 8);
        in_game_idler = nullptr;
        check(frames_for(3) == 6 && smt::frame_day_rounds() == base_rounds, "no in-game idler: no extra round");
        in_game_idler = idler.bytes;
        unsigned char* saved = *batched.state_slot();
        *batched.state_slot() = nullptr;
        smt::tick_runner_entry(session);
        check(events.back() == 'R' && smt::frame_day_rounds() == base_rounds, "no game state: the run only");
        *batched.state_slot() = saved;
        reset_world(0, 100);
        prime();
        put32(other_state + 8, 6);                           // the loaded game is mid-day: only the check stops a round
        put32(other_state + 0xc4, 50);
        swap_state = true;                                   // the first run loads another game
        frame(true);
        check(smt::frame_day_rounds() == base_rounds && *batched.state_slot() == other_state, "another game state: no extra round");
        *batched.state_slot() = saved;
        reset_world(0, 100);
        prime();
        nested_calls = 1;                                    // the run reaches the hook once more, from inside
        frame(true);
        check(smt::frame_day_rounds() == base_rounds + 1 && gui_seen.back() == 1010 && events == "RRSCRSGC",
              "a nested call only runs; the frame still ends the day");
    }

    check(MH_DisableHook(batched.entry) == MH_OK && MH_RemoveHook(batched.entry) == MH_OK, "unhooked");
    std::printf("PASS: 30 days in 30 frames instead of 60 (tick_batch on) or 150 (off), at most 10 ticks between GUI passes, "
                "run/slot +0x118/CheckTick order kept, AI commands before the next tick, budget, 9 no-round cases; %d refusals\n",
                refusals);
    return 0;
}
