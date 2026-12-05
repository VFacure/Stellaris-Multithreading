#pragma once
#include "build_adapter.hpp"
#include <cstdint>

// Feature weekly_jobs (task C3): an AI empire's colonies reassign their jobs on one day of each week, the
// owner's weekday; the player's colonies, and an AI's whose war keeps it daily (war_keeps_daily, weekly_ai.hpp), reassign
// every day.
//
// The engine's daily tick calls its job pass (build `daily_jobs`) once with the colony manager. That pass reads only
// the manager's colony-id list (`manager_ids_offset`, count `manager_count_offset`) and hands it, as a range, to the
// job driver (build `job_driver`), which reassigns jobs on every colony in the range and then clears each one's
// "jobs dirty" mark. The hook gives the pass a stand-in manager whose list leaves out every colony whose owner
// ai_cadence_skip() holds today. A held colony keeps its mark and its jobs, and is reassigned on its owner's weekday.
// No engine object is written: the stand-in lives on the hook's stack, the filtered list in the hook's own memory.
//
// A colony names its owner the way the job driver asks it: the colony's host handle (`colony_host_offset`) is
// resolved as the engine's resolver (build `host_resolver`) does, and the host's virtual owner getter
// (`owner_slot_offset`) gives the owner's country id. Any colony whose host or owner cannot be resolved is kept.
namespace smt {
// The host object's interface a colony's handle names, resolved exactly as the engine's resolver does for a live
// handle; nullptr where the engine would fall back to its placeholder object, or for an invalid handle (type -1),
// which the engine treats as fatal and this never resolves.
const unsigned char* colony_host(const unsigned char* base, const WeeklyAiLayout& weekly, const WeeklyJobsLayout& layout,
                                 std::uint64_t handle) noexcept;
// The country that owns the colony with this id, or nullptr when any step of the lookup fails.
const unsigned char* colony_owner(const unsigned char* base, const WeeklyAiLayout& weekly, const WeeklyJobsLayout& jobs,
                                  std::uint32_t colony_id);

// Binds the feature to the running image, with the weekly AI layout whose registry fields every lookup shares.
// configure_weekly_ai() binds the predicate; call it too, before the hook is enabled.
void configure_weekly_jobs(const unsigned char* base, const WeeklyAiLayout& weekly, const WeeklyJobsLayout& layout) noexcept;
// Colonies the gate held back, and handed to the engine, since start-up (diagnostics).
std::uint64_t weekly_jobs_held() noexcept;
std::uint64_t weekly_jobs_passed() noexcept;

// The daily job pass: (colony manager, run flag in the low byte, date). MinHook fills the trampoline. The flag is
// forwarded whole, so the pass sees exactly the register the engine passed.
using DailyJobs = void(*)(void* manager, std::uintptr_t flag, void* date);
extern DailyJobs original_daily_jobs;
void daily_jobs_entry(void* manager, std::uintptr_t flag, void* date);
}
