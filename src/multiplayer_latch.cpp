#include "multiplayer_latch.hpp"
#include <windows.h>
#include <atomic>

namespace smt {
namespace {
LatchActions latch_actions{};
std::atomic<std::uint32_t> shutdowns{0};

DWORD WINAPI watch(void*) {
    bool tripped=false;
    while(!latch_poll(latch_actions,tripped)) Sleep(latch_poll_milliseconds);
    return 0;
}
}

bool latch_poll(const LatchActions& actions, bool& tripped) noexcept {
    // Unknown counts as multiplayer: a flag that cannot be read must not leave the features on.
    if(!tripped && actions.read(actions.context)==MultiplayerState::single_player) return false;
    tripped=true;
    if(!actions.shut_down(actions.context)) return false;
    shutdowns.fetch_add(1,std::memory_order_relaxed);
    return true;
}

bool start_multiplayer_latch(const LatchActions& actions) noexcept {
    latch_actions=actions;
    HANDLE thread=CreateThread(nullptr,0,&watch,nullptr,0,nullptr);
    if(!thread) return false;
    CloseHandle(thread);
    return true;
}

std::uint32_t multiplayer_latch_shutdowns() noexcept { return shutdowns.load(std::memory_order_relaxed); }
}
