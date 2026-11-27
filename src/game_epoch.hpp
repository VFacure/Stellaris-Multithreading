#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// The game epoch (Melchior, M-66; backlog I8): how many game states this process has seen. Loading another save or
// starting a new game in the same process can reuse the old game's addresses and ids for other objects, and can repeat
// its day count. A cache that keeps an answer past one call stamps it with the epoch (game_day_key, or game_epoch), so an
// answer made in an earlier game state is never served, whatever the new one reuses.
//
// The epoch moves:
// - at the entry of the load's key handler (GameEpochLayout::load_key, slot 2 after the gamestate writer): a save's
//   reader calls it once per top-level key, so it runs only while a save loads;
// - at the entry of galaxy generation (GameEpochLayout::new_game, "Generating World!"), once per new game;
// - when a reader of the day sees it go backwards, or sees the game state object change.
// Both entries are naked: one locked increment, then the engine's routine with every register and the stack as the
// caller left them. Without the hooks (a build that does not offer them) the last rule alone still holds.
//
// Moving more often than needed is always safe: a cache only loses answers. So the rule is "move at any sign".
namespace smt {
// Starts at 1. The naked entries and note_game_replaced move it.
extern "C" volatile std::uint64_t smt_game_epoch;
extern "C" void* volatile smt_game_original_load_key;
extern "C" void* volatile smt_game_original_new_game;
extern "C" void smt_game_load_key_entry();
extern "C" void smt_game_new_game_entry();

std::uint64_t game_epoch() noexcept;
void note_game_replaced() noexcept;
// Watches a day just read from the game (engine_day): a day below the highest seen moves the epoch. Returns the day as
// a key that never repeats across game states, (epoch << 32) | (day + 1), or 0 for a negative day (no game state).
std::int64_t game_day_key_of(std::int32_t day) noexcept;
// The same from the game itself, also watching the game state object: another object than last time moves the epoch.
std::int64_t game_day_key(const unsigned char* image, const WeeklyAiLayout& weekly) noexcept;
// The day of a key made by game_day_key_of (-1 for 0).
constexpr std::int32_t day_of_key(std::int64_t key) noexcept { return static_cast<std::int32_t>(key & 0xffffffff) - 1; }

// True when both routines hold their reviewed bytes.
bool game_epoch_routines_match(const unsigned char* base, const GameEpochLayout& layout) noexcept;
// Tests: back to a fresh process (epoch 1, nothing seen). The DLL never calls it.
void reset_game_epoch_for_tests() noexcept;
}
