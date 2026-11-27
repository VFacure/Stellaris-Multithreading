// The game epoch (Melchior, M-66; game_epoch.hpp): the signal every listening cache uses to tell one game state from
// the next.
//
//   game_epoch_test <build-id>
//
//   - each naked entry moves the epoch by one and reaches the engine's routine with every argument (four registers and
//     two stack arguments) and returns its result;
//   - a day key never repeats across game states: the same day after the epoch moved is another key;
//   - days going forward keep the epoch; a day going backwards moves it once, also when eight threads see it at once;
//   - another game state object moves it; a null one (the main menu) gives no key and moves nothing;
//   - an empty layout and a missing routine are refused before any byte is read (the bytes themselves are checked
//     against the executable by tools/game_epoch.py).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "build_adapter.hpp"
#include "game_epoch.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static void check(bool ok, const std::string& why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why.c_str()); std::exit(1); }
}

using Six = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);
static std::uintptr_t seen[6];
static std::uintptr_t engine(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d, std::uintptr_t e, std::uintptr_t f) {
    seen[0] = a; seen[1] = b; seen[2] = c; seen[3] = d; seen[4] = e; seen[5] = f;
    return a ^ f ^ 0x5eedull;
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const smt::BuildAdapter* build = smt::find_build_id(argv[1]);
    check(build && build->game_epoch.load_key.size && build->game_epoch.new_game.size, "the build offers the game epoch");

    // 1. The naked entries.
    int cases = 0;
    smt::smt_game_original_load_key = reinterpret_cast<void*>(&engine);
    smt::smt_game_original_new_game = reinterpret_cast<void*>(&engine);
    for (const auto entry : {&smt::smt_game_load_key_entry, &smt::smt_game_new_game_entry}) {
        for (std::uintptr_t round = 0; round < 50; ++round) {
            const std::uint64_t before = smt::game_epoch();
            const std::uintptr_t args[6] = {0x1111 + round, 0x2222, 0x3333 * round, ~round, 0x5555'0000'0000ull + round, 0x6666};
            const std::uintptr_t result = reinterpret_cast<Six>(entry)(args[0], args[1], args[2], args[3], args[4], args[5]);
            check(smt::game_epoch() == before + 1, "an entry moves the epoch by one");
            check(!std::memcmp(seen, args, sizeof args), "the engine's routine gets every argument, the stack ones included");
            check(result == (args[0] ^ args[5] ^ 0x5eedull), "the caller gets the engine's result");
            ++cases;
        }
    }

    // 2. Day keys.
    smt::reset_game_epoch_for_tests();
    check(smt::game_day_key_of(-1) == 0 && smt::game_epoch() == 1, "no day, no key");
    const std::int64_t first = smt::game_day_key_of(100);
    check(first != 0 && smt::day_of_key(first) == 100, "a key keeps its day");
    for (std::int32_t day = 100; day < 400; ++day) check(smt::game_day_key_of(day) >> 32 == 1, "days going forward keep the epoch");
    check(smt::game_day_key_of(399) == smt::game_day_key_of(399), "the same day is the same key");
    smt::note_game_replaced();
    check(smt::game_day_key_of(399) != (std::int64_t{1} << 32 | 400) && smt::day_of_key(smt::game_day_key_of(399)) == 399,
          "the same day after a load is another key");
    const std::uint64_t before_back = smt::game_epoch();
    smt::game_day_key_of(500);
    smt::game_day_key_of(120);
    check(smt::game_epoch() == before_back + 1, "a day going backwards moves the epoch once");
    smt::game_day_key_of(121);
    check(smt::game_epoch() == before_back + 1, "and the days after it keep the new epoch");
    // Eight threads see the same backwards day at once: one of them moves the epoch.
    smt::game_day_key_of(9000);
    const std::uint64_t before_race = smt::game_epoch();
    std::atomic<int> go{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([&] { while (!go.load()) {} for (int i = 0; i < 1000; ++i) smt::game_day_key_of(10); });
    go = 1;
    for (auto& t : threads) t.join();
    check(smt::game_epoch() == before_race + 1, "eight threads seeing one backwards day move the epoch once, not " +
                                                    std::to_string(smt::game_epoch() - before_race));

    // 3. The game state object, from a model image: a global pointer to an object whose date sits at the layout's offset.
    smt::reset_game_epoch_for_tests();
    smt::WeeklyAiLayout weekly = build->weekly_ai;
    std::vector<unsigned char> image(weekly.game_state_global_rva + 64, 0);
    std::vector<unsigned char> state_a(weekly.date_offset + 64, 0), state_b(weekly.date_offset + 64, 0);
    const auto set_state = [&](unsigned char* state) { std::memcpy(image.data() + weekly.game_state_global_rva, &state, sizeof state); };
    const auto set_date = [&](std::vector<unsigned char>& state, std::int32_t days) {
        const std::int32_t hours = weekly.date_epoch + days * weekly.hours_per_day;
        std::memcpy(state.data() + weekly.date_offset, &hours, sizeof hours);
    };
    set_state(nullptr);
    check(smt::game_day_key(image.data(), weekly) == 0 && smt::game_epoch() == 1, "the main menu gives no key and moves nothing");
    set_date(state_a, 2000);
    set_state(state_a.data());
    const std::int64_t a = smt::game_day_key(image.data(), weekly);
    check(a && smt::day_of_key(a) == 2000 && smt::game_epoch() == 1, "the first game state reads its day");
    set_date(state_b, 2000);
    set_state(state_b.data());
    const std::int64_t b = smt::game_day_key(image.data(), weekly);
    check(b && smt::day_of_key(b) == 2000 && b != a && smt::game_epoch() == 2, "another game state object on the same day is another key");

    // 4. The layout check refuses an empty layout and a missing routine.
    smt::GameEpochLayout layout = build->game_epoch;
    check(!smt::game_epoch_routines_match(image.data(), smt::GameEpochLayout{}), "an empty layout is refused");
    layout.new_game.size = 0;
    check(!smt::game_epoch_routines_match(image.data(), layout), "a missing routine is refused");
    std::printf("game_epoch_test: %d entry calls with every argument and result; day keys, a backwards day (once, also "
                "under 8 threads) and another game state object move the epoch; the menu gives no key\n", cases);
    return 0;
}
