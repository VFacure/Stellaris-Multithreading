#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature pop_jobs_single_pass (Caspar; adopted from stellaris-perf by Yidhar, MIT: pop_jobs_single_pass). The
// monthly colony update assigns pop jobs for every colony twice in a row: two identical calls of the job routine,
// the second one more iteration over what the first changed. The daily variant of the same update does the same.
// This feature skips the second call of each pair, so the month's assignment is the first pass's and the next
// recompute picks up what the second would have changed. The engine's own recompute of a single colony is one pass.
//
// Hook: the job routine's entry. A call that returns to just after one of the two reviewed second calls is skipped;
// every other caller, and the first call of each pair, reaches the engine unchanged.
namespace smt {
// True when the job routine and both callers hold their reviewed bytes.
bool pop_jobs_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept;
// Binds the hook to the running image. Call once, before the hook is enabled.
void configure_pop_jobs_single_pass(const unsigned char* base, const PopJobsPassLayout& layout) noexcept;

// The job routine takes two arguments at the reviewed call sites; the rest travel on for its other callers.
using UpdatePopJobs = std::uint64_t (*)(void*, void*, void*, void*, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
extern UpdatePopJobs original_update_pop_jobs;
std::uint64_t update_pop_jobs_entry(void* a, void* b, void* c, void* d, std::uint64_t e, std::uint64_t f, std::uint64_t g,
                                    std::uint64_t h);
}
