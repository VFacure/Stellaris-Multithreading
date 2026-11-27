#include "game_epoch.hpp"
#include "build_guard.hpp"
#include "weekly_ai.hpp"
#include <cstring>

extern "C" {
volatile std::uint64_t smt_game_epoch = 1;
void* volatile smt_game_original_load_key = nullptr;
void* volatile smt_game_original_new_game = nullptr;
}

// One locked increment, then the engine's routine with nothing else touched (rsp, every argument register and the
// stack arguments are as the caller left them; the flags are not an argument).
extern "C" __attribute__((naked)) void smt_game_load_key_entry() {
    asm volatile(
        ".intel_syntax noprefix\n"
        "lock inc qword ptr [rip + smt_game_epoch]\n"
        "jmp qword ptr [rip + smt_game_original_load_key]\n"
        ".att_syntax prefix\n");
}
extern "C" __attribute__((naked)) void smt_game_new_game_entry() {
    asm volatile(
        ".intel_syntax noprefix\n"
        "lock inc qword ptr [rip + smt_game_epoch]\n"
        "jmp qword ptr [rip + smt_game_original_new_game]\n"
        ".att_syntax prefix\n");
}

namespace smt {
namespace {
// The highest day seen in this game state (-1: none yet), and the game state object last seen (0: none).
volatile std::int64_t highest_day = -1;
volatile std::uintptr_t last_state = 0;
}

std::uint64_t game_epoch() noexcept { return __atomic_load_n(&smt_game_epoch, __ATOMIC_ACQUIRE); }
void note_game_replaced() noexcept {
    __atomic_add_fetch(&smt_game_epoch, 1, __ATOMIC_ACQ_REL);
    __atomic_store_n(&highest_day, -1, __ATOMIC_RELEASE);
}

std::int64_t game_day_key_of(std::int32_t day) noexcept {
    if (day < 0) return 0;
    std::int64_t seen = __atomic_load_n(&highest_day, __ATOMIC_ACQUIRE);
    while (day != seen) {
        if (day > seen) {
            if (__atomic_compare_exchange_n(&highest_day, &seen, day, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
        } else {
            // Backwards: one thread wins the exchange and moves the epoch; the others then see the new highest day.
            if (__atomic_compare_exchange_n(&highest_day, &seen, day, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                __atomic_add_fetch(&smt_game_epoch, 1, __ATOMIC_ACQ_REL);
                break;
            }
        }
    }
    return static_cast<std::int64_t>(game_epoch() << 32) | (static_cast<std::int64_t>(day) + 1);
}

std::int64_t game_day_key(const unsigned char* image, const WeeklyAiLayout& weekly) noexcept {
    if (!image || !weekly.game_state_global_rva) return 0;
    std::uintptr_t state = 0;
    std::memcpy(&state, image + weekly.game_state_global_rva, sizeof(state));
    if (state) {
        const std::uintptr_t before = __atomic_exchange_n(&last_state, state, __ATOMIC_ACQ_REL);
        if (before && before != state) note_game_replaced();
    }
    return game_day_key_of(engine_day(image, weekly));
}

bool game_epoch_routines_match(const unsigned char* base, const GameEpochLayout& layout) noexcept {
    return layout.load_key.size && layout.new_game.size && expected_code(base + layout.load_key.rva, layout.load_key.size, layout.load_key.sha256) &&
           expected_code(base + layout.new_game.rva, layout.new_game.size, layout.new_game.sha256);
}

void reset_game_epoch_for_tests() noexcept {
    __atomic_store_n(&smt_game_epoch, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&highest_day, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&last_state, 0, __ATOMIC_RELEASE);
}
}
