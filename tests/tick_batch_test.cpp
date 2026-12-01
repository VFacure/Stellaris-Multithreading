// Feature tick_batch (bit 2^28): the engine's CInGameIdler::CheckTick, extracted from the installed executable, runs
// here twice, plain and behind the production hook (MinHook on the relocated entry). Each frame, the tick commands it
// posts are "run": the tick of the day advances, and the day turns over after tick 10. Checked: at the fastest speed
// the hooked CheckTick queues the ticks up to tick 4, then up to tick 10, so a day takes 2 frames instead of 5, no
// batch ever runs past the AI tick or the day tick, and NUM_COMMANDS_PER_TURN is back to its value after every call;
// at every other speed, in multiplayer, with a stopped queue or without a game state, it queues exactly what the
// engine queues. HandleTurnTick's bytes, whose AI and day ticks the batches respect, are fingerprinted.
// Usage: tick_batch_test.exe <build-id> <tick_batch.bin>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "MinHook.h"
#include "build_adapter.hpp"
#include "build_guard.hpp"
#include "relocated_routine.hpp"
#include "smt_api.hpp"
#include "tick_batch.hpp"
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

// ---- the engine world CheckTick touches (4.6.0) ---------------------------------------------------------------------
// Globals: the game state 0x3340908 (+0xa0 running, +0x24 player count, +0x18 the players, +8 the tick of the day,
// +0xc4 the day), the app 0x3341138 (+0x140 an object whose virtual +0x70 returns one with the byte +0xa08 set), the
// minimum player count 0x3337078, the network object 0x3457b18 (+0x378), the turn times 0x2588630, the constant 10
// 0x2588320, NUM_COMMANDS_PER_TURN 0x3341a9c and g_nTicksPerTurn 0x2a1c844. Calls: operator new 0x21da170 and the
// command post 0x68d690(command, 0). The g_nTicksPerTurn > 1 path is left unbound: reaching it fails the test.
// The idler: +0x180 multiplayer, +0x590 speed, +0x594 stopped, +0x5cc accumulated time, +0x5d0 busy, +0xac8 a view.
const std::uint64_t rva_state = P(0x3340908), rva_app = P(0x3341138), rva_min_players = P(0x3337078), rva_network = P(0x3457b18),
                        rva_turn_times = P(0x2588630), rva_ten = P(0x2588320), rva_commands = P(0x3341a9c), rva_per_turn = P(0x2a1c844),
                        rva_new = P(0x21da170), rva_post = P(0x68d690);
constexpr float turn_times[5] = {0.3f, 0.15f, 0.075f, 0.04f, 0.0f};

static int posted = 0;
static void* stub_new(std::size_t size) { return std::calloc(1, size); }
static void stub_post(void* command, int) { ++posted; std::free(command); }

static unsigned char state[0x200], app[0x200], view_holder[0x80], view[0xb00], network[0x400], players[0x68 * 4];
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
    smt::TickBatchGlobals globals() {
        return {reinterpret_cast<unsigned char* const*>(run.data(rva_state)), reinterpret_cast<const float*>(run.data(rva_turn_times)),
                commands, per_turn};
    }
};

struct Idler { alignas(16) unsigned char bytes[0xc00]; };
static void set_speed(Idler& idler, std::int32_t speed) { std::memcpy(idler.bytes + 0x590, &speed, 4); }

static std::int32_t tick_of_day() { std::int32_t t; std::memcpy(&t, state + 8, 4); return t; }
static void set_tick(std::int32_t t) { std::memcpy(state + 8, &t, 4); }

using CheckTickFn = std::uint64_t (*)(void*, float);
// One frame: CheckTick, then the posted tick commands run. Returns the ticks queued; fails if a batch runs past tick 4
// or tick 10 when `strict`.
static int frame(CheckTickFn check_tick, Idler& idler, int& days, bool strict) {
    posted = 0;
    const std::int32_t start = tick_of_day();
    check_tick(idler.bytes, 1.0f / 60);
    for (int i = 0; i < posted; ++i) {
        std::int32_t t = tick_of_day() + 1;
        if (strict && t > (start < 4 ? 4 : 10)) check(false, "a batch runs past the AI tick or the day tick");
        if (t == 10) { t = 0; ++days; }
        set_tick(t);
    }
    return posted;
}

int main(int argc, char** argv) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    if (argc != 3) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && (build->features & smt::tick_batch), "named build offers tick_batch");
    const auto& layout = build->tick_batch;
    check(layout.game_state_global_rva == rva_state && layout.commands_per_turn_rva == rva_commands &&
          layout.ticks_per_turn_rva == rva_per_turn && layout.turn_times_rva == rva_turn_times && layout.speed_count == 5 &&
          layout.state_tick_offset == 8 && layout.idler_speed_offset == 0x590 && layout.idler_multiplayer_offset == 0x180 &&
          layout.ai_tick == 4 && layout.day_ticks == 10, "reviewed layout");
    FILE* input = std::fopen(argv[2], "rb");
    check(input, "open private tick_batch fixture");
    char magic[8];
    check(std::fread(magic, 1, 8, input) == 8 && !std::memcmp(magic, "SMTTKB01", 8), "fixture header");
    Routine tick = read_routine(input), turn = read_routine(input);
    check(std::fgetc(input) == EOF, "no trailing fixture data");
    std::fclose(input);
    check(tick.code.size() == layout.check_tick.size && turn.code.size() == layout.turn_tick.size, "routine sizes match the build");

    // Fingerprints through the production check, at base + rva in a fake image.
    constexpr std::size_t slot = 0x2000;
    auto* image = static_cast<unsigned char*>(VirtualAlloc(nullptr, 2 * slot, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    check(image, "image");
    std::memcpy(image, tick.code.data(), tick.code.size());
    std::memcpy(image + slot, turn.code.data(), turn.code.size());
    smt::BuildAdapter local = *build;
    local.tick_batch.check_tick.rva = 0;
    local.tick_batch.turn_tick.rva = slot;
    check(!smt::tick_batch_routines_match(image, local), "data memory is refused");
    DWORD old;
    check(VirtualProtect(image, 2 * slot, PAGE_EXECUTE_READWRITE, &old), "executable image");
    check(smt::tick_batch_routines_match(image, local), "both routines match their reviewed bytes");
    int refusals = 0;
    for (std::size_t at : {std::size_t{0}, tick.code.size() / 2, slot + turn.code.size() / 2}) {
        image[at] ^= 0x01;
        check(!smt::tick_batch_routines_match(image, local), "a modified routine is refused");
        image[at] ^= 0x01;
        ++refusals;
    }
    for (int field = 0; field < 3; ++field) {
        smt::BuildAdapter off = local;
        if (field == 0) off.tick_batch.ai_tick = 0;
        if (field == 1) off.tick_batch.day_ticks = 11;
        if (field == 2) off.tick_batch.commands_per_turn_rva = 0;
        check(!smt::tick_batch_routines_match(image, off), "a layout the code does not read is refused");
        ++refusals;
    }

    // The pure decision.
    check(smt::tick_batch_size(0.0f, false, 1, 0, 4, 10) == 4 && smt::tick_batch_size(0.0f, false, 1, 3, 4, 10) == 1 &&
          smt::tick_batch_size(0.0f, false, 1, 4, 4, 10) == 6 && smt::tick_batch_size(0.0f, false, 1, 9, 4, 10) == 1,
          "batches end at the AI tick and the day tick");
    check(!smt::tick_batch_size(0.04f, false, 1, 0, 4, 10) && !smt::tick_batch_size(0.0f, true, 1, 0, 4, 10) &&
          !smt::tick_batch_size(0.0f, false, 2, 0, 4, 10) && !smt::tick_batch_size(0.0f, false, 1, 10, 4, 10) &&
          !smt::tick_batch_size(0.0f, false, 1, -1, 4, 10), "slower speeds, multiplayer, ticks_per_turn and odd ticks keep the engine's count");

    // The engine's CheckTick, relocated twice; the hooked copy through MinHook.
    view_vtable[0x70 / 8] = reinterpret_cast<void*>(&stub_view);
    void* vt = view_vtable;
    std::memcpy(view_holder, &vt, 8);
    void* holder = view_holder;
    std::memcpy(app + 0x140, &holder, 8);
    view[0xa08] = 1;
    state[0xa0] = 1;
    const std::int32_t player_count = 1;
    std::memcpy(state + 0x24, &player_count, 4);
    void* list = players;
    std::memcpy(state + 0x18, &list, 8);
    Engine plain, hooked;
    plain.load(tick, layout.check_tick.rva);
    hooked.load(tick, layout.check_tick.rva);
    check(MH_Initialize() == MH_OK, "MinHook");
    void* trampoline = nullptr;
    check(MH_CreateHook(hooked.entry, reinterpret_cast<void*>(&smt::check_tick_entry), &trampoline) == MH_OK &&
          MH_EnableHook(hooked.entry) == MH_OK, "CheckTick's entry hooks");
    smt::original_check_tick = reinterpret_cast<smt::CheckTick>(trampoline);
    smt::configure_tick_batch(layout, hooked.globals());
    const auto plain_tick = reinterpret_cast<CheckTickFn>(plain.entry);
    const auto hooked_tick = reinterpret_cast<CheckTickFn>(hooked.entry);

    // Fastest speed: the engine takes 5 frames a day, the hook 2, and never runs past tick 4 or 10.
    Idler idler{};
    set_speed(idler, 4);
    int days = 0, frames = 0;
    set_tick(0);
    while (days < 30) { check(frame(plain_tick, idler, days, false) == 2, "the engine queues 2 ticks a frame"); ++frames; }
    check(frames == 150, "the engine takes 5 frames a day");
    days = 0; frames = 0;
    set_tick(0);
    std::vector<int> sizes;
    while (days < 30) {
        sizes.push_back(frame(hooked_tick, idler, days, true));
        check(*hooked.commands == 2, "NUM_COMMANDS_PER_TURN is back to 2 after every call");
        ++frames;
    }
    check(frames == 60, "the hook takes 2 frames a day");
    for (std::size_t i = 0; i < sizes.size(); ++i) check(sizes[i] == (i % 2 ? 6 : 4), "batches of 4 then 6 ticks");
    check(smt::tick_batches() == 60, "every fastest-speed frame counted as a batch");
    for (std::int32_t start = 0; start < 10; ++start) {         // from any tick, the batch stops at the next 4 or 10
        set_tick(start);
        int d = 0;
        const int n = frame(hooked_tick, idler, d, true);
        check(n == (start < 4 ? 4 - start : 10 - start), "from any tick, up to the next AI or day tick");
    }

    // Every other speed: the same ticks as the engine, frame by frame.
    for (std::int32_t speed = 0; speed < 4; ++speed) {
        set_speed(idler, speed);
        for (int variant = 0; variant < 2; ++variant) {
            Idler a = idler;
            std::vector<int> seen[2];
            for (int run = 0; run < 2; ++run) {
                Idler copy = a;
                set_tick(3);
                int d = 0;
                for (int f = 0; f < 120; ++f) {
                    posted = 0;
                    (run ? hooked_tick : plain_tick)(copy.bytes, variant ? 0.5f : 1.0f / 60);
                    seen[run].push_back(posted);
                    set_tick((tick_of_day() + posted) % 10);
                }
                (void)d;
            }
            check(seen[0] == seen[1], "slower speeds queue exactly what the engine queues");
        }
    }

    // Multiplayer, a stopped queue, and no game state: the engine's count.
    set_speed(idler, 4);
    {
        Idler mp = idler;
        mp.bytes[0x180] = 1;
        set_tick(0);
        int d = 0;
        check(frame(hooked_tick, mp, d, false) == 2, "a multiplayer idler keeps the engine's 2");
        Idler stopped = idler;
        stopped.bytes[0x594] = 1;
        check(frame(hooked_tick, stopped, d, false) == 0 && *hooked.commands == 2, "a stopped queue queues nothing");
        unsigned char* saved;
        std::memcpy(&saved, hooked.run.data(rva_state), 8);
        std::memset(hooked.run.data(rva_state), 0, 8);
        posted = 0;
        check(hooked_tick(idler.bytes, 0.1f) == 0 && posted == 0 && *hooked.commands == 2, "no game state: nothing");
        std::memcpy(hooked.run.data(rva_state), &saved, 8);
        Idler odd = idler;
        set_speed(odd, 5);                                           // beyond the table (4.6.0 has 0.0 there): never read
        std::memset(hooked.run.data(rva_turn_times) + 5 * 4, 0, 4);
        std::memset(plain.run.data(rva_turn_times) + 5 * 4, 0, 4);
        set_tick(0);
        const int engine_odd = frame(plain_tick, odd, d, false);
        set_tick(0);
        const int hooked_odd = frame(hooked_tick, odd, d, false);
        check(engine_odd == 2 && hooked_odd == engine_odd && *hooked.commands == 2, "an unknown speed keeps the engine's count");
    }

    check(MH_DisableHook(hooked.entry) == MH_OK && MH_RemoveHook(hooked.entry) == MH_OK, "unhooked");
    check(!std::memcmp(hooked.entry, plain.entry, 16), "the relocated entry is restored");
    std::printf("PASS: 30 days in 150 engine frames and 60 hooked frames (batches 4/6), slower speeds and multiplayer "
                "unchanged, define restored every call; %d refusals\n", refusals);
    return 0;
}
