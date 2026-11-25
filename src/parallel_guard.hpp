#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Single-player guard (owner's decision, 2026-11-25: the mod refuses multiplayer).
//
// The engine answers the script trigger `is_multiplayer` with one routine (the build's `multiplayer_flag`): it loads
// a pointer from a global and reports multiplayer when that pointer is non-null and the byte at `flag_offset` is
// non-zero. These helpers read the same two locations, after the routine's bytes have been checked, so the DLL and
// the injector agree with the game's own trigger.
namespace smt {
enum class MultiplayerState : std::uint32_t { single_player=0, multiplayer=1, unknown=2 };

// The engine's answer read from a mapped image. `base` is the module base of the checked executable.
// The flag is read as the engine reads it: an unsynchronised byte load. No lock and no write.
inline MultiplayerState read_multiplayer(const unsigned char* base,const MultiplayerGuard& guard) noexcept {
    if(!guard.routine.size) return MultiplayerState::unknown;
    const auto* object=*reinterpret_cast<const unsigned char* const volatile*>(base+guard.global_rva);
    if(!object) return MultiplayerState::single_player;
    return *reinterpret_cast<const volatile unsigned char*>(object+guard.flag_offset)?
           MultiplayerState::multiplayer:MultiplayerState::single_player;
}

// The live check every parallel feature makes before it splits work. False unless the guard was verified at
// initialization and the game currently reads as single-player; a parallel hook then calls the original code.
bool parallel_work_allowed() noexcept;
// The armed guard's reading, or unknown before SMT_Initialize armed it. Cheap: two loads.
MultiplayerState armed_multiplayer_state() noexcept;
// Called once by SMT_Initialize after the guard routine's bytes matched.
void arm_multiplayer_guard(const unsigned char* base,const MultiplayerGuard& guard) noexcept;
}
