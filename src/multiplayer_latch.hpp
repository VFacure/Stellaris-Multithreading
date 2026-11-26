#pragma once
#include "parallel_guard.hpp"
#include <cstdint>

// Multiplayer latch (loader start). The mod is single-player only (owner's decision, 2026-11-25). When the injector
// starts the DLL into a running game, SMT_Initialize refuses a multiplayer session up front. A loader starts the DLL
// with the game, at the main menu, where every game reads single-player, so that check alone cannot keep the
// features out of a multiplayer session the player opens later.
//
// The latch closes that gap. A watcher thread reads the engine's own multiplayer flag (parallel_guard.hpp) every
// poll interval. The first time it reads anything but single-player (multiplayer, or unknown), it runs the shutdown
// action once: every hook is disabled and every in-place change is put back, so the session runs the engine's own
// code. The latch never re-arms: after a multiplayer session the speed-ups return when the game is restarted.
// Joining a lobby takes seconds, far longer than the poll interval, so the features are off before a session starts.
namespace smt {
struct LatchActions {
    MultiplayerState (*read)(void* context);
    // Puts the engine's own code back. Returns false when some part could not be undone yet (a thread was inside a
    // patched range); the latch then calls it again at the next poll until it succeeds.
    bool (*shut_down)(void* context);
    void* context;
};
constexpr std::uint32_t latch_poll_milliseconds=100;

// One poll: true once the shutdown has completed (the latch is done). Pure apart from the actions; the thread calls it.
bool latch_poll(const LatchActions& actions, bool& tripped) noexcept;
// Starts the watcher thread. False when the thread cannot be created (the caller then must not keep features on).
bool start_multiplayer_latch(const LatchActions& actions) noexcept;
// How many shutdowns completed in this process: 0 or 1 (diagnostics and tests).
std::uint32_t multiplayer_latch_shutdowns() noexcept;
}
