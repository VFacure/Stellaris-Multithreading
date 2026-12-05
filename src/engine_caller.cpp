#include "engine_caller.hpp"

extern "C" std::uintptr_t smt_phase_caller_swap(std::uintptr_t caller, std::uintptr_t resume) noexcept {
    smt::RelayedCaller& r = smt::relayed_caller;
    const std::uintptr_t before = r.caller;
    r.caller = caller;
    r.resume = resume;
    return before;
}
