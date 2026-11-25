#include "parallel_guard.hpp"

namespace smt {
namespace {
// Written once during initialization, before any parallel hook is enabled; read-only afterwards.
const unsigned char* guard_base=nullptr;
MultiplayerGuard armed_guard{};
}

void arm_multiplayer_guard(const unsigned char* base,const MultiplayerGuard& guard) noexcept {
    guard_base=base;
    armed_guard=guard;
}

MultiplayerState armed_multiplayer_state() noexcept {
    return guard_base?read_multiplayer(guard_base,armed_guard):MultiplayerState::unknown;
}

bool parallel_work_allowed() noexcept {
    return guard_base && read_multiplayer(guard_base,armed_guard)==MultiplayerState::single_player;
}
}
