#include "pop_jobs_single_pass.hpp"
#include "engine_caller.hpp"
#include "feature_activity.hpp"
#include "build_guard.hpp"
#include <initializer_list>

namespace smt {
UpdatePopJobs original_update_pop_jobs = nullptr;

namespace {
// Where the two second calls return to. Written by configure_pop_jobs_single_pass before the hook is enabled.
std::uintptr_t second_returns[2] = {0, 0};
}

bool pop_jobs_routines_match(const unsigned char* base, const BuildAdapter& build) noexcept {
    const auto& jobs = build.pop_jobs_pass;
    for (const Routine* routine : {&jobs.job_routine, &jobs.monthly_update, &jobs.daily_update})
        if (!routine->size || !expected_code(base + routine->rva, routine->size, routine->sha256)) return false;
    return jobs.call_length != 0;
}

void configure_pop_jobs_single_pass(const unsigned char* base, const PopJobsPassLayout& layout) noexcept {
    const auto image = reinterpret_cast<std::uintptr_t>(base);
    second_returns[0] = image + layout.monthly_second_call + layout.call_length;
    second_returns[1] = image + layout.daily_second_call + layout.call_length;
}

namespace {
// The activity summary (feature_activity.hpp): second pop-job passes skipped, and the other calls (the first pass, and
// every other caller) run by the engine.
ActivityCounter pop_pass_activity{"pop_jobs_single_pass", pop_jobs_single_pass,
                                  {{activity_work, "second passes skipped"}, {activity_other, "passes run"}}};
}

std::uint64_t update_pop_jobs_entry(void* a, void* b, void* c, void* d, std::uint64_t e, std::uint64_t f, std::uint64_t g,
                                    std::uint64_t h) {
    // The hook is entered by a jump, so this is the engine caller's return address.
    const auto caller = reinterpret_cast<std::uintptr_t>(smt::engine_caller(__builtin_return_address(0)));
    if (caller == second_returns[0] || caller == second_returns[1]) {
        pop_pass_activity.add(0);
        return 0;
    }
    pop_pass_activity.add(1);
    return original_update_pop_jobs(a, b, c, d, e, f, g, h);
}
}
