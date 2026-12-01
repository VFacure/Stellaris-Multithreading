#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature income_target_rounds (bit 2^30, the third agent). Adopted from stellaris-engine-fixes by Anodarai (MIT,
// `fast_income_target`); re-implemented here.
//
// CAIEconomicPlan::CalculateIncomeTarget adds the income of the plan's scaling subplans to the total, round after round,
// until some resource's total passes the target, and counts the rounds (r13d). The count then scales the optional
// subplans. There is no limit: a subplan adding 5 of a resource whose target is in the billions takes a billion rounds
// of the main thread.
//
// Every round adds the same income R, because the same subplans are asked with the same scope and target. So once
// round 1 has added R, the count k the loop would reach is the first at which t0 + k*R passes the target in some
// resource that grows. The hook sits on CalcScalingSubplans, the first call of each round, and acts only when it returns
// into this loop (the reviewed return site). At round 0 it keeps the total t0; at round 1 it works out R and k, sets
// the total to t0 + (k-1)*R and the count to k-1. Round 1 then adds R and counts itself, and the engine's own check
// ends the loop at k with the total and count its own rounds would have given. Anything it cannot prove (no resource
// grows, a total or a count that would overflow, a table that changed size) leaves the engine's loop alone.
//
// It reads the caller's registers: rbx is the total table, r12 the target table, r13d the count. The discovery tool
// (tools/income_target_rounds.py) checks that the round writes none of them before its `inc r13d`.
namespace smt {
// The count the engine's loop reaches, or -1 when the hook must not act. t0 is the total before round 0, r what each
// round adds, `done` the rounds already run (the loop did not end at any count up to it). Pure; exposed for tests.
std::int64_t income_target_count(const std::int64_t* t0, const std::int64_t* r, const std::int64_t* target, int n,
                                 std::int64_t done) noexcept;

// The hook's work for one call: the count to continue with (`round` when nothing changes). Exposed for tests.
int income_target_round(void* total_table, void* target_table, int round, std::uintptr_t frame) noexcept;

bool income_target_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
void configure_income_target_rounds(unsigned char* base, const IncomeTargetLayout& layout) noexcept;

// How many loops were shortened and how many rounds that saved (diagnostics and tests).
std::uint64_t income_target_loops_shortened() noexcept;
std::uint64_t income_target_rounds_skipped() noexcept;
}

// The detour MinHook installs on CalcScalingSubplans: register-reading glue around income_target_round.
extern "C" void smt_income_scaling_entry();
// MinHook's trampoline to the engine's CalcScalingSubplans.
extern "C" void* smt_income_original_scaling;
