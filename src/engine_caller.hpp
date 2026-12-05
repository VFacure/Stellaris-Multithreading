#pragma once
#include <cstdint>

// The engine call site a detour was reached from.
//
// A detour that picks its behaviour by its caller reads `__builtin_return_address(0)`. When the per-subsystem clock
// (phase_clock.hpp) has redirected that call site, the call reaches the detour through the clock's relay, and the return
// address is the relay's own return point. The relay records, for its thread, the engine return address it was called
// from and its own return point (smt_phase_caller_swap), so engine_caller gives every detour the engine's site either
// way. Every caller a detour reads in src/ goes through engine_caller (tests/test_engine_caller.py holds the rule).
namespace smt {
struct RelayedCaller {
    std::uintptr_t resume = 0;   // the relay's return point, the return address a detour it called sees
    std::uintptr_t caller = 0;   // the engine return address the innermost open relay was called from; 0: none open
};
// Written only by smt_phase_caller_swap (engine_caller.cpp), which only the relay calls.
inline thread_local RelayedCaller relayed_caller{};

// `return_address` as the engine's call site: the recorded caller when it is the relay's return point, else itself.
inline const void* engine_caller(const void* return_address) noexcept {
    const RelayedCaller& r = relayed_caller;
    if (r.caller && reinterpret_cast<std::uintptr_t>(return_address) == r.resume) return reinterpret_cast<const void*>(r.caller);
    return return_address;
}
}

// The relay's bookkeeping around its call of a phase routine: records `caller` and `resume` for this thread and returns
// the caller recorded before, which the relay restores the same way when the routine returns (so nested relays unwind
// in order).
extern "C" std::uintptr_t smt_phase_caller_swap(std::uintptr_t caller, std::uintptr_t resume) noexcept;
