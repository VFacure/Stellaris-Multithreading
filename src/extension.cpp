#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cwchar>
#include "MinHook.h"
#include "build_guard.hpp"
#include "kernels.hpp"
#include "smt_api.hpp"
#include "economic_batch.hpp"
#include "resource_scale.hpp"
#include "task_context.hpp"
#include "modifier_scratch.hpp"
#include "task_trace.hpp"
#include "parallel_guard.hpp"
#include "define_tuning.hpp"
#include "fleet_trace.hpp"
#include "code_patch.hpp"
#include "render_cap.hpp"
#include "weekly_ai.hpp"
#include "weekly_jobs.hpp"
#include "research_cadence.hpp"
#include "country_write_watch.hpp"
#include "research_split.hpp"
#include "country_pieces.hpp"
#include "split_enablers.hpp"
#include "ships_monthly.hpp"
#include "parallel_pool.hpp"
#include "save_writer.hpp"
#include "save_split.hpp"
#include "game_epoch.hpp"
#include "modifier_cascade_gate.hpp"
#include "modifier_coalesce.hpp"
#include "colony_batch.hpp"
#include "flag_scan.hpp"
#include "ai_weight_cache.hpp"
#include "ai_update_caches.hpp"
#include "save_format.hpp"
#include "combat_skip_empty.hpp"
#include "combat_map_lean.hpp"
#include "mega_afford_cache.hpp"
#include "tick_batch.hpp"
#include "spam_guard.hpp"
#include "fleet_ceiling.hpp"
#include "resource_table_memo.hpp"
#include "script_watch.hpp"
#include "script_watch_mods.hpp"
#include "script_sampler.hpp"
#include "map_end_guard.hpp"
#include "guard_report.hpp"
#include "feature_activity.hpp"
#include "isqrt_exact.hpp"
#include "strike_angle_wrap.hpp"
#include "fixed_sine.hpp"
#include "modifier_mark_once.hpp"
#include "asset_read_ahead.hpp"
#include "phase_clock_install.hpp"
#include "combat_capture.hpp"
#include "modifier_scan.hpp"
#include "feature_names.hpp"
#include "settings_file.hpp"
#include "dll_files.hpp"
#include "fleet_power_cache.hpp"
#include "fleet_upgrade_cache.hpp"
#include "fleet_reinforce_throttle.hpp"
#include "tooltip_cache.hpp"
#include "cursor_path_cache.hpp"
#include "ship_daily.hpp"
#include "fleet_hibernate.hpp"
#include "war_front.hpp"
#include "ai_mid_fixes.hpp"
#include "ai_build_plan.hpp"
#include "numeric_fixes.hpp"
#include "pulse_spread.hpp"
#include "threat_cache.hpp"
#include "scripted_trigger_cache.hpp"
#include "mid_hook.hpp"
#include "logistics_cache.hpp"
#include "path_cache.hpp"
#include "galaxy_offscreen.hpp"
#include "offload.hpp"
#include "strike_craft_speed.hpp"
#include "ship_step_skip.hpp"
#include "aura_apply_skip.hpp"
#include "tech_scan.hpp"
#include "fleet_prefetch.hpp"
#include "micro_prefetch.hpp"
#include "fleet_loop5_prefetch.hpp"
#include "strike_craft_prefetch.hpp"
#include "daily_ship_prefetch.hpp"
#include "start_report.hpp"
#include "engine_task_threads.hpp"
#include "pass_grain.hpp"
#include "planet_icon_resources.hpp"
#include "component_weights.hpp"
#include "mega_scores.hpp"
#include "ai_item_order.hpp"
#include "multiplayer_latch.hpp"
#include "heap_swap.hpp"
#include "block_guard.hpp"
#include "instance_lock.hpp"
#include "modifier_links.hpp"
#include "ai_decisions_weekly.hpp"
#include "crash_dump.hpp"
#include <cstdio>
#include <cstring>
#include <initializer_list>

static volatile LONG initialization=0;
static volatile LONG64 active_features=0;
// The second mask word's active bits (smt_api.hpp, Feature2).
static volatile LONG64 active_features2=0;
static bool trace_enabled=false,economic_enabled=false;
// Trace targets are task ids 1..7 in order (validated by the adapter generator):
// index 0 is the economic wrapper, index 5 the two-argument modifier range.
constexpr std::size_t trace_count=7,economic_trace=0,range_trace=5;
static smt::ObservedTask original_traced[trace_count]{};
template<std::size_t Index> static void traced_entry(void* callable) {
    smt::observe_task(SMT_TraceData,Index+1,original_traced[Index],callable);
}
static smt::ObservedTask traced_entries[]={nullptr,&traced_entry<1>,&traced_entry<2>,&traced_entry<3>,&traced_entry<4>,nullptr,&traced_entry<6>};
static_assert(sizeof(traced_entries)/sizeof(traced_entries[0])==trace_count);
static smt::ObservedRangeTask original_modifier_range=nullptr;
static void traced_modifier_range(void* capture,const void* range) {
    smt::observe_range_task(SMT_TraceData,range_trace+1,original_modifier_range,capture,range);
}

static void traced_economic_entry(void* callable) {
    auto work=economic_enabled?&smt::economic_batch_entry:smt::original_economic;
    smt::observe_task(SMT_TraceData,economic_trace+1,work,callable);
}
static bool expected_routine(unsigned char* base,const smt::Routine& routine) noexcept {
    return routine.size && smt::expected_code(base+routine.rva,routine.size,routine.sha256);
}
// The research piece's original when research_split's hook serves it: that hook's trampoline, with the piece's arguments.
static void research_piece_original(void* status,void* second) { smt::original_research_daily(status,second,nullptr,nullptr); }
// The split enablers' routines (A7 option 1): the hooked ones and those whose bytes their contract was read from.
static bool split_enablers_match(unsigned char* base,const smt::SplitEnablersLayout& e) noexcept {
    for(const smt::Routine* r:{&e.build,&e.post,&e.post_or_destroy,&e.scratch_init,&e.default_constructor,&e.null_destructor,
                               &e.base_deleting_destructor,&e.operator_new,&e.generator,&e.batch_generator,&e.scoped_seed,
                               &e.kill_check,&e.alive_check})
        if(!expected_routine(base,*r)) return false;
    return e.piece_count!=0;
}
static bool expected_targets(unsigned char* base,const smt::TraceTarget* targets,std::size_t count) noexcept {
    for(std::size_t i=0;i<count;++i)
        if(!smt::expected_code(base+targets[i].rva,targets[i].size,targets[i].sha256)) return false;
    return true;
}

// Multiplayer latch (multiplayer_latch.hpp): bound once by a successful SMT_Initialize.
static unsigned char* latch_base=nullptr;
static const smt::BuildAdapter* latch_build=nullptr;
static smt::MultiplayerState latch_read(void*) { return smt::armed_multiplayer_state(); }
// Every hook off, every tuned define back to vanilla, every code patch reverted, in that order. Disabling the hooks
// first stops the define reader hooks from tuning again. A patch revert that meets a thread inside its range is
// retried at the next poll; the steps already done are not repeated.
// The redirected calls: the tooltip cache's two (tooltip_cache.hpp), then the fleet prefetch's two
// (fleet_prefetch.hpp), the micro prefetch's two (micro_prefetch.hpp) and the megastructure placement scores' three
// (mega_scores.hpp). Written together, put back together.
static smt::CallRedirect call_redirects[2+smt::fleet_prefetch_sites+smt::micro_prefetch_sites+smt::fleet_loop5_prefetch_sites+smt::strike_craft_prefetch_sites+smt::daily_ship_prefetch_sites+smt::combat_map_lean_sites+smt::mega_scores_sites];
static std::size_t call_redirect_count=0;
static bool calls_redirected=false;
// The mid-routine AI fixes (ai_mid_fixes.hpp, then ai_build_plan.hpp's two runs after them), then the galaxy
// map update's run (galaxy_offscreen.hpp), then the strike craft speed's five runs and the skip's one
// (strike_craft_speed.hpp), then the ship step skip's two runs (ship_step_skip.hpp), then the aura apply skip's two
// runs (aura_apply_skip.hpp), then the tech scan's three runs (tech_scan.hpp), then the planet icon resources'
// four runs (planet_icon_resources.hpp), then the
// component weights' three (component_weights.hpp), then the megastructure placement scores' fork (mega_scores.hpp),
// then the spam guard's retry loop runs (spam_guard.hpp): their
// prepared runs, and whether they are written.
static smt::MidHook ai_mid_hooks[9+smt::strike_craft_speed_runs+smt::strike_craft_skip_runs+smt::ship_step_skip_runs+smt::aura_apply_skip_runs+smt::tech_scan_runs+
                                 smt::planet_icon_resources_runs+smt::component_weights_runs+smt::mega_scores_runs+
                                 smt::spam_loop_capacity];
static std::size_t ai_mid_count=0;
static bool ai_mid_written=false;
constexpr std::uint64_t ai_mid_features=smt::ai_colony_ships|smt::ai_construction_ships|smt::ai_boss_threat_floor|smt::ai_opportunist_wars|smt::ai_war_plan_check;
constexpr std::uint64_t ai_plan_features=smt::ai_build_plan_keep|smt::ai_build_plan_skip;
// The numeric fixes' in-place patches (numeric_fixes.hpp; second mask word), and whether they are written.
static smt::LivePatch numeric_patches[2];
static std::size_t numeric_count=0;
static bool numeric_written=false;
// The exact square root's in-place jumps (isqrt_exact.hpp; second mask word), and whether they are written.
static smt::LivePatch isqrt_patches[smt::isqrt_site_capacity];
static std::size_t isqrt_count=0;
static bool isqrt_written=false;
// The strike craft pass's angle wrap in closed form (strike_angle_wrap.hpp; second mask word), and whether it is written.
static smt::LivePatch angle_patch{};
static bool angle_written=false;
// The fixed-point sine series' body with constant divisions (fixed_sine.hpp; second mask word), and whether it is written.
static smt::LivePatch sine_patch{};
static bool sine_written=false;
// The modifier definitions' mark stored only when clear (modifier_mark_once.hpp; second mask word), and whether written.
static smt::LivePatch mark_patches[smt::modifier_mark_capacity];
static std::size_t mark_count=0;
static bool mark_written=false;
// The save sections' mid-routine hooks (save_split.hpp; the save split or the watch's `save`), once written.
static bool save_sections_written=false;
// The per-subsystem clock (phase_clock_install.hpp): its call-site redirects are written, and what its spans read.
static bool clock_sites_written=false;
static unsigned char* clock_base=nullptr;
static const smt::WeeklyAiLayout* clock_weekly=nullptr;
static std::int32_t clock_day() noexcept { return smt::engine_day(clock_base,*clock_weekly); }
// The pass grain's day (pass_grain.hpp): its control days keep the engine's chunks.
static unsigned char* grain_base=nullptr;
static const smt::WeeklyAiLayout* grain_weekly=nullptr;
static std::int32_t grain_day() noexcept { return smt::engine_day(grain_base,*grain_weekly); }
// The AI item order's day (ai_item_order.hpp): its control days keep the engine's order; its costs are by weekday.
static unsigned char* item_base=nullptr;
static const smt::WeeklyAiLayout* item_weekly=nullptr;
static std::int32_t item_day() noexcept { return smt::engine_day(item_base,*item_weekly); }
static void clock_file(const char* line,bool replace) noexcept {
    if(!replace) { smt::append_dll_file_line(L"stellaris_mt_clock.csv",line); return; }
    try { smt::replace_dll_file(L"stellaris_mt_clock.csv",std::string(line)+"\r\n"); } catch(...) {}
}
// The modifier links' run before the link pass's loop (modifier_links.hpp; part of mimalloc_heap), once
// written. Like the heap hooks it stays for the rest of the process.
static smt::MidHook link_hook;
static bool link_written=false;
// The engine race guards that used to come with mimalloc_heap: the trigger instance lock and the modifier links. They
// guard engine races (instance_lock.hpp, modifier_links.hpp), not the allocator, so they are installed whenever the
// build offers their routines with their reviewed bytes, whichever heap the game uses.
static bool heap_guards=false;
// Their report (guard_report.hpp): one line at start, then one every 30 game days, written from map_end_guard's merge
// task on the engine's thread (one thread at a time). Not from the latch's thread: reading the game's day there could
// meet a game state being freed.
static smt::GuardReport guard_report;
// The per-feature activity summary, under the same lock and from the same task (feature_activity.hpp).
static smt::ActivitySummary activity_summary;
// The features whose work is engine code they rewrote report what is in place now. The kernels and the resource scaler
// answer every call through a detour that has no other path; counting each call would cost a share of the kernel's own
// time, so the summary watches the detour instead. The code patches report their sites.
static smt::ActivityCounter compare_activity{"byte_compare",smt::byte_compare,{{smt::activity_in_place,"detour live"}}};
static smt::ActivityCounter equal_activity{"string_equal",smt::string_equal,{{smt::activity_in_place,"detour live"}}};
static smt::ActivityCounter scale_activity{"resource_scale",smt::resource_scale,{{smt::activity_in_place,"detour live"}}};
static const unsigned char* patch_base=nullptr;
static const smt::BuildAdapter* patch_build=nullptr;
template<std::uint64_t Bit> static void read_patch_activity(std::uint64_t (&t)[smt::activity_slots]) noexcept {
    if(!patch_base || !patch_build) return;
    const smt::PatchSites sites=smt::code_patch_sites(patch_base,*patch_build,Bit);
    t[0]=sites.patched;
    t[1]=sites.other;
}
#define SMT_PATCH_ACTIVITY(feature) \
    static smt::ActivityCounter feature##_activity{#feature,smt::feature, \
        {{smt::activity_in_place,"patch sites in place"},{smt::activity_missing,"patch sites not in place"}}, \
        &read_patch_activity<smt::feature>}
SMT_PATCH_ACTIVITY(fleet_parallel_grain);
SMT_PATCH_ACTIVITY(combat_no_copy);
SMT_PATCH_ACTIVITY(ai_war_distance);
SMT_PATCH_ACTIVITY(ai_survey_monthly);
#undef SMT_PATCH_ACTIVITY
static SRWLOCK guard_report_lock=SRWLOCK_INIT;
static unsigned char* guard_base=nullptr;
static const smt::WeeklyAiLayout* guard_weekly=nullptr;
static void report_guards() {
    if(!guard_base || !guard_weekly || !guard_weekly->game_state_global_rva) return;
    if(!TryAcquireSRWLockExclusive(&guard_report_lock)) return;
    const auto lock=smt::instance_lock_counts();
    const auto links=smt::modifier_link_counts();
    const smt::GuardTotals now{lock.calls,lock.contended,lock.timeouts,links.passes,links.links,links.skipped,
                               smt::map_end_repairs()};
    char line[400];
    const std::int32_t day=smt::engine_day(guard_base,*guard_weekly);
    if(guard_report.tick(day,now,line,sizeof line)) smt::append_dll_log(line);
    // The per-feature activity summary (feature_activity.hpp) keeps the same 30-day clock.
    const smt::FeatureSet active{static_cast<std::uint64_t>(InterlockedCompareExchange64(&active_features,0,0)),
                                 static_cast<std::uint64_t>(InterlockedCompareExchange64(&active_features2,0,0))};
    // Each offload site's line (offload.hpp) follows the window's activity lines.
    if(activity_summary.tick(day,active,&smt::append_dll_log)) {
        smt::offload_report(smt::ActivitySummary::window_days);
        // The pass grain's wait per pass, the engine's chunks against finer ones (pass_grain.hpp).
        if(active.second&smt::bit(smt::Feature2::pass_grain)) smt::pass_grain_report();
        // The AI phase in the engine's order against the costliest first, and its longest items (ai_item_order.hpp).
        if(active.second&smt::bit(smt::Feature2::ai_item_order)) smt::ai_item_order_report();
        // The placement searches, their passes and what they served (mega_scores.hpp).
        if(active.second&smt::bit(smt::Feature2::mega_scores)) smt::mega_scores_report(smt::ActivitySummary::window_days);
    }
    ReleaseSRWLockExclusive(&guard_report_lock);
}

static bool latch_shut_down(void*) {
    static bool hooks_off=false,defines_back=false,patches_back=false;
    const auto active=static_cast<std::uint64_t>(InterlockedCompareExchange64(&active_features,0,0));
    if(!hooks_off) {
        // The heap hooks stay on (heap_swap.hpp): turned off, they would hand mimalloc blocks to the Win32 heap. So do the
        // trigger instance lock and the modifier links that mimalloc needs (instance_lock.hpp, modifier_links.hpp). All
        // other hooks go off in the same queued step, so no thread ever runs with the heap hooks off.
        bool queued=MH_QueueDisableHook(MH_ALL_HOOKS)==MH_OK;
        if(active&smt::mimalloc_heap) {
            const auto& heap=latch_build->mimalloc_heap;
            for(const smt::Routine* routine:{&heap.malloc_base,&heap.calloc_base,&heap.realloc_base,&heap.free_base,&heap.msize_base})
                queued=queued && MH_QueueEnableHook(latch_base+routine->rva)==MH_OK;
        }
        if(heap_guards) {
            const auto& heap=latch_build->mimalloc_heap;
            for(const smt::Routine* routine:{&heap.instance_build,&heap.instance_release,&heap.value_release})
                queued=queued && MH_QueueEnableHook(latch_base+routine->rva)==MH_OK;
        }
        hooks_off=queued && MH_ApplyQueued()==MH_OK;
    }
    if(hooks_off) smt::stop_asset_read_ahead();
    if(hooks_off) smt::stop_script_sampler();
    if(hooks_off && !defines_back) { if(active&smt::define_tuning) smt::restore_tuned_defines(); defines_back=true; }
    if(hooks_off && !patches_back) {
        std::uint64_t patched=0;
        for(std::size_t i=0;i<latch_build->code_patch_count;++i) patched|=latch_build->code_patches[i].feature;
        patched&=active;
        patches_back=(!patched || smt::apply_code_patches(latch_base,*latch_build,patched,true)) &&
                     (!calls_redirected || smt::apply_call_redirects(call_redirects,call_redirect_count,true)) &&
                     (!ai_mid_written || smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count,true)) &&
                     (!numeric_written || smt::apply_live_patches(numeric_patches,numeric_count,true)) &&
                     (!isqrt_written || smt::apply_live_patches(isqrt_patches,isqrt_count,true)) &&
                     (!angle_written || smt::apply_live_patches(&angle_patch,1,true)) &&
                     (!sine_written || smt::apply_live_patches(&sine_patch,1,true)) &&
                     (!mark_written || smt::apply_live_patches(mark_patches,mark_count,true)) &&
                     (!save_sections_written || smt::apply_save_sections(true)) &&
                     (!clock_sites_written || smt::apply_phase_clock_sites(true));
    }
    if(!(hooks_off && defines_back && patches_back)) return false;
    InterlockedExchange64(&active_features,static_cast<LONG64>(active&smt::mimalloc_heap));
    InterlockedExchange64(&active_features2,0);
    return true;
}

// The start-up report (start_report.hpp). Every MinHook create and enable notes its failure with its target and
// MinHook's reason; the macros keep each call's text, which the lifecycle audit counts. A failing return of
// SMT_Initialize reports once, with its source line.
static MH_STATUS noted_hook(MH_STATUS status,const char* what,const void* target) noexcept {
    if(status!=MH_OK) smt::note_start_failure(what,target,MH_StatusToString(status));
    return status;
}
#define MH_CreateHook(target,detour,original) noted_hook(MH_CreateHook(target,detour,original),"hook",(target))
#define MH_QueueEnableHook(target) noted_hook(MH_QueueEnableHook(target),"hook enable",(target))
#define SMT_FAILED(status) smt::report_start_failure((status),__LINE__)

// The start test's image (SMT_StartImageForTests): a build's executable mapped into the test's own memory, which
// SMT_Initialize then works on in place of the process's executable. Null in the game, where that entry refuses.
static unsigned char* test_image=nullptr;
static const smt::BuildAdapter* test_build=nullptr;

// The version of this DLL (the project's VERSION file). The loader starts only a DLL of its own version.
#define SMT_STRINGIZE2(x) #x
#define SMT_STRINGIZE(x) SMT_STRINGIZE2(x)
#ifndef SMT_VERSION
#error "SMT_VERSION must be defined by the build (the VERSION file)"
#endif
extern "C" __declspec(dllexport) const char* WINAPI SMT_Version() { return SMT_STRINGIZE(SMT_VERSION); }

// The settings-file names of `set`, joined by commas, into `out` (cut short when it does not fit).
static void name_features(smt::FeatureSet set,char* out,std::size_t size) {
    std::size_t at=0;
    if(size) out[0]='\0';
    for(const auto& feature:smt::feature_names) {
        if(!(feature.bit&set)) continue;
        const int n=std::snprintf(out+at,size-at,"%s%.*s",at?", ":"",static_cast<int>(feature.name.size()),feature.name.data());
        if(n<0 || static_cast<std::size_t>(n)>=size-at) break;
        at+=static_cast<std::size_t>(n);
    }
}

// Turns everything off as a multiplayer session does, retried while another thread sits inside a range.
static void shut_down_retried() {
    for(unsigned attempt=0;attempt<50 && !latch_shut_down(nullptr);++attempt) Sleep(10);
}

extern "C" __declspec(dllexport) DWORD WINAPI SMT_Initialize(void* parameter) {
    if(!parameter) return smt::invalid_config;
    // `magic` and `size` come first in every layout. They are checked before anything past them is read, so a
    // loader built around another layout is refused without its fields being misread.
    std::uint32_t identity[2];
    std::memcpy(identity,parameter,sizeof(identity));
    if(identity[0]!=smt::api_magic || identity[1]!=sizeof(smt::StartConfig)) return smt::invalid_config;
    const auto config=*static_cast<const smt::StartConfig*>(parameter);
    // Requested features whose own start-up check declined (a prerequisite off, a processor without the instructions,
    // a guard or the clock that could not start). Any of them turns the whole extension off before a hook is enabled.
    std::uint64_t declined=0, declined2=0;
    // The write watch's choice travels only with its feature: at least one candidate or `save`, no unknown bit.
    const bool watching=(config.features2&smt::bit(smt::Feature2::country_write_watch))!=0;
    const bool watch_choice_valid=watching?((config.write_watch&(smt::watch_candidate_bits|smt::watch_save))!=0 &&
                                            !(config.write_watch&~smt::watch_choice_bits))
                                          :config.write_watch==0;
    // The watch's heap fence hooks the executable's allocation routines, which mimalloc_heap hooks too; the run's own
    // blocks are only known without it.
    const bool watch_heap=watching && (config.write_watch&smt::watch_heap)!=0;
    if(!watch_choice_valid || (watch_heap && (config.features&smt::mimalloc_heap)) ||
       config.economic_maximum_chunk>1024 ||
       (!(config.features&smt::economic_batch) && config.economic_maximum_chunk) ||
       (config.features & ~smt::all_features) || (config.features2 & ~smt::all_features2)) return smt::invalid_config;
    if(InterlockedCompareExchange(&initialization,1,0)!=0) return smt::already_initialized;
    const smt::BuildAdapter* build=test_build?test_build:smt::supported_host();
    if(!build) { InterlockedExchange(&initialization,0); return smt::unsupported_build; }
    if(smt::unavailable_features(*build,config.requested()) ||
       // A watch choice that names a candidate this build does not list.
       (watching && ((config.write_watch&smt::watch_candidate_bits)>>build->country_write_watch.candidate_count)) ||
       ((config.features&smt::task_trace) && build->trace_target_count!=trace_count)) {
        InterlockedExchange(&initialization,0); return smt::unavailable_feature;
    }
    auto* base=test_image?test_image:reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    // From here a failing return names what failed in stellaris.exe's log (start_report.hpp).
    smt::begin_start_report(base,build->image_size,build->id,config.requested(),&smt::append_dll_log);
    // Before the game's C runtime has started, its heap handle is null and the first allocation through the game (the
    // save formats' comparison with the runtime) faults in RtlAllocateHeap (I10).
    if(build->mimalloc_heap.crt_heap_rva &&
       !*reinterpret_cast<void* const volatile*>(base+build->mimalloc_heap.crt_heap_rva)) {
        InterlockedExchange(&initialization,0); return smt::runtime_not_started;
    }
    void* compare=base+build->byte_compare.rva;
    void* equality=base+build->string_equal.rva;
    void* economic=base+build->economic_batch.rva;
    void* context=base+build->task_context.rva;
    void* scratch=base+build->modifier_scratch.rva;
    void* resources=base+build->resource_scale.rva;
    // Validate all dependencies before touching any code, even in a one-feature run.
    if((build->byte_compare.size && !expected_routine(base,build->byte_compare)) ||
       (build->string_equal.size && !expected_routine(base,build->string_equal))) {
        InterlockedExchange(&initialization,0); return SMT_FAILED(smt::modified_code);
    }
    if((config.features&(smt::economic_batch|smt::task_trace)) && !expected_routine(base,build->economic_batch)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features&smt::task_context) && !expected_routine(base,build->task_context)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features&smt::modifier_scratch) && !expected_routine(base,build->modifier_scratch)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Code patches: every requested patch's routine must hold its reviewed bytes before anything is written.
    constexpr std::uint64_t patch_features=smt::fleet_parallel_grain|smt::combat_no_copy|smt::ai_war_distance|smt::ai_survey_monthly;
    if((config.features&patch_features) && !smt::code_patches_match(base,*build,config.features&patch_features)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Mid-routine AI fixes: every routine holding a run, BuildStation and the power getter hold their
    // reviewed bytes, each run its original bytes; the game date comes from the weekly AI layout.
    if((config.features&ai_mid_features) && (!build->weekly_ai.game_state_global_rva ||
       !smt::ai_mid_fixes_match(base,build->ai_mid_fixes,config.features&ai_mid_features))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // The AI build plan: the walk, its runs, the Clear, the item check and the routines keep calls.
    if((config.features&ai_plan_features) && !smt::ai_build_plan_match(base,build->ai_build_plan,config.features&ai_plan_features)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Numeric fixes (second word): AddResource holds its reviewed bytes and each patch site its original.
    if(!smt::numeric_fixes_match(base,build->numeric_fixes,config.features2)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // The exact square root (second word): every site's routine holds its reviewed bytes and its loop its shape.
    // The modifier definitions' mark (second word): every site's routine holds its reviewed bytes and the site its store.
    if((config.features2&smt::bit(smt::Feature2::modifier_mark_once)) &&
       !smt::modifier_mark_sites_match(base,build->modifier_mark_once)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // The fixed-point sine series (second word): the routine holds its reviewed bytes.
    if((config.features2&smt::bit(smt::Feature2::fixed_sine)) && !smt::fixed_sine_matches(base,build->fixed_sine)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // The strike craft pass's angle wrap (second word): the body holds its reviewed bytes and the site its loops.
    if((config.features2&smt::bit(smt::Feature2::strike_angle_wrap)) &&
       !smt::strike_angle_wrap_matches(base,build->strike_angle_wrap)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features2&smt::bit(smt::Feature2::isqrt_exact)) && !smt::isqrt_sites_match(base,build->isqrt_exact)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Texture read-ahead (second word): the texture load and the file calls hold their reviewed bytes.
    if((config.features2&smt::bit(smt::Feature2::asset_read_ahead)) && !smt::asset_read_ahead_match(base,build->asset_read_ahead)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Pulse spread (C7, second word): the three routines holding the call sites, the runner, the daily callee
    // and the scope routines the fire calls hold their reviewed bytes; the date and registry come from the weekly AI layout.
    if((config.features2&smt::bit(smt::Feature2::pulse_spread)) && (!build->weekly_ai.game_state_global_rva ||
       !smt::pulse_spread_match(base,build->pulse_spread,config.features2))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // AI threat day cache (C8, second word): the threat sum and every AI call site hold their reviewed bytes.
    if((config.features2&smt::bit(smt::Feature2::ai_threat_day_cache)) && (!build->weekly_ai.game_state_global_rva ||
       !smt::threat_cache_match(base,build->ai_threat_day_cache,config.features2))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Combat skip-empty: the map insert it hooks and the micro update that empties and reads the map.
    if((config.features&smt::combat_skip_empty) && !smt::combat_skip_empty_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Megastructure affordability cache: CanAfford and the placement search it scopes.
    if((config.features&smt::mega_afford_cache) && !smt::mega_afford_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // mimalloc heap: the static C runtime's five heap routines, all hooked, and the routines of the trigger
    // instance lock and the modifier links.
    if((config.features&smt::mimalloc_heap) && !smt::heap_swap_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // The engine race guards: on whenever the build offers their routines with their reviewed bytes (not only with
    // mimalloc_heap, which 1.4 turned off by default: without them a new game corrupted the Windows heap).
    {
        const auto& heap=build->mimalloc_heap;
        heap_guards=heap.instance_build.size && heap.instance_release.size && heap.value_release.size &&
                    heap.link_pass.routine.size && expected_routine(base,heap.instance_build) &&
                    expected_routine(base,heap.instance_release) && expected_routine(base,heap.value_release) &&
                    expected_routine(base,heap.link_pass.routine);
    }
    // Profile only: with no feature but the measurement (profile_features) the engine runs its own code, so the race
    // guards stay out too, as with nothing requested. The bench baseline is the vanilla game plus the measurement.
    const bool behaviour=static_cast<bool>(config.requested()&~smt::profile_features);
    if(!behaviour) heap_guards=false;
    // Tick batching: CheckTick, which it hooks, and HandleTurnTick, whose AI and day ticks it respects.
    if((config.features&smt::tick_batch) && !smt::tick_batch_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features&smt::render_cap) && !smt::render_cap_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Spam guard: the ethics repair, the recount it calls once per pass, the routine holding the repair's reviewed call
    // site, and both direct calls. Its day and country id are the weekly AI's.
    if((config.features2&smt::bit(smt::Feature2::spam_guard)) &&
       (!build->weekly_ai.game_state_global_rva || !smt::ethics_repair_routines_match(base,build->spam_guard.ethics) ||
        !smt::spam_loops_match(base,build->spam_guard))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Fleet ceiling: the queue add it hooks and the routines that prove its layouts. Its day is the weekly AI's.
    // Resource table memo: the passes, the steps it hooks and every routine they reach. Its day is the weekly AI's.
    if((config.features2&smt::bit(smt::Feature2::resource_table_memo)) &&
       (!build->weekly_ai.game_state_global_rva || !smt::resource_table_memo_routines_match(base,build->resource_table_memo))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features2&smt::bit(smt::Feature2::fleet_ceiling)) &&
       (!build->weekly_ai.game_state_global_rva || !smt::fleet_ceiling_routines_match(base,build->fleet_ceiling))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Script watch: the event trigger and event run routines. Its day is the weekly AI's.
    // Map end guard: the merge task's reviewed bytes and the layout the guard walks.
    if((config.features2&smt::bit(smt::Feature2::combat_capture)) && !smt::combat_capture_matches(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features2&smt::bit(smt::Feature2::modifier_scan)) && !smt::modifier_scan_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features2&smt::bit(smt::Feature2::map_end_guard)) && !smt::map_end_guard_matches(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features2&smt::bit(smt::Feature2::script_watch)) &&
       (!build->weekly_ai.game_state_global_rva || !smt::script_watch_routines_match(base,*build))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Fleet power cache: CalcMilitaryPower and every reviewed GUI call site's routine.
    if((config.features&smt::fleet_power_cache) && !smt::fleet_power_cache_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Fleet upgrade cache: CanAffordUpgrade, the CString append it is answered with, the button's routine.
    if((config.features&smt::fleet_upgrade_cache) && !smt::fleet_upgrade_cache_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Fleet reinforce throttle: the grid update and the view update that holds the reviewed call.
    if((config.features&smt::fleet_reinforce_throttle) && !smt::fleet_reinforce_throttle_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Tooltip cache: CTooltipManager::Update and its two provider calls, the CString assign, the reset.
    if((config.features&smt::tooltip_cache) && !smt::tooltip_cache_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Cursor path cache: CalcCanMoveTo and the cursor and hover routines that hold the reviewed calls.
    if((config.features&smt::cursor_path_cache) && !smt::cursor_path_cache_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Ship daily update: task 101's per-ship update, the experience and regen routines it reaches, the owner chain.
    if((config.features&(smt::ship_exp_idle|smt::ai_ship_regen_weekly)) && !smt::ship_daily_routines_match(base,build->ship_daily)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Fleet hibernation: the ship daily routines whose lookups it reuses, and its own update, serial update and repair core.
    if((config.features2&smt::bit(smt::Feature2::fleet_hibernate)) && (!build->ship_daily.update.size || !smt::ship_daily_routines_match(base,build->ship_daily) ||
       !smt::fleet_hibernate_routines_match(base,build->ship_daily,build->fleet_hibernate))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Cold regions: on top of fleet hibernation, through the logistics class routine's reviewed system chain.
    if((config.features2&smt::bit(smt::Feature2::lod_cold_regions)) && (config.features2&smt::bit(smt::Feature2::fleet_hibernate)) && (!build->logistics_class_cache.class_routine.size ||
       !smt::logistics_cache_routines_match(base,build->logistics_class_cache))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Logistics class cache: the class routine and the pass's driver, both hooked, and the kernel that holds the site.
    if((config.features&smt::logistics_class_cache) && !smt::logistics_cache_routines_match(base,build->logistics_class_cache)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Path cache: the path request (hooked), the context builder and append it calls, the table builder and
    // the owner-change handler (both hooked), and every fleet and ETA site's routine.
    const bool route_lines=(config.features2&smt::bit(smt::Feature2::route_line_throttle))!=0;
    if(((config.features&(smt::path_day_cache|smt::cursor_eta_throttle)) || route_lines) && !smt::path_cache_routines_match(base,build->path_cache)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Route lines: the two fleet sites under the selection walk, each a call to the request.
    if(route_lines && !smt::path_route_sites_match(base,build->path_cache)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Paths kept across days: the parameter builder (called), the three table rebuilders, the storm
    // writers and the load fixup, and the live routines (all hooked). Only with the day cache, which it extends.
    if((config.features&smt::path_day_cache) && (config.features2&smt::bit(smt::Feature2::path_keep_days)) &&
       !smt::path_keep_routines_match(base,build->path_cache)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Galaxy map off-screen skip: the system entry's prepare (hooked) and update (its stagger run), the
    // engine's on-screen routine the camera fields come from, and the direction and projection the hook calls.
    if((config.features2&smt::bit(smt::Feature2::galaxy_offscreen_skip)) && !smt::galaxy_offscreen_routines_match(base,build->galaxy_offscreen)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Strike craft speed: the manager, the per-craft update and the five runs inside them.
    if((config.features2&smt::bit(smt::Feature2::strike_craft_speed)) &&
       !smt::strike_craft_speed_routines_match(base,build->strike_craft_speed)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Strike craft skip: the manager (the speed's), the target lookup, the distance and the run at the loop's head.
    if((config.features2&smt::bit(smt::Feature2::strike_craft_skip)) &&
       !smt::strike_craft_skip_routines_match(base,build->strike_craft_speed,build->strike_craft_skip)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Ship step skip: the micro update, the per-ship step and the two runs in the micro update's per-ship loop.
    if((config.features2&smt::bit(smt::Feature2::ship_step_skip)) &&
       !smt::ship_step_skip_routines_match(base,build->ship_step_skip)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Hangar refill: the hangar update and the capacity, and the per-ship step's call of the update.
    if((config.features2&smt::bit(smt::Feature2::hangar_refill)) &&
       !smt::hangar_refill_routines_match(base,build->hangar_refill)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Fleet prefetch: the micro update, the movement routine, the micro step and the movement apply, and the two calls.
    if((config.features2&smt::bit(smt::Feature2::fleet_prefetch)) &&
       !smt::fleet_prefetch_routines_match(base,build->fleet_prefetch)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Combat map lean: the micro update, the map's lookup and the fifth loop's two calls.
    if((config.features2&smt::bit(smt::Feature2::combat_map_lean)) &&
       !smt::combat_map_lean_routines_match(base,build->combat_map_lean)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Daily ship prefetch: the daily update and its ship loop's call.
    if((config.features2&smt::bit(smt::Feature2::daily_ship_prefetch)) &&
       !smt::daily_ship_prefetch_routines_match(base,build->daily_ship_prefetch)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Strike craft prefetch: the strike craft pass's task body and its per-item call.
    if((config.features2&smt::bit(smt::Feature2::strike_craft_prefetch)) &&
       !smt::strike_craft_prefetch_routines_match(base,build->strike_craft_prefetch)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Fleet loop 5 prefetch: the micro update and its fifth loop's lookup call.
    if((config.features2&smt::bit(smt::Feature2::fleet_loop5_prefetch)) &&
       !smt::fleet_loop5_prefetch_routines_match(base,build->fleet_loop5_prefetch)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Micro prefetch: the micro update and its two calls.
    if((config.features2&smt::bit(smt::Feature2::micro_prefetch)) &&
       !smt::micro_prefetch_routines_match(base,build->micro_prefetch)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Tech scan: the scan and the can-research check, the three runs in the scan, and the daily refresh's call.
    if((config.features2&smt::bit(smt::Feature2::tech_scan)) &&
       !smt::tech_scan_routines_match(base,build->tech_scan)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Aura apply skip: the aura dispatcher, the apply, the hash and its inner routine, and the two runs in the loop.
    if((config.features2&smt::bit(smt::Feature2::aura_apply_skip)) &&
       !smt::aura_apply_skip_routines_match(base,build->aura_apply_skip)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Engine task threads: the job system's spawn routine it hooks, the publish routine whose pool global it reads, and
    // the group resize it calls.
    if((config.features2&smt::bit(smt::Feature2::engine_task_threads)) &&
       (!expected_routine(base,build->engine_task_threads.spawn) || !expected_routine(base,build->engine_task_threads.publish) ||
        !expected_routine(base,build->engine_task_threads.resize))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Pass grain: the range split and the task wait it hooks, and the game state the day is read from.
    if((config.features2&smt::bit(smt::Feature2::pass_grain)) &&
       (!build->weekly_ai.game_state_global_rva || !expected_routine(base,build->pass_grain.split) ||
        !expected_routine(base,build->pass_grain.wait))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // AI item order: the dispatcher it hooks, the runner and the task body it hands the list to, its three switches,
    // and the game state the day is read from.
    if((config.features2&smt::bit(smt::Feature2::ai_item_order)) &&
       (!build->weekly_ai.game_state_global_rva || !smt::ai_item_order_routines_match(base,build->ai_item_order))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Planet icon resources: the icons' update helper, the icon's resources routine and the four runs inside them.
    if((config.features2&smt::bit(smt::Feature2::planet_icon_resources)) &&
       !smt::planet_icon_resources_routines_match(base,build->planet_icon_resources)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Component weights: the designer's best-component search, the component weight, the parallel-for and the three
    // runs inside the search.
    if((config.features2&smt::bit(smt::Feature2::component_weights)) &&
       !smt::component_weights_routines_match(base,build->component_weights)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Megastructure placement scores: the placement search, its scoring routine, the three asks, the fork's run and
    // the three calls.
    if((config.features2&smt::bit(smt::Feature2::mega_scores)) &&
       !smt::mega_scores_routines_match(base,build->mega_scores)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features&smt::fleet_trace) && !smt::fleet_kernels_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features&smt::define_tuning) && !smt::defines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Weekly AI and weekly jobs share one predicate: the country update holds the field reads it relies on, the
    // is_at_war evaluator the war count. Weekly AI also checks the planner it hooks; weekly jobs the job pass it hooks,
    // the driver that pass calls, and the host resolver it re-implements.
    // Research cadence and the AI ship regen cadence ask the same predicate, so they share these
    // checks and the binding below.
    constexpr std::uint64_t cadence_features=smt::weekly_ai|smt::weekly_jobs|smt::research_cadence|smt::ai_ship_regen_weekly;
    if(((config.features&cadence_features) || (config.features2&smt::bit(smt::Feature2::fleet_hibernate))) && (!build->multiplayer.routine.size ||
       !expected_routine(base,build->weekly_ai.country_update) || !expected_routine(base,build->weekly_ai.at_war_evaluator))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features&smt::weekly_ai) && !expected_routine(base,build->weekly_ai.planner)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // C6 asks the engine's relation routine, the one has_communications calls, once a day; both are
    // hash-checked. It only lengthens the cadence the gates above ask for.
    if((config.features&smt::ai_unmet_monthly) && (!(config.features&cadence_features) ||
       !expected_routine(base,build->weekly_ai.relation_flags) || !expected_routine(base,build->weekly_ai.has_communications))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // War fronts (second word): the weekly gates' war test, from one pass over the fleets a day. The pass reads the ship
    // daily layout's fleet registry, owner and combat record, and calls the logistics layout's location virtual, so both
    // layouts' reviewed routines must hold their bytes. With no weekly gate on it has nothing to narrow: declined below.
    const bool war_front=(config.features2&smt::bit(smt::Feature2::war_front_cadence)) &&
                         ((config.features&cadence_features) || (config.features2&smt::bit(smt::Feature2::fleet_hibernate)));
    if(war_front && (!build->ship_daily.update.size || !smt::ship_daily_routines_match(base,build->ship_daily) ||
       !build->logistics_class_cache.class_routine.size || !smt::logistics_cache_routines_match(base,build->logistics_class_cache))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features&smt::weekly_jobs) && (!expected_routine(base,build->weekly_jobs.daily_jobs) ||
       !expected_routine(base,build->weekly_jobs.job_driver) || !expected_routine(base,build->weekly_jobs.host_resolver))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // AI decisions weekly (second word): the decision planner it hooks, the minister's country getter it calls, and the
    // minister's one call of the planner; and, as for the cadence features, the weekly predicate's own checks (the
    // country update holds the field reads, the is_at_war evaluator the war count, the multiplayer test).
    const bool decisions=(config.features2&smt::bit(smt::Feature2::ai_decisions_weekly))!=0;
    if(decisions && (!build->ai_decisions_weekly.planner.size || !build->multiplayer.routine.size ||
       !expected_routine(base,build->weekly_ai.country_update) || !expected_routine(base,build->weekly_ai.at_war_evaluator) ||
       !expected_routine(base,build->ai_decisions_weekly.planner) || !expected_routine(base,build->ai_decisions_weekly.country_of) ||
       !smt::decision_call_matches(base,build->ai_decisions_weekly))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Research cadence: the modifier routine it hooks, and the two callers that tie a research status to its country.
    if((config.features&smt::research_cadence) && (!expected_routine(base,build->research_cadence.modifier) ||
       !expected_routine(base,build->research_cadence.gain) || !expected_routine(base,build->research_cadence.daily_update))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Research split (A6, second word): the research cadence routines (the modifier it computes ahead, the daily
    // update it hooks), and the write watch's routines, whose country class and globals are its fence. The watch hooks
    // the same daily update, and must see the unmodified game, so the two never run together.
    const bool splitting=(config.features2&smt::bit(smt::Feature2::research_split))!=0;
    if(splitting && watching) { InterlockedExchange(&initialization,0); return smt::invalid_config; }
    if(splitting && (!build->multiplayer.routine.size || !build->weekly_ai.country_registry_global_rva ||
       !build->weekly_ai.game_state_global_rva || !expected_routine(base,build->research_cadence.modifier) ||
       !expected_routine(base,build->research_cadence.gain) || !expected_routine(base,build->research_cadence.daily_update) ||
       !smt::country_write_watch_routines_match(base,build->country_write_watch))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Country pieces (A7 option 1, second word): the split enablers, the write watch's candidates (the pieces
    // themselves) and the registry. The watch hooks the same candidates, so the two never run together.
    constexpr std::uint64_t piece_bits=smt::bit(smt::Feature2::piece_research)|smt::bit(smt::Feature2::piece_projects)|
                                       smt::bit(smt::Feature2::piece_diplomacy)|smt::bit(smt::Feature2::piece_detection);
    const std::uint64_t pieces=config.features2&piece_bits;
    // Ships monthly (A6 target #4): its three routines and the loop that calls them, the split enablers (its
    // streams) and the write watch's country class and globals (its fence).
    const bool ships=(config.features2&smt::bit(smt::Feature2::ships_monthly))!=0;
    const auto& ships_layout=build->ships_monthly;
    if(ships && (!expected_routine(base,ships_layout.monthly_update) || !expected_routine(base,ships_layout.fleet_update) ||
       !expected_routine(base,ships_layout.navy) || !expected_routine(base,ships_layout.growth) ||
       !expected_routine(base,ships_layout.fleet_deleting_destructor))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    const bool need_enablers=pieces || ships;
    if(pieces && watching) { InterlockedExchange(&initialization,0); return smt::invalid_config; }
    if(need_enablers && (!build->multiplayer.routine.size || !build->weekly_ai.country_registry_global_rva ||
       !build->weekly_ai.game_state_global_rva || !split_enablers_match(base,build->split_enablers) ||
       !smt::country_write_watch_routines_match(base,build->country_write_watch))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Country write watch: the daily update that holds the candidates' call sites, the deleting destructor the
    // country size was read from, and every candidate; the countries come from the weekly AI layout's registry.
    if(watching && (!build->weekly_ai.country_registry_global_rva ||
       !smt::country_write_watch_routines_match(base,build->country_write_watch))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Its heap fence (A7): the four allocation routines it hooks hold their reviewed bytes.
    if(watch_heap && !build->mimalloc_heap.malloc_base.size) { InterlockedExchange(&initialization,0); return smt::unavailable_feature; }
    if(watch_heap && (!expected_routine(base,build->mimalloc_heap.malloc_base) || !expected_routine(base,build->mimalloc_heap.calloc_base) ||
       !expected_routine(base,build->mimalloc_heap.realloc_base) || !expected_routine(base,build->mimalloc_heap.free_base))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Save sections: the save split, or the write watch's `save` choice. Both mid-hook the gamestate
    // writer's section sites and hook the writer itself, so the two never run together, and both read the memory file,
    // blob and writer through the fast save writer's reviewed layout.
    const bool save_splitting=(config.features2&smt::bit(smt::Feature2::save_split))!=0;
    const bool save_watching=watching && (config.write_watch&smt::watch_save)!=0;
    if(save_splitting && watching) { InterlockedExchange(&initialization,0); return smt::invalid_config; }
    if((save_splitting || save_watching) && (!build->save_sections.section_count || !build->save_writer.blob_grow.size ||
       (save_splitting && !build->multiplayer.routine.size))) {
        InterlockedExchange(&initialization,0); return smt::unavailable_feature;
    }
    if((save_splitting || save_watching) && (!smt::save_sections_routines_match(base,*build) || !smt::save_writer_routines_match(base,*build))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // The game epoch (game_epoch.hpp): every feature that keeps an answer across calls under a day, id or
    // address listens to it. Its two routines are detoured whenever one of them is on and the build offers them.
    const bool epoch_listeners=(config.features&(smt::modifier_coalesce|smt::ai_colony_ships|smt::ai_construction_ships|
                                                 smt::research_cadence))!=0 ||
        (config.features2&(smt::bit(smt::Feature2::ai_threat_day_cache)|smt::bit(smt::Feature2::research_split)|
                           smt::bit(smt::Feature2::piece_research)|smt::bit(smt::Feature2::piece_projects)|
                           smt::bit(smt::Feature2::piece_diplomacy)|smt::bit(smt::Feature2::piece_detection)|
                           smt::bit(smt::Feature2::ships_monthly)|smt::bit(smt::Feature2::spam_guard)|
                           smt::bit(smt::Feature2::fleet_ceiling)|smt::bit(smt::Feature2::resource_table_memo)))!=0;
    const bool epoch_hooks=epoch_listeners && build->game_epoch.load_key.size!=0;
    if(epoch_hooks && !smt::game_epoch_routines_match(base,build->game_epoch)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Fast save writer: the five entries it hooks and the nine routines their engine paths rely on.
    if((config.features&smt::save_fast_writer) && !smt::save_writer_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Modifier cascade gate: the cascade routine it hooks, the rebuild routine it calls, the routines its
    // content layout was read from, and every routine that holds a site it acts on.
    if((config.features&smt::modifier_cascade_gate) && !smt::cascade_gate_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Colony monthly batch: the pass, the rebuild, the cached-values routine and the flush, which it hooks, the
    // clear and invalidate routines it calls, and every routine that holds a site it acts on.
    if((config.features&smt::colony_monthly_batch) && !smt::colony_batch_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // AI weight cache: the weight factor routine and the country AI update, which it hooks, and the scope
    // constructor its scope layout was read from.
    // The country AI update window serves the AI weight cache and the rule cache: the country AI update it hooks and
    // the scope constructor the scope key was read from, then each feature's own routine.
    constexpr std::uint64_t ai_update_features=smt::ai_weight_cache|smt::rule_cache;
    // The scripted trigger cache (C7, second word) uses the same window, and the component weights refuse to fork inside
    // it (component_weights.hpp), so they need it installed too.
    const bool scripted_triggers=(config.features2&smt::bit(smt::Feature2::scripted_trigger_cache))!=0;
    const bool component_window=(config.features2&smt::bit(smt::Feature2::component_weights))!=0;
    // The AI item order times each item in the window (ai_item_order.hpp).
    const bool item_window=(config.features2&smt::bit(smt::Feature2::ai_item_order))!=0;
    // The megastructure placement scores fork only inside the window (mega_scores.hpp).
    const bool mega_window=(config.features2&smt::bit(smt::Feature2::mega_scores))!=0;
    const bool ai_update_window=(config.features&ai_update_features) || scripted_triggers || component_window ||
                                item_window || mega_window;
    if((ai_update_window && !smt::ai_weight_routines_match(base,*build)) ||
       (scripted_triggers && !smt::scripted_trigger_routine_matches(base,*build)) ||
       ((config.features&smt::rule_cache) && !smt::rule_cache_routine_matches(base,*build))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Flag scan: the has-flag evaluator, which it hooks.
    if((config.features&smt::flag_simd) && !smt::flag_simd_routine_matches(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Fast save formats: the two printf thunks it hooks, and the runtime routines it calls in their place.
    if((config.features&smt::save_fast_format) && !smt::save_format_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features&smt::resource_scale) && !expected_routine(base,build->resource_scale)) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    if((config.features&smt::task_trace) &&
       (!expected_targets(base,build->trace_targets,build->trace_target_count) ||
        !expected_targets(base,build->trace_dependencies,build->trace_dependency_count))) {
        InterlockedExchange(&initialization,0);return SMT_FAILED(smt::modified_code);
    }
    // Single-player only. A build with the guard is checked first; a multiplayer session gets no hook at all.
    if(build->multiplayer.routine.size) {
        if(!expected_routine(base,build->multiplayer.routine)) { InterlockedExchange(&initialization,0); return SMT_FAILED(smt::modified_code); }
        if(smt::read_multiplayer(base,build->multiplayer)!=smt::MultiplayerState::single_player) {
            InterlockedExchange(&initialization,0); return smt::multiplayer_session;
        }
        smt::arm_multiplayer_guard(base,build->multiplayer);
    }
    // Nothing requested: the game runs untouched, the race guards included. They guard engine races our features open
    // (the engine alone runs clean on the Windows heap), and "everything off" stays the vanilla baseline to compare with.
    if(!config.requested()) { InterlockedExchange(&initialization,0); return smt::ok; }
    HMODULE pinned;
    // The DLL stays resident until process exit. No unsafe hot-unload path.
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(&SMT_Initialize),&pinned)) return smt::system_error;
    // Crash evidence (crash_dump.hpp): dumps and stellaris_mt_crash.log beside this DLL. Without them the game runs on.
    {
        wchar_t folder[1024];
        const DWORD n=GetModuleFileNameW(pinned,folder,1024);
        wchar_t* slash=n && n<1024?std::wcsrchr(folder,L'\\'):nullptr;
        if(slash) { slash[1]=L'\0'; smt::install_crash_dump(folder); }
    }
    if(config.features&smt::mimalloc_heap) {
        smt::heap_swap_watch([](const char* line) { smt::crash_note(line); },
                             [](std::uintptr_t block) { smt::crash_dump_now("heap",block); });
        // Where a reported block was freed. Without it the report still names the block.
        smt::heap_swap_trace_frees(base);
        // The freed-block guard (block_guard.hpp): a diagnostic inside these hooks, off in a fresh install. Its
        // log sits beside the DLL. A guard that cannot start leaves the heap as it is, and says so in the crash log.
        if(config.features2&smt::bit(smt::Feature2::freed_block_guard)) {
            wchar_t guard_log[1024];
            const DWORD n=GetModuleFileNameW(pinned,guard_log,1024);
            wchar_t* slash=n && n<1000?std::wcsrchr(guard_log,L'\\'):nullptr;
            if(slash) std::wcscpy(slash+1,L"stellaris_mt_guard.log");
            if(!slash || !smt::start_block_guard(base,guard_log)) {
                smt::crash_note("freed_block_guard: could not start (region, log or handler)");
                declined2|=smt::bit(smt::Feature2::freed_block_guard);
            }
        }
    } else if(config.features2&smt::bit(smt::Feature2::freed_block_guard)) {
        smt::crash_note("freed_block_guard: needs mimalloc_heap on");
        declined2|=smt::bit(smt::Feature2::freed_block_guard);
    }
    trace_enabled=(config.features&smt::task_trace)!=0;
    economic_enabled=(config.features&smt::economic_batch)!=0;
    if(trace_enabled && !smt::initialize_trace(SMT_TraceData,config.features))return smt::system_error;
    // Fleet tracing shares the exported buffer; it initializes it when task tracing does not.
    if(!trace_enabled && (config.features&smt::fleet_trace) && !smt::initialize_trace(SMT_TraceData,config.features))
        return smt::system_error;
    if(MH_Initialize()!=MH_OK) return SMT_FAILED(smt::hook_error);
    if((config.features&smt::fleet_trace) && !smt::queue_fleet_trace_hooks(base,*build,SMT_TraceData)) return SMT_FAILED(smt::hook_error);
    if((config.features&smt::byte_compare) &&
       MH_CreateHook(compare,reinterpret_cast<void*>(&smt::compare_bytes),nullptr)!=MH_OK) return SMT_FAILED(smt::hook_error);
    if((config.features&smt::string_equal) &&
       MH_CreateHook(equality,reinterpret_cast<void*>(&smt::equal_strings),nullptr)!=MH_OK) return SMT_FAILED(smt::hook_error);
    if(config.features&(smt::economic_batch|smt::task_trace)) {
        smt::economic_policy={reinterpret_cast<smt::EconomicCompute>(base+build->economic_callback_rva),static_cast<std::int32_t>(config.economic_maximum_chunk)};
    if(build->economic_id_check.id_table_rva) {
        smt::economic_policy.id_table=reinterpret_cast<const std::uint32_t* const*>(base+build->economic_id_check.id_table_rva);
        smt::economic_policy.id_count=reinterpret_cast<const std::uint32_t*>(base+build->economic_id_check.id_count_rva);
    }
        // With tracing off, the existing economic optimization gets no timing
        // branch or observer frame in its hot entry path.
        auto entry=trace_enabled?&traced_economic_entry:&smt::economic_batch_entry;
        if(MH_CreateHook(economic,reinterpret_cast<void*>(entry),reinterpret_cast<void**>(&smt::original_economic))!=MH_OK)return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::task_context) smt::task_context_layout=build->task_context_layout;
    if((config.features&smt::task_context) &&
       MH_CreateHook(context,reinterpret_cast<void*>(&smt::task_context_entry),
                     reinterpret_cast<void**>(&smt::original_task_context))!=MH_OK)return SMT_FAILED(smt::hook_error);
    if(config.features&smt::modifier_scratch) smt::modifier_scratch_layout=build->modifier_scratch_layout;
    if((config.features&smt::modifier_scratch) &&
       MH_CreateHook(scratch,reinterpret_cast<void*>(&smt::modifier_scratch_entry),
                     reinterpret_cast<void**>(&smt::original_modifier_scratch))!=MH_OK)return SMT_FAILED(smt::hook_error);
    if((config.features&smt::resource_scale) &&
       MH_CreateHook(resources,reinterpret_cast<void*>(&smt::scale_resources),nullptr)!=MH_OK)return SMT_FAILED(smt::hook_error);
    if(trace_enabled)for(std::size_t i=1;i<trace_count;++i)if(i!=range_trace) {
        if(MH_CreateHook(base+build->trace_targets[i].rva,reinterpret_cast<void*>(traced_entries[i]),
                         reinterpret_cast<void**>(&original_traced[i]))!=MH_OK)return SMT_FAILED(smt::hook_error);
    }
    if(trace_enabled && MH_CreateHook(base+build->trace_targets[range_trace].rva,reinterpret_cast<void*>(&traced_modifier_range),
                                      reinterpret_cast<void**>(&original_modifier_range))!=MH_OK)return SMT_FAILED(smt::hook_error);
    if((config.features&smt::byte_compare) && MH_QueueEnableHook(compare)!=MH_OK) return SMT_FAILED(smt::hook_error);
    if((config.features&smt::string_equal) && MH_QueueEnableHook(equality)!=MH_OK) return SMT_FAILED(smt::hook_error);
    if((config.features&(smt::economic_batch|smt::task_trace)) && MH_QueueEnableHook(economic)!=MH_OK) return SMT_FAILED(smt::hook_error);
    if((config.features&smt::task_context) && MH_QueueEnableHook(context)!=MH_OK) return SMT_FAILED(smt::hook_error);
    if((config.features&smt::modifier_scratch) && MH_QueueEnableHook(scratch)!=MH_OK)return SMT_FAILED(smt::hook_error);
    if((config.features&smt::resource_scale) && MH_QueueEnableHook(resources)!=MH_OK)return SMT_FAILED(smt::hook_error);
    // The activity summary watches these detours (feature_activity.hpp); a counter whose bit is off writes nothing.
    compare_activity.watch(0,compare,reinterpret_cast<const void*>(&smt::compare_bytes));
    equal_activity.watch(0,equality,reinterpret_cast<const void*>(&smt::equal_strings));
    scale_activity.watch(0,resources,reinterpret_cast<const void*>(&smt::scale_resources));
    smt::task_context_activity.watch(0,context,reinterpret_cast<const void*>(&smt::task_context_entry));
    smt::modifier_scratch_activity.watch(0,scratch,reinterpret_cast<const void*>(&smt::modifier_scratch_entry));
    patch_base=base;
    patch_build=build;
    void* define_readers[]={base+build->define_readers.int32.rva,base+build->define_readers.fixed64.rva};
    if(config.features&smt::define_tuning) {
        smt::configure_define_tuning(base,build->defines,build->define_count);
        if(MH_CreateHook(define_readers[0],reinterpret_cast<void*>(&smt::int32_reader_entry),
                         reinterpret_cast<void**>(&smt::original_int32_reader))!=MH_OK ||
           MH_CreateHook(define_readers[1],reinterpret_cast<void*>(&smt::fixed64_reader_entry),
                         reinterpret_cast<void**>(&smt::original_fixed64_reader))!=MH_OK ||
           MH_QueueEnableHook(define_readers[0])!=MH_OK || MH_QueueEnableHook(define_readers[1])!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if((config.features&cadence_features) || (config.features2&smt::bit(smt::Feature2::fleet_hibernate)) || decisions)
        smt::configure_weekly_ai(base,build->weekly_ai);
    if(config.features&cadence_features) smt::enable_unmet_cadence((config.features&smt::ai_unmet_monthly)!=0);
    if(war_front) smt::configure_war_front(base,build->weekly_ai,build->ship_daily,build->logistics_class_cache);
    smt::set_war_daily_test(war_front?&smt::war_front_keeps_daily:nullptr);
    if(config.features&smt::weekly_jobs) {
        void* pass=base+build->weekly_jobs.daily_jobs.rva;
        smt::configure_weekly_jobs(base,build->weekly_ai,build->weekly_jobs);
        if(MH_CreateHook(pass,reinterpret_cast<void*>(&smt::daily_jobs_entry),
                         reinterpret_cast<void**>(&smt::original_daily_jobs))!=MH_OK || MH_QueueEnableHook(pass)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::weekly_ai) {
        void* planner=base+build->weekly_ai.planner.rva;
        if(MH_CreateHook(planner,reinterpret_cast<void*>(&smt::ai_planner_entry),
                         reinterpret_cast<void**>(&smt::original_ai_planner))!=MH_OK || MH_QueueEnableHook(planner)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(decisions) {
        void* planner=base+build->ai_decisions_weekly.planner.rva;
        smt::configure_ai_decisions_weekly(base,build->weekly_ai,build->ai_decisions_weekly);
        if(MH_CreateHook(planner,reinterpret_cast<void*>(&smt::decision_planner_entry),
                         reinterpret_cast<void**>(&smt::original_decision_planner))!=MH_OK || MH_QueueEnableHook(planner)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::tick_batch) {
        void* check=base+build->tick_batch.check_tick.rva;
        smt::configure_tick_batch(build->tick_batch,smt::tick_batch_globals(base,build->tick_batch));
        if(MH_CreateHook(check,reinterpret_cast<void*>(&smt::check_tick_entry),
                         reinterpret_cast<void**>(&smt::original_check_tick))!=MH_OK || MH_QueueEnableHook(check)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::engine_task_threads)) {
        // The job system starts once, on the main thread, after this start (the loader starts at WinMain): the hook on
        // its spawn routine grows the normal group right after it. An injected start finds the pool running: it is
        // left as it is, and the log says so.
        smt::configure_engine_task_threads(base,build->engine_task_threads);
        if(!smt::note_engine_task_threads_running()) {
            void* spawn=base+build->engine_task_threads.spawn.rva;
            if(MH_CreateHook(spawn,reinterpret_cast<void*>(&smt::engine_spawn_entry),
                             reinterpret_cast<void**>(&smt::original_engine_spawn))!=MH_OK || MH_QueueEnableHook(spawn)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
    }
    if(config.features2&smt::bit(smt::Feature2::pass_grain)) {
        // The engine's range split and its task wait, both at their entry: finer claims from the proven sites, and the
        // main thread's waits timed per pass. The main thread is the process's first (the game loop's).
        grain_base=base;
        grain_weekly=&build->weekly_ai;
        smt::configure_pass_grain(base,build->pass_grain,&grain_day);
        void* split=base+build->pass_grain.split.rva;
        void* wait=base+build->pass_grain.wait.rva;
        if(MH_CreateHook(split,reinterpret_cast<void*>(&smt::engine_split_entry),
                         reinterpret_cast<void**>(&smt::original_engine_split))!=MH_OK || MH_QueueEnableHook(split)!=MH_OK ||
           MH_CreateHook(wait,reinterpret_cast<void*>(&smt::engine_task_wait_entry),
                         reinterpret_cast<void**>(&smt::original_engine_task_wait))!=MH_OK || MH_QueueEnableHook(wait)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::ai_item_order)) {
        // The AI dispatcher at its entry: the items handed over costliest first, each timed by the country AI update
        // window. The main thread is the process's first (the game loop's).
        item_base=base;
        item_weekly=&build->weekly_ai;
        smt::configure_ai_item_order(base,build->ai_item_order,&item_day,&smt::parallel_work_allowed,
                                     build->weekly_ai.ai_country_offset);
        smt::set_ai_update_timing(&smt::ai_item_timed);
        void* dispatcher=base+build->ai_item_order.dispatcher.rva;
        if(MH_CreateHook(dispatcher,reinterpret_cast<void*>(&smt::ai_dispatch_entry),
                         reinterpret_cast<void**>(&smt::original_ai_dispatch))!=MH_OK ||
           MH_QueueEnableHook(dispatcher)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::spam_guard)) {
        // The [spam_guard] numbers from stellaris_mt.ini beside the DLL; the defaults when it is absent or invalid (the
        // loader refuses an invalid file before this runs).
        smt::SpamGuardSettings spam{};
        std::string text;
        if(smt::read_dll_settings(text)) {
            const auto parsed=smt::parse_settings(text);
            if(parsed.valid) spam=parsed.spam;
        }
        static struct SpamGame { unsigned char* base; const smt::WeeklyAiLayout* weekly; } spam_game{};
        spam_game={base,&build->weekly_ai};
        smt::SpamWorld world{};
        world.day_key=[](void* context)->std::int64_t {
            const auto* game=static_cast<const SpamGame*>(context);
            return smt::game_day_key(game->base,*game->weekly);
        };
        world.allowed=[](void*) { return smt::armed_multiplayer_state()==smt::MultiplayerState::single_player; };
        world.context=&spam_game;
        smt::configure_spam_guard(spam,world);
        const auto& ethics=build->spam_guard.ethics;
        const std::size_t index=smt::add_spam_operation(
            smt::ethics_repair_operation(ethics,reinterpret_cast<const std::int32_t*>(base+ethics.cap_rva)),
            base+ethics.entry_resume,base+ethics.pass_resume);
        if(index>=smt::spam_operation_capacity) return SMT_FAILED(smt::hook_error);
        void* repair=base+ethics.entry.rva;
        void* recount=base+ethics.pass.rva;
        if(MH_CreateHook(repair,reinterpret_cast<void*>(smt::spam_entry_detour(index)),
                         reinterpret_cast<void**>(smt::spam_entry_original(index)))!=MH_OK || MH_QueueEnableHook(repair)!=MH_OK ||
           MH_CreateHook(recount,reinterpret_cast<void*>(smt::spam_pass_detour(index)),
                         reinterpret_cast<void**>(smt::spam_pass_original(index)))!=MH_OK || MH_QueueEnableHook(recount)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::resource_table_memo)) {
        static struct MemoGame { unsigned char* base; const smt::WeeklyAiLayout* weekly; } memo_game{};
        memo_game={base,&build->weekly_ai};
        smt::ResourceMemoWorld world{};
        world.day_key=[](void* context)->std::int64_t {
            const auto* game=static_cast<const MemoGame*>(context);
            return smt::game_day_key(game->base,*game->weekly);
        };
        world.allowed=[](void*) { return smt::armed_multiplayer_state()==smt::MultiplayerState::single_player; };
        world.context=&memo_game;
        const auto& memo=build->resource_table_memo;
        smt::configure_resource_table_memo(memo,smt::resource_memo_places(base,memo),world);
        void* upkeep=base+memo.upkeep_step.rva;
        void* second=base+memo.second_step.rva;
        if(MH_CreateHook(upkeep,reinterpret_cast<void*>(&smt::upkeep_step_entry),
                         reinterpret_cast<void**>(&smt::original_upkeep_step))!=MH_OK || MH_QueueEnableHook(upkeep)!=MH_OK ||
           MH_CreateHook(second,reinterpret_cast<void*>(&smt::second_step_entry),
                         reinterpret_cast<void**>(&smt::original_second_step))!=MH_OK || MH_QueueEnableHook(second)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::fleet_ceiling)) {
        // The [fleet_ceiling] naval capacity from stellaris_mt.ini beside the DLL; the default when absent (the loader
        // refuses an invalid file before this runs). 0 leaves the hook installed and passing everything through.
        smt::FleetCeilingSettings fleet{};
        std::string text;
        if(smt::read_dll_settings(text)) {
            const auto parsed=smt::parse_settings(text);
            if(parsed.valid) fleet=parsed.fleet;
        }
        static struct FleetGame { unsigned char* base; const smt::WeeklyAiLayout* weekly; } fleet_game{};
        fleet_game={base,&build->weekly_ai};
        smt::FleetCeilingWorld world{};
        world.day_key=[](void* context)->std::int64_t {
            const auto* game=static_cast<const FleetGame*>(context);
            return smt::game_day_key(game->base,*game->weekly);
        };
        world.allowed=[](void*) { return smt::armed_multiplayer_state()==smt::MultiplayerState::single_player; };
        world.context=&fleet_game;
        smt::configure_fleet_ceiling(base,build->fleet_ceiling,fleet.naval_capacity,world);
        void* add=base+build->fleet_ceiling.queue_add_routine.rva;
        if(MH_CreateHook(add,reinterpret_cast<void*>(&smt::queue_add_entry),
                         reinterpret_cast<void**>(&smt::original_queue_add))!=MH_OK || MH_QueueEnableHook(add)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::script_watch)) {
        // Detection only: per event, its trigger checks and runs and their time; the [script_watch] numbers from
        // stellaris_mt.ini (the defaults when absent). Each event's mod comes from the playset's event files, read (never
        // written) once on a background thread the game never waits for (script_watch_mods.hpp).
        smt::ScriptWatchSettings watch{};
        std::string text;
        if(smt::read_dll_settings(text)) {
            const auto parsed=smt::parse_settings(text);
            if(parsed.valid) watch=parsed.watch;
        }
        static struct WatchGame { unsigned char* base; const smt::WeeklyAiLayout* weekly; } watch_game{};
        watch_game={base,&build->weekly_ai};
        smt::ScriptWatchWorld world{};
        world.day_key=[](void* context)->std::int64_t {
            const auto* game=static_cast<const WatchGame*>(context);
            return smt::game_day_key(game->base,*game->weekly);
        };
        world.context=&watch_game;
        world.trigger_name_offset=build->script_watch.trigger_name_offset;
        world.run_name_offset=build->script_watch.run_name_offset;
        world.mod_of=&smt::event_mod_of;
        world.mods_ready=&smt::event_mod_index_ready;
        world.scripted_trigger_name_offset=build->script_watch.scripted_trigger_name_offset;
        world.on_action_name_offset=build->script_watch.on_action_name_offset;
        world.object_mod_of=&smt::script_object_mod_of;
        smt::configure_script_watch(watch,world);
        smt::start_event_mod_index();
        // The sampled section, only when [script_watch] sampled = 1 (off by default): a hidden thread samples which script
        // object the main thread (this one) is inside. The scripted trigger evaluation and the on_action runner are marked
        // by the features that already hook them; when those are off, the watch hooks them itself (a routine is hooked
        // once). Off, no thread starts, nothing marks, and no routine beyond the event pair is hooked.
        if(watch.sampled) smt::start_script_sampler(1000);
        if(watch.sampled && !(config.features2&smt::bit(smt::Feature2::scripted_trigger_cache)) && build->scripted_trigger_cache.evaluate.size &&
           smt::expected_code(base+build->scripted_trigger_cache.evaluate.rva,build->scripted_trigger_cache.evaluate.size,
                              build->scripted_trigger_cache.evaluate.sha256)) {
            void* evaluate=base+build->scripted_trigger_cache.evaluate.rva;
            if(MH_CreateHook(evaluate,reinterpret_cast<void*>(&smt::watch_scripted_trigger_entry),
                             reinterpret_cast<void**>(&smt::original_watch_scripted_trigger))!=MH_OK || MH_QueueEnableHook(evaluate)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
        if(watch.sampled && !(config.features2&smt::bit(smt::Feature2::pulse_spread)) && build->pulse_spread.runner.size &&
           smt::expected_code(base+build->pulse_spread.runner.rva,build->pulse_spread.runner.size,build->pulse_spread.runner.sha256)) {
            void* runner=base+build->pulse_spread.runner.rva;
            if(MH_CreateHook(runner,reinterpret_cast<void*>(&smt::watch_on_action_entry),
                             reinterpret_cast<void**>(&smt::original_watch_on_action))!=MH_OK || MH_QueueEnableHook(runner)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
        void* trigger=base+build->script_watch.event_trigger.rva;
        void* run=base+build->script_watch.event_run.rva;
        if(MH_CreateHook(trigger,reinterpret_cast<void*>(&smt::event_trigger_entry),
                         reinterpret_cast<void**>(&smt::original_event_trigger))!=MH_OK || MH_QueueEnableHook(trigger)!=MH_OK ||
           MH_CreateHook(run,reinterpret_cast<void*>(&smt::event_run_entry),
                         reinterpret_cast<void**>(&smt::original_event_run))!=MH_OK || MH_QueueEnableHook(run)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::asset_read_ahead)) {
        // Times each texture load and notes its path; the first load starts the read-ahead of the last sessions' list.
        smt::configure_asset_read_ahead(base,build->asset_read_ahead);
        void* load=base+build->asset_read_ahead.texture_load.rva;
        if(MH_CreateHook(load,smt::asset_texture_load_detour(),smt::asset_texture_load_original())!=MH_OK ||
           MH_QueueEnableHook(load)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::map_end_guard)) {
        // Before the engine walks an id set in the merge task, a 0 end marker gets back the 0xff its grow wrote.
        const auto& g=build->map_end_guard.layout;
        const std::uintptr_t image=reinterpret_cast<std::uintptr_t>(base);
        smt::configure_map_end_guard({g.context,g.head,g.chain,g.stride,g.slots,g.mask,g.extra},image,image+build->image_size);
        guard_base=base;
        guard_weekly=&build->weekly_ai;
        smt::merge_task_observer=&report_guards;
        void* merge=base+build->map_end_guard.merge_task.rva;
        if(MH_CreateHook(merge,reinterpret_cast<void*>(&smt::merge_task_entry),
                         reinterpret_cast<void**>(&smt::original_merge_task))!=MH_OK || MH_QueueEnableHook(merge)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::combat_capture)) {
        // Diagnostic: the combat step's virtual call targets and data writes, logged while battles run.
        smt::CaptureWritable writable[8];
        const std::size_t ranges=smt::writable_sections(base,writable,8);
        const auto& c=build->combat_capture;
        if(!smt::configure_combat_capture(base,build->image_size,c.sites,c.site_count,writable,ranges,nullptr) ||
           !smt::start_combat_capture())
            return smt::system_error;
        void* step=base+c.step.rva;
        if(MH_CreateHook(step,reinterpret_cast<void*>(&smt::combat_step_entry),
                         reinterpret_cast<void**>(&smt::original_combat_step))!=MH_OK || MH_QueueEnableHook(step)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::modifier_scan)) {
        // Both modifier value lookups answer four ids per step; the paired one still calls the engine's map routine.
        const auto& s=build->modifier_scan;
        smt::configure_modifier_scan(base,s);
        void* general=base+s.general.rva;
        void* paired=base+s.paired.rva;
        if(MH_CreateHook(general,reinterpret_cast<void*>(&smt::general_lookup_entry),
                         reinterpret_cast<void**>(&smt::original_general_lookup))!=MH_OK || MH_QueueEnableHook(general)!=MH_OK ||
           MH_CreateHook(paired,reinterpret_cast<void*>(&smt::paired_lookup_entry),
                         reinterpret_cast<void**>(&smt::original_paired_lookup))!=MH_OK || MH_QueueEnableHook(paired)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::mimalloc_heap) {
        const auto& heap=build->mimalloc_heap;
        const struct { const smt::Routine* routine; void* entry; void** original; } heap_hooks[]={
            {&heap.malloc_base,reinterpret_cast<void*>(&smt::malloc_base_entry),reinterpret_cast<void**>(&smt::original_malloc_base)},
            {&heap.calloc_base,reinterpret_cast<void*>(&smt::calloc_base_entry),reinterpret_cast<void**>(&smt::original_calloc_base)},
            {&heap.realloc_base,reinterpret_cast<void*>(&smt::realloc_base_entry),reinterpret_cast<void**>(&smt::original_realloc_base)},
            {&heap.free_base,reinterpret_cast<void*>(&smt::free_base_entry),reinterpret_cast<void**>(&smt::original_free_base)},
            {&heap.msize_base,reinterpret_cast<void*>(&smt::msize_base_entry),reinterpret_cast<void**>(&smt::original_msize_base)}};
        for(const auto& hook:heap_hooks)
            if(MH_CreateHook(base+hook.routine->rva,hook.entry,hook.original)!=MH_OK || MH_QueueEnableHook(base+hook.routine->rva)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        smt::heap_activity.watch(0,base+heap.malloc_base.rva,heap_hooks[0].entry);
        smt::heap_activity.watch(1,base+heap.free_base.rva,heap_hooks[3].entry);
    }
    if(heap_guards) {
        const auto& heap=build->mimalloc_heap;
        // The engine's shared scripted trigger instances, built on several threads at load, under one lock.
        if(!smt::instance_lock_start([](const char* line) { smt::crash_note(line); })) return smt::system_error;
        const struct { const smt::Routine* routine; void* entry; void** original; } instance_hooks[]={
            {&heap.instance_build,reinterpret_cast<void*>(&smt::instance_build_entry),reinterpret_cast<void**>(&smt::original_instance_build)},
            {&heap.instance_release,reinterpret_cast<void*>(&smt::instance_release_entry),reinterpret_cast<void**>(&smt::original_instance_release)}};
        for(const auto& hook:instance_hooks)
            if(MH_CreateHook(base+hook.routine->rva,hook.entry,hook.original)!=MH_OK || MH_QueueEnableHook(base+hook.routine->rva)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        // The engine's deferred modifier links: the value's destructor records the values destroyed while links
        // name them, and the run before the link pass's loop clears those links. The run is written with the other runs.
        smt::modifier_links_start(base,heap);
        void* release=base+heap.value_release.rva;
        if(MH_CreateHook(release,reinterpret_cast<void*>(&smt::value_release_entry),
                         reinterpret_cast<void**>(&smt::original_value_release))!=MH_OK || MH_QueueEnableHook(release)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
        const smt::MidHookSpec link_spec=smt::modifier_links_pass_spec(base,heap);
        if(!smt::prepare_mid_hooks(&link_spec,1,&link_hook)) return SMT_FAILED(smt::hook_error);
    }
    {
        char line[200];
        smt::guard_installed_line(heap_guards,heap_guards,(config.features2&smt::bit(smt::Feature2::map_end_guard))!=0,
                                  line,sizeof line);
        smt::append_dll_log(line);
        if(!behaviour) {
            std::snprintf(line,sizeof line,"profile only: the measurement alone (features 0x%llx, second word 0x%llx); no "
                          "behaviour feature, race guard, game-epoch hook or code patch is installed",
                          static_cast<unsigned long long>(config.features),static_cast<unsigned long long>(config.features2));
            smt::append_dll_log(line);
        }
    }
    if(config.features&smt::mega_afford_cache) {
        void* afford=base+build->mega_afford_cache.can_afford.rva;
        void* search=base+build->mega_afford_cache.find_best.rva;
        smt::configure_mega_afford_cache();
        if(MH_CreateHook(afford,reinterpret_cast<void*>(&smt::mega_can_afford_entry),
                         reinterpret_cast<void**>(&smt::original_mega_can_afford))!=MH_OK ||
           MH_CreateHook(search,reinterpret_cast<void*>(&smt::mega_find_best_entry),
                         reinterpret_cast<void**>(&smt::original_mega_find_best))!=MH_OK ||
           MH_QueueEnableHook(afford)!=MH_OK || MH_QueueEnableHook(search)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::combat_skip_empty) {
        void* insert=base+build->combat_skip_empty.insert.rva;
        smt::configure_combat_skip_empty(reinterpret_cast<const std::int32_t*>(base+build->combat_skip_empty.count_rva),
                                         build->combat_skip_empty);
        // combat_map_lean answers from the lean path's record of the inserts (combat_map_lean.hpp).
        smt::set_combat_insert_lean((config.features2&smt::bit(smt::Feature2::combat_map_lean))!=0);
        if(MH_CreateHook(insert,reinterpret_cast<void*>(&smt::combat_insert_entry),
                         reinterpret_cast<void**>(&smt::original_combat_insert))!=MH_OK || MH_QueueEnableHook(insert)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    // The modifier hook serves research_cadence and research_split: the first holds AI empires on their off days, the
    // second hands back the values its pass computed ahead.
    if((config.features&smt::research_cadence) || splitting) {
        void* modifier=base+build->research_cadence.modifier.rva;
        smt::configure_research_cadence(base,build->weekly_ai,build->research_cadence,(config.features&smt::research_cadence)!=0,
                                        splitting?&smt::research_split_value:nullptr);
        if(MH_CreateHook(modifier,reinterpret_cast<void*>(&smt::research_modifier_entry),
                         reinterpret_cast<void**>(&smt::original_research_modifier))!=MH_OK || MH_QueueEnableHook(modifier)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(splitting) {
        void* daily=base+build->research_cadence.daily_update.rva;
        smt::start_parallel_pool();
        if(!smt::configure_safety_net(base,build->image_size)) return smt::system_error;
        smt::configure_research_split(base,build->weekly_ai,build->research_cadence,build->country_write_watch);
        if(MH_CreateHook(daily,reinterpret_cast<void*>(&smt::research_daily_entry),
                         reinterpret_cast<void**>(&smt::original_research_daily))!=MH_OK || MH_QueueEnableHook(daily)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    // The country pieces (A7 option 1): the split enablers' hooks, then one hook per switched-on piece. The
    // research piece shares research_split's hook on the research daily update when that is on.
    if(need_enablers) {
        const auto& enablers=build->split_enablers;
        smt::start_parallel_pool();
        if(!smt::configure_split_enablers(base,enablers) ||
           !smt::configure_country_pieces(base,build->weekly_ai,build->country_write_watch,enablers,pieces)) return smt::system_error;
        const struct { const smt::Routine* routine; void* detour; void** original; } enabler_hooks[]={
            {&enablers.build,reinterpret_cast<void*>(&smt::message_build_entry),reinterpret_cast<void**>(&smt::original_message_build)},
            {&enablers.post,reinterpret_cast<void*>(&smt::message_post_entry),reinterpret_cast<void**>(&smt::original_message_post)},
            {&enablers.post_or_destroy,reinterpret_cast<void*>(&smt::message_post_or_destroy_entry),
             reinterpret_cast<void**>(&smt::original_message_post_or_destroy)},
            {&enablers.generator,reinterpret_cast<void*>(&smt::random_generator_entry),reinterpret_cast<void**>(&smt::original_random_generator)},
            {&enablers.batch_generator,reinterpret_cast<void*>(&smt::random_batch_entry),reinterpret_cast<void**>(&smt::original_random_batch)},
            {&enablers.scoped_seed,reinterpret_cast<void*>(&smt::scoped_seed_entry),reinterpret_cast<void**>(&smt::original_scoped_seed)}};
        for(const auto& h:enabler_hooks)
            if(MH_CreateHook(base+h.routine->rva,h.detour,h.original)!=MH_OK || MH_QueueEnableHook(base+h.routine->rva)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        for(std::size_t i=0;i<enablers.piece_count;++i) {
            const smt::SplitPiece& piece=enablers.pieces[i];
            if(!(pieces&piece.feature2)) continue;
            void* routine=base+build->country_write_watch.candidates[piece.candidate].routine.rva;
            if(splitting && routine==base+build->research_cadence.daily_update.rva) {
                // research_split's hook (installed above) makes the call; its trampoline is the piece's original.
                *smt::piece_original_slot(i)=&research_piece_original;
                smt::share_research_daily_hook(i);
                continue;
            }
            if(MH_CreateHook(routine,smt::piece_entry_for(i),reinterpret_cast<void**>(smt::piece_original_slot(i)))!=MH_OK ||
               MH_QueueEnableHook(routine)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
    }
    // Ships monthly: the net (configured once, here or by research_split above), then the three per-fleet routines.
    if(ships) {
        if(!splitting && !smt::configure_safety_net(base,build->image_size)) return smt::system_error;
        smt::configure_ships_monthly(base,build->weekly_ai,build->country_write_watch,ships_layout);
        const struct { const smt::Routine* routine; void* detour; void** original; } fleet_hooks[]={
            {&ships_layout.fleet_update,reinterpret_cast<void*>(&smt::fleet_update_entry),reinterpret_cast<void**>(&smt::original_fleet_update)},
            {&ships_layout.navy,reinterpret_cast<void*>(&smt::fleet_navy_entry),reinterpret_cast<void**>(&smt::original_fleet_navy)},
            {&ships_layout.growth,reinterpret_cast<void*>(&smt::fleet_growth_entry),reinterpret_cast<void**>(&smt::original_fleet_growth)}};
        for(const auto& h:fleet_hooks)
            if(MH_CreateHook(base+h.routine->rva,h.detour,h.original)!=MH_OK || MH_QueueEnableHook(base+h.routine->rva)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
    }
    if(trace_enabled)for(std::size_t i=1;i<trace_count;++i)if(i!=range_trace)
        if(MH_QueueEnableHook(base+build->trace_targets[i].rva)!=MH_OK)return SMT_FAILED(smt::hook_error);
    if(trace_enabled && MH_QueueEnableHook(base+build->trace_targets[range_trace].rva)!=MH_OK)return SMT_FAILED(smt::hook_error);
    if(config.features&smt::render_cap) {
        void* frame=base+build->render_cap.render_frame.rva;
        void* tick=base+build->render_cap.micro_update.rva;
        smt::configure_render_cap(build->render_cap);
        if(MH_CreateHook(frame,reinterpret_cast<void*>(&smt::render_frame_entry),reinterpret_cast<void**>(&smt::original_render_frame))!=MH_OK ||
           MH_CreateHook(tick,reinterpret_cast<void*>(&smt::micro_update_entry),reinterpret_cast<void**>(&smt::original_micro_update))!=MH_OK ||
           MH_QueueEnableHook(frame)!=MH_OK || MH_QueueEnableHook(tick)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::fleet_power_cache) {
        void* power=base+build->fleet_power_cache.power.rva;
        smt::configure_fleet_power_cache(base,build->weekly_ai,build->fleet_power_cache);
        if(MH_CreateHook(power,reinterpret_cast<void*>(&smt::calc_military_power_entry),
                         reinterpret_cast<void**>(&smt::original_calc_military_power))!=MH_OK || MH_QueueEnableHook(power)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::fleet_upgrade_cache) {
        void* afford=base+build->fleet_upgrade_cache.afford.rva;
        smt::configure_fleet_upgrade_cache(base,build->weekly_ai,build->fleet_upgrade_cache);
        if(MH_CreateHook(afford,reinterpret_cast<void*>(&smt::can_afford_upgrade_entry),
                         reinterpret_cast<void**>(&smt::original_can_afford_upgrade))!=MH_OK || MH_QueueEnableHook(afford)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::cursor_path_cache) {
        void* can_move=base+build->cursor_path_cache.can_move.rva;
        smt::configure_cursor_path_cache(base,build->weekly_ai,build->cursor_path_cache);
        if(MH_CreateHook(can_move,reinterpret_cast<void*>(&smt::calc_can_move_to_entry),
                         reinterpret_cast<void**>(&smt::original_calc_can_move_to))!=MH_OK || MH_QueueEnableHook(can_move)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&ai_mid_features) {
        smt::configure_ai_mid_fixes(base,build->weekly_ai,build->ai_mid_fixes);
        if(config.features&smt::ai_construction_ships) {
            void* station=base+build->ai_mid_fixes.build_station.rva;
            if(MH_CreateHook(station,reinterpret_cast<void*>(&smt::build_station_entry),
                             reinterpret_cast<void**>(&smt::original_build_station))!=MH_OK || MH_QueueEnableHook(station)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
        if(config.features&smt::ai_war_plan_check) {
            void* score=base+build->ai_mid_fixes.war_score.rva;
            if(MH_CreateHook(score,reinterpret_cast<void*>(&smt::war_score_entry),
                             reinterpret_cast<void**>(&smt::original_war_score))!=MH_OK || MH_QueueEnableHook(score)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
        smt::MidHookSpec specs[6];
        ai_mid_count=smt::ai_mid_fix_specs(base,build->ai_mid_fixes,config.features&ai_mid_features,specs);
        if(!smt::prepare_mid_hooks(specs,ai_mid_count,ai_mid_hooks)) return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::ai_threat_day_cache)) {
        smt::configure_threat_cache(base,build->weekly_ai,build->ai_threat_day_cache);
        void* threat=base+build->ai_threat_day_cache.threat.rva;
        if(MH_CreateHook(threat,reinterpret_cast<void*>(&smt::threat_sum_entry),
                         reinterpret_cast<void**>(&smt::original_threat_sum))!=MH_OK || MH_QueueEnableHook(threat)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features2&smt::bit(smt::Feature2::pulse_spread)) {
        smt::configure_pulse_spread(base,build->weekly_ai,build->pulse_spread);
        void* runner=base+build->pulse_spread.runner.rva;
        void* daily=base+build->pulse_spread.daily_callee.rva;
        if(MH_CreateHook(runner,reinterpret_cast<void*>(&smt::on_action_runner_entry),
                         reinterpret_cast<void**>(&smt::original_on_action_runner))!=MH_OK || MH_QueueEnableHook(runner)!=MH_OK ||
           MH_CreateHook(daily,reinterpret_cast<void*>(&smt::pulse_daily_callee_entry),
                         reinterpret_cast<void**>(&smt::original_pulse_daily_callee))!=MH_OK || MH_QueueEnableHook(daily)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&ai_plan_features) {
        smt::configure_ai_build_plan(base,build->ai_build_plan);
        if(config.features&smt::ai_build_plan_keep) {
            void* walk=base+build->ai_build_plan.walk.rva;
            if(MH_CreateHook(walk,reinterpret_cast<void*>(&smt::plan_walk_entry),
                             reinterpret_cast<void**>(&smt::original_plan_walk))!=MH_OK || MH_QueueEnableHook(walk)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
        smt::MidHookSpec specs[2];
        const std::size_t runs=smt::ai_build_plan_specs(base,build->ai_build_plan,config.features&ai_plan_features,specs);
        if(!smt::prepare_mid_hooks(specs,runs,ai_mid_hooks+ai_mid_count)) return SMT_FAILED(smt::hook_error);
        ai_mid_count+=runs;
    }
    if(config.features2&smt::bit(smt::Feature2::galaxy_offscreen_skip)) {
        const auto& galaxy=build->galaxy_offscreen;
        smt::configure_galaxy_offscreen(base,galaxy);
        void* prepare=base+galaxy.prepare.rva;
        if(MH_CreateHook(prepare,reinterpret_cast<void*>(&smt::galaxy_prepare_entry),
                         reinterpret_cast<void**>(&smt::original_galaxy_prepare))!=MH_OK || MH_QueueEnableHook(prepare)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
        // The update's run is written with the other runs, before the prepare's hook is enabled, and restored after it
        // is disabled: an entry the prepare skipped is never updated from a state it did not build.
        smt::MidHookSpec spec=smt::galaxy_offscreen_update_spec(base,galaxy);
        if(!smt::prepare_mid_hooks(&spec,1,ai_mid_hooks+ai_mid_count)) return SMT_FAILED(smt::hook_error);
        ai_mid_count+=1;
    }
    // The pool's wake tree (parallel_pool.hpp): set before any pass.
    if(config.features2&smt::bit(smt::Feature2::pool_wake_tree)) smt::set_parallel_wake_tree(true);
    // The lean offload passes (offload.hpp): set before any site's first pass; each site opts in per pass.
    if(config.features2&smt::bit(smt::Feature2::offload_lean)) smt::set_offload_lean(true);
    if(config.features2&smt::bit(smt::Feature2::strike_craft_speed)) {
        // The offload pilot: the worker pool, then the manager's and the update's runs, written with the other runs.
        smt::set_offload_log(&smt::append_dll_log);
        smt::start_offload(0);
        smt::configure_strike_craft_speed(base,build->strike_craft_speed);
        smt::MidHookSpec specs[smt::strike_craft_speed_runs];
        const std::size_t runs=smt::strike_craft_speed_specs(base,build->strike_craft_speed,specs);
        if(!smt::prepare_mid_hooks(specs,runs,ai_mid_hooks+ai_mid_count)) return SMT_FAILED(smt::hook_error);
        ai_mid_count+=runs;
    }
    if(config.features2&smt::bit(smt::Feature2::strike_craft_skip)) {
        // A second use of the speed's pass: the run at the manager's loop head, written with the other runs.
        if(!(config.features2&smt::bit(smt::Feature2::strike_craft_speed))) {
            smt::crash_note("strike_craft_skip: needs strike_craft_speed on");
            declined2|=smt::bit(smt::Feature2::strike_craft_skip);
        } else {
            smt::configure_strike_craft_skip(base,build->image_size,build->strike_craft_skip);
            smt::MidHookSpec specs[smt::strike_craft_skip_runs];
            const std::size_t runs=smt::strike_craft_skip_specs(base,build->strike_craft_skip,specs);
            if(!smt::prepare_mid_hooks(specs,runs,ai_mid_hooks+ai_mid_count)) return SMT_FAILED(smt::hook_error);
            ai_mid_count+=runs;
        }
    }
    if(config.features2&smt::bit(smt::Feature2::ship_step_skip)) {
        // The worker pool, then the two runs in the micro update's per-ship loop, written with the other runs.
        smt::set_offload_log(&smt::append_dll_log);
        smt::start_offload(0);
        smt::configure_ship_step_skip(base,build->ship_step_skip);
        // The hangar refill rides on the walk and the serve run: a second pass, no run of its own.
        if(config.features2&smt::bit(smt::Feature2::hangar_refill)) smt::configure_hangar_refill(base,build->hangar_refill);
        // The micro prefetch's read-ahead in the ship loop rides on the serve run.
        if(config.features2&smt::bit(smt::Feature2::micro_prefetch)) smt::configure_ship_prefetch(smt::micro_prefetch_ship_counter());
        smt::MidHookSpec specs[smt::ship_step_skip_runs];
        const std::size_t runs=smt::ship_step_skip_specs(base,build->ship_step_skip,specs);
        if(!smt::prepare_mid_hooks(specs,runs,ai_mid_hooks+ai_mid_count)) return SMT_FAILED(smt::hook_error);
        ai_mid_count+=runs;
    }
    if((config.features2&smt::bit(smt::Feature2::hangar_refill)) && !(config.features2&smt::bit(smt::Feature2::ship_step_skip))) {
        smt::crash_note("hangar_refill: needs ship_step_skip on");
        declined2|=smt::bit(smt::Feature2::hangar_refill);
    }
    if(config.features2&smt::bit(smt::Feature2::aura_apply_skip)) {
        // The worker pool, then the two runs in the aura dispatcher's serial loop, written with the other runs.
        smt::set_offload_log(&smt::append_dll_log);
        smt::start_offload(0);
        smt::configure_aura_apply_skip(base,build->aura_apply_skip);
        smt::MidHookSpec specs[smt::aura_apply_skip_runs];
        const std::size_t runs=smt::aura_apply_skip_specs(base,build->aura_apply_skip,specs);
        if(!smt::prepare_mid_hooks(specs,runs,ai_mid_hooks+ai_mid_count)) return SMT_FAILED(smt::hook_error);
        ai_mid_count+=runs;
    }
    if(config.features2&smt::bit(smt::Feature2::tech_scan)) {
        // The worker pool, then the three runs in the research alternatives' scan, written with the other runs.
        smt::set_offload_log(&smt::append_dll_log);
        smt::start_offload(0);
        smt::configure_tech_scan(base,build->tech_scan);
        smt::MidHookSpec specs[smt::tech_scan_runs];
        const std::size_t runs=smt::tech_scan_specs(base,build->tech_scan,specs);
        if(!smt::prepare_mid_hooks(specs,runs,ai_mid_hooks+ai_mid_count)) return SMT_FAILED(smt::hook_error);
        ai_mid_count+=runs;
    }
    if(config.features2&smt::bit(smt::Feature2::planet_icon_resources)) {
        // The GUI's offload: the worker pool (started once for every offload), then the helper's and the resources
        // routine's runs, written with the other runs.
        smt::set_offload_log(&smt::append_dll_log);
        smt::start_offload(0);
        smt::configure_planet_icon_resources(base,build->planet_icon_resources);
        smt::MidHookSpec specs[smt::planet_icon_resources_runs];
        const std::size_t runs=smt::planet_icon_resources_specs(base,build->planet_icon_resources,specs);
        if(!smt::prepare_mid_hooks(specs,runs,ai_mid_hooks+ai_mid_count)) return SMT_FAILED(smt::hook_error);
        ai_mid_count+=runs;
    }
    if(config.features2&smt::bit(smt::Feature2::component_weights)) {
        // The ship designer's component weights on the worker pool (started once for every offload), then the
        // search's three runs, written with the other runs. The main thread is the process's first.
        smt::set_offload_log(&smt::append_dll_log);
        smt::start_offload(0);
        smt::configure_component_weights(base,build->component_weights);
        smt::MidHookSpec specs[smt::component_weights_runs];
        const std::size_t runs=smt::component_weights_specs(base,build->component_weights,specs);
        if(!smt::prepare_mid_hooks(specs,runs,ai_mid_hooks+ai_mid_count)) return SMT_FAILED(smt::hook_error);
        ai_mid_count+=runs;
    }
    if(config.features2&smt::bit(smt::Feature2::mega_scores)) {
        // The placement search's system scores on the worker pool (started once for every offload), then the
        // search's fork run, written with the other runs; its three calls are redirected with the others below.
        smt::set_offload_log(&smt::append_dll_log);
        smt::start_offload(0);
        smt::configure_mega_scores(base,build->mega_scores);
        smt::MidHookSpec specs[smt::mega_scores_runs];
        const std::size_t runs=smt::mega_scores_specs(base,build->mega_scores,specs);
        if(!smt::prepare_mid_hooks(specs,runs,ai_mid_hooks+ai_mid_count)) return SMT_FAILED(smt::hook_error);
        ai_mid_count+=runs;
    }
    if(config.features2&smt::bit(smt::Feature2::spam_guard)) {
        // The retry loops' control runs, registered with the spam guard configured above; written with the other runs.
        smt::MidHookSpec specs[smt::spam_loop_capacity];
        const std::size_t loops=smt::spam_loop_specs(base,build->spam_guard,specs);
        if(loops>smt::spam_loop_capacity || !smt::prepare_mid_hooks(specs,loops,ai_mid_hooks+ai_mid_count)) return SMT_FAILED(smt::hook_error);
        ai_mid_count+=loops;
    }
    if((config.features&(smt::ship_exp_idle|smt::ai_ship_regen_weekly)) || (config.features2&smt::bit(smt::Feature2::fleet_hibernate))) {
        smt::configure_ship_daily(base,build->weekly_ai,build->ship_daily,config.features);
        if((config.features2&smt::bit(smt::Feature2::fleet_hibernate))) {
            // Idle AI fleets sleep: task 101's update and the repair core on the serial update's call (fleet_hibernate.hpp).
            // Cold regions widen the repair core's gate through the logistics layout's proven system chain.
            const bool cold=(config.features2&smt::bit(smt::Feature2::lod_cold_regions)) && build->logistics_class_cache.class_routine.size;
            smt::configure_fleet_hibernate(base,build->weekly_ai,build->ship_daily,build->fleet_hibernate,
                                           cold?&build->logistics_class_cache:nullptr);
            void* update=base+build->fleet_hibernate.update.rva;
            void* repair=base+build->fleet_hibernate.repair.rva;
            if(MH_CreateHook(update,reinterpret_cast<void*>(&smt::sleep_update_entry),
                             reinterpret_cast<void**>(&smt::original_sleep_update))!=MH_OK || MH_QueueEnableHook(update)!=MH_OK ||
               MH_CreateHook(repair,reinterpret_cast<void*>(&smt::sleep_repair_entry),
                             reinterpret_cast<void**>(&smt::original_sleep_repair))!=MH_OK || MH_QueueEnableHook(repair)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
        if(config.features&smt::ship_exp_idle) {
            void* experience=base+build->ship_daily.experience.rva;
            if(MH_CreateHook(experience,reinterpret_cast<void*>(&smt::ship_experience_entry),
                             reinterpret_cast<void**>(&smt::original_ship_experience))!=MH_OK || MH_QueueEnableHook(experience)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
        if(config.features&smt::ai_ship_regen_weekly) {
            void* regen=base+build->ship_daily.regen.rva;
            if(MH_CreateHook(regen,reinterpret_cast<void*>(&smt::ship_regen_entry),
                             reinterpret_cast<void**>(&smt::original_ship_regen))!=MH_OK || MH_QueueEnableHook(regen)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
    }
    if(config.features&smt::logistics_class_cache) {
        const auto& logistics=build->logistics_class_cache;
        void* classify=base+logistics.class_routine.rva;
        void* driver=base+logistics.driver.rva;
        smt::configure_logistics_cache(base,build->weekly_ai,logistics);
        if(MH_CreateHook(classify,reinterpret_cast<void*>(&smt::logistics_class_entry),
                         reinterpret_cast<void**>(&smt::original_logistics_class))!=MH_OK ||
           MH_CreateHook(driver,reinterpret_cast<void*>(&smt_logistics_driver_entry),&smt_logistics_original_driver)!=MH_OK ||
           MH_QueueEnableHook(classify)!=MH_OK || MH_QueueEnableHook(driver)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if((config.features&(smt::path_day_cache|smt::cursor_eta_throttle)) || (config.features2&smt::bit(smt::Feature2::route_line_throttle))) {
        const auto& paths=build->path_cache;
        const bool day=(config.features&smt::path_day_cache)!=0;
        const bool keep=day && (config.features2&smt::bit(smt::Feature2::path_keep_days))!=0;
        const bool route=(config.features2&smt::bit(smt::Feature2::route_line_throttle))!=0;
        void* request=base+paths.request.rva;
        // False only when the thread marker has no inline TLS slot: then the day cache keeps the day, as without the bit.
        const bool keeping=smt::configure_path_cache(base,build->weekly_ai,paths,day,(config.features&smt::cursor_eta_throttle)!=0,nullptr,keep,route);
        if(MH_CreateHook(request,reinterpret_cast<void*>(&smt::path_request_entry),
                         reinterpret_cast<void**>(&smt::original_path_request))!=MH_OK || MH_QueueEnableHook(request)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
        // The epoch writers matter only to the day cache.
        if(day) {
            void* builder=base+paths.builder.rva;
            void* owner_changed=base+paths.owner_changed.rva;
            if(MH_CreateHook(builder,reinterpret_cast<void*>(&smt_path_builder_entry),&smt_path_original_builder)!=MH_OK ||
               MH_CreateHook(owner_changed,reinterpret_cast<void*>(&smt_path_owner_changed_entry),&smt_path_original_owner_changed)!=MH_OK ||
               MH_QueueEnableHook(builder)!=MH_OK || MH_QueueEnableHook(owner_changed)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
        // path_keep_days: the rebuilders move the table sequence, the storm writers and the load fixup the epoch, and
        // the live routines mark the computing thread.
        if(keep && keeping) {
            const smt::Routine* rebuilders[3]={&paths.rebuild_nodes,&paths.rebuild_systems,&paths.rebuild_relations};
            const smt::Routine* storms[3]={&paths.storm_add,&paths.storm_remove,&paths.load_fixup};
            for(int i=0;i<3;++i) {
                void* at=base+rebuilders[i]->rva;
                if(MH_CreateHook(at,reinterpret_cast<void*>(smt_path_rebuild_entries[i]),&smt_path_original_rebuild[i])!=MH_OK ||
                   MH_QueueEnableHook(at)!=MH_OK)
                    return SMT_FAILED(smt::hook_error);
                at=base+storms[i]->rva;
                if(MH_CreateHook(at,reinterpret_cast<void*>(smt_path_storm_entries[i]),&smt_path_original_storm[i])!=MH_OK ||
                   MH_QueueEnableHook(at)!=MH_OK)
                    return SMT_FAILED(smt::hook_error);
            }
            for(std::size_t i=0;i<paths.live_count;++i) {
                void* at=base+paths.live[i].rva;
                if(MH_CreateHook(at,reinterpret_cast<void*>(smt_path_live_entries[i]),&smt_path_original_live[i])!=MH_OK ||
                   MH_QueueEnableHook(at)!=MH_OK)
                    return SMT_FAILED(smt::hook_error);
            }
        }
    }
    if(config.features&smt::fleet_reinforce_throttle) {
        void* grid=base+build->fleet_reinforce_throttle.grid_update.rva;
        smt::configure_fleet_reinforce_throttle(base,build->fleet_reinforce_throttle);
        if(MH_CreateHook(grid,reinterpret_cast<void*>(&smt::grid_update_entry),
                         reinterpret_cast<void**>(&smt::original_grid_update))!=MH_OK || MH_QueueEnableHook(grid)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(watching) {
        // The log goes beside this DLL.
        wchar_t log_path[MAX_PATH];
        HMODULE self=nullptr;
        if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&SMT_Initialize),&self)) return smt::system_error;
        const DWORD length=GetModuleFileNameW(self,log_path,MAX_PATH);
        DWORD folder=length;
        while(folder && log_path[folder-1]!=L'\\' && log_path[folder-1]!=L'/') --folder;
        constexpr wchar_t log_name[]=L"stellaris_mt_a3.jsonl";
        if(!length || length>=MAX_PATH || folder+sizeof(log_name)/sizeof(wchar_t)>MAX_PATH) return smt::system_error;
        std::memcpy(log_path+folder,log_name,sizeof(log_name));
        const auto& watch=build->country_write_watch;
        if(!smt::configure_country_write_watch(base,build->image_size,build->weekly_ai,watch,config.write_watch,log_path))
            return smt::system_error;
        for(std::size_t i=0;i<watch.candidate_count;++i) {
            if(!(config.write_watch&(1u<<i))) continue;
            void* candidate=base+watch.candidates[i].routine.rva;
            if(MH_CreateHook(candidate,reinterpret_cast<void*>(smt::watch_candidate_entries[i]),
                             reinterpret_cast<void**>(&smt::original_watch_candidates[i]))!=MH_OK || MH_QueueEnableHook(candidate)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
        }
        if(watch_heap) {
            const auto& heap=build->mimalloc_heap;
            const struct { const smt::Routine* routine; void* entry; void** original; } allocation_hooks[]={
                {&heap.malloc_base,reinterpret_cast<void*>(&smt::watch_malloc_entry),reinterpret_cast<void**>(&smt::original_watch_malloc)},
                {&heap.calloc_base,reinterpret_cast<void*>(&smt::watch_calloc_entry),reinterpret_cast<void**>(&smt::original_watch_calloc)},
                {&heap.realloc_base,reinterpret_cast<void*>(&smt::watch_realloc_entry),reinterpret_cast<void**>(&smt::original_watch_realloc)},
                {&heap.free_base,reinterpret_cast<void*>(&smt::watch_free_entry),reinterpret_cast<void**>(&smt::original_watch_free)}};
            for(const auto& hook:allocation_hooks)
                if(MH_CreateHook(base+hook.routine->rva,hook.entry,hook.original)!=MH_OK || MH_QueueEnableHook(base+hook.routine->rva)!=MH_OK)
                    return SMT_FAILED(smt::hook_error);
        }
    }
    if(config.features&smt::save_fast_writer) {
        const auto& writer=build->save_writer;
        smt::configure_save_writer(base,writer);
        const struct { std::uintptr_t rva; void* entry; void** original; } hooks[]={
            {writer.write_data.rva,reinterpret_cast<void*>(&smt::write_data_entry),reinterpret_cast<void**>(&smt::original_write_data)},
            {writer.write_token.rva,reinterpret_cast<void*>(&smt::write_token_entry),reinterpret_cast<void**>(&smt::original_write_token)},
            {writer.write_indent.rva,reinterpret_cast<void*>(&smt::write_indent_entry),reinterpret_cast<void**>(&smt::original_write_indent)},
            {writer.write_key.rva,reinterpret_cast<void*>(&smt::write_key_entry),reinterpret_cast<void**>(&smt::original_write_key)},
            {writer.write_string.rva,reinterpret_cast<void*>(&smt::write_string_entry),reinterpret_cast<void**>(&smt::original_write_string)}};
        for(const auto& hook:hooks)
            if(MH_CreateHook(base+hook.rva,hook.entry,hook.original)!=MH_OK || MH_QueueEnableHook(base+hook.rva)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
    }
    if(epoch_hooks) {
        const struct { std::uintptr_t rva; void* entry; void* volatile* original; } epoch[]={
            {build->game_epoch.load_key.rva,reinterpret_cast<void*>(&smt::smt_game_load_key_entry),&smt::smt_game_original_load_key},
            {build->game_epoch.new_game.rva,reinterpret_cast<void*>(&smt::smt_game_new_game_entry),&smt::smt_game_original_new_game}};
        for(const auto& hook:epoch)
            if(MH_CreateHook(base+hook.rva,hook.entry,const_cast<void**>(hook.original))!=MH_OK || MH_QueueEnableHook(base+hook.rva)!=MH_OK)
                return SMT_FAILED(smt::hook_error);
    }
    if(save_splitting || save_watching) {
        // The split's parallel list, beside this DLL (save_split.hpp).
        wchar_t list_path[MAX_PATH];
        HMODULE self=nullptr;
        if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&SMT_Initialize),&self)) return smt::system_error;
        const DWORD length=GetModuleFileNameW(self,list_path,MAX_PATH);
        DWORD folder=length;
        while(folder && list_path[folder-1]!=L'\\' && list_path[folder-1]!=L'/') --folder;
        if(!length || length>=MAX_PATH || folder+sizeof(smt::save_parallel_list_name)/sizeof(wchar_t)>MAX_PATH) return smt::system_error;
        std::memcpy(list_path+folder,smt::save_parallel_list_name,sizeof(smt::save_parallel_list_name));
        if(!smt::configure_save_sections(base,*build,save_splitting?smt::SaveSectionsMode::split:smt::SaveSectionsMode::watch,list_path))
            return SMT_FAILED(smt::hook_error);
        if(save_watching) smt::configure_save_watch(build->save_sections.sections,build->save_sections.section_count);
        if(save_splitting) smt::start_parallel_pool();
        void* writer=base+build->save_sections.writer.rva;
        if(MH_CreateHook(writer,reinterpret_cast<void*>(&smt::gamestate_writer_entry),
                         reinterpret_cast<void**>(&smt::original_gamestate_writer))!=MH_OK || MH_QueueEnableHook(writer)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::modifier_cascade_gate) {
        void* cascade=base+build->modifier_cascade_gate.cascade.rva;
        smt::configure_cascade_gate(base,*build);
        if(MH_CreateHook(cascade,reinterpret_cast<void*>(&smt::invalidate_children_entry),
                         reinterpret_cast<void**>(&smt::original_invalidate_children))!=MH_OK || MH_QueueEnableHook(cascade)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    // Declines (counted in `declined` and `declined2`): the war fronts with no weekly gate on, the modifier coalescing
    // without its gate, and below the exact square root on a processor without SSE4.1.
    if((config.features2&smt::bit(smt::Feature2::war_front_cadence)) && !war_front)
        declined2|=smt::bit(smt::Feature2::war_front_cadence);
    // C4 lives inside the gate's hook: without the gate, or without readable site offsets, it stays off.
    if((config.features&smt::modifier_coalesce) &&
       (!(config.features&smt::modifier_cascade_gate) || !smt::configure_modifier_coalesce(base,*build)))
        declined|=smt::modifier_coalesce;
    if(ai_update_window) {
        void* update=base+build->ai_weight_cache.country_update.rva;
        smt::configure_ai_weight_cache(base,build->ai_weight_cache);
        if(MH_CreateHook(update,reinterpret_cast<void*>(&smt::country_ai_update_entry),
                         reinterpret_cast<void**>(&smt::original_country_ai_update))!=MH_OK || MH_QueueEnableHook(update)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::ai_weight_cache) {
        void* factor=base+build->ai_weight_cache.weight_factor.rva;
        if(MH_CreateHook(factor,reinterpret_cast<void*>(&smt::weight_factor_entry),
                         reinterpret_cast<void**>(&smt::original_weight_factor))!=MH_OK || MH_QueueEnableHook(factor)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::rule_cache) {
        void* rule=base+build->ai_update_caches.game_rule.rva;
        if(MH_CreateHook(rule,reinterpret_cast<void*>(&smt::game_rule_entry),
                         reinterpret_cast<void**>(&smt::original_game_rule))!=MH_OK || MH_QueueEnableHook(rule)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(scripted_triggers) {
        void* evaluate=base+build->scripted_trigger_cache.evaluate.rva;
        if(MH_CreateHook(evaluate,reinterpret_cast<void*>(&smt::scripted_trigger_entry),
                         reinterpret_cast<void**>(&smt::original_scripted_trigger))!=MH_OK || MH_QueueEnableHook(evaluate)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::flag_simd) smt::configure_flag_scan(build->flag_scan);
    if(config.features&smt::flag_simd) {
        void* evaluate=base+build->flag_scan.has_flag.rva;
        if(MH_CreateHook(evaluate,reinterpret_cast<void*>(&smt::has_flag_entry),
                         reinterpret_cast<void**>(&smt::original_has_flag))!=MH_OK || MH_QueueEnableHook(evaluate)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    // The colony batch's node rebuild hook.
    if(config.features&smt::colony_monthly_batch) {
        void* rebuild=base+build->colony_monthly_batch.rebuild.rva;
        if(MH_CreateHook(rebuild,reinterpret_cast<void*>(&smt::node_rebuild_entry),
                         reinterpret_cast<void**>(&smt::original_node_rebuild))!=MH_OK || MH_QueueEnableHook(rebuild)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::colony_monthly_batch) {
        const auto& colony=build->colony_monthly_batch;
        void* pass=base+colony.monthly_pass.rva;
        void* cached=base+colony.cached_values.rva;
        void* flush=base+colony.flush.rva;
        smt::configure_colony_batch(base,colony);
        if(MH_CreateHook(pass,reinterpret_cast<void*>(&smt::colony_monthly_pass_entry),
                         reinterpret_cast<void**>(&smt::original_colony_monthly_pass))!=MH_OK ||
           MH_CreateHook(cached,reinterpret_cast<void*>(&smt::colony_cached_values_entry),
                         reinterpret_cast<void**>(&smt::original_colony_cached_values))!=MH_OK ||
           MH_QueueEnableHook(pass)!=MH_OK || MH_QueueEnableHook(cached)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
        // The task trace observes the flush too, and one routine takes one hook. With the trace on, its observer runs
        // the batch's entry, which runs the engine's flush.
        constexpr std::size_t flush_trace=6;
        if(trace_enabled && flush==base+build->trace_targets[flush_trace].rva) {
            smt::original_modifier_flush=original_traced[flush_trace];
            original_traced[flush_trace]=&smt::modifier_flush_entry;
        } else if(MH_CreateHook(flush,reinterpret_cast<void*>(&smt::modifier_flush_entry),
                                reinterpret_cast<void**>(&smt::original_modifier_flush))!=MH_OK || MH_QueueEnableHook(flush)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    if(config.features&smt::save_fast_format) {
        void* text=base+build->save_format.sprintf_thunk.rva;
        void* bounded=base+build->save_format.snprintf_thunk.rva;
        // Compares each fast format with the engine's own runtime; a format that differs stays the runtime's.
        smt::configure_save_format(base,build->save_format);
        if(MH_CreateHook(text,reinterpret_cast<void*>(&smt::sprintf_entry),nullptr)!=MH_OK ||
           MH_CreateHook(bounded,reinterpret_cast<void*>(&smt::snprintf_entry),nullptr)!=MH_OK ||
           MH_QueueEnableHook(text)!=MH_OK || MH_QueueEnableHook(bounded)!=MH_OK)
            return SMT_FAILED(smt::hook_error);
    }
    // The tooltip cache's relays go near Update first; nothing in the engine changes until they are written below.
    if(config.features&smt::tooltip_cache) {
        const auto& tooltip=build->tooltip_cache;
        smt::configure_tooltip_cache(base,build->weekly_ai,tooltip);
        if(!smt::prepare_tooltip_redirects(base+tooltip.handler_site,base+tooltip.idler_site,tooltip,call_redirects))
            return SMT_FAILED(smt::hook_error);
        call_redirect_count=2;
    }
    // Written with every other thread suspended and outside the patched bytes; nothing is hooked yet if this fails.
    if((config.features&patch_features) && !smt::apply_code_patches(base,*build,config.features&patch_features))
        return SMT_FAILED(smt::hook_error);
    // The fleet prefetch's relays: two direct calls redirected, written with the tooltip cache's.
    if(config.features2&smt::bit(smt::Feature2::fleet_prefetch)) {
        smt::configure_fleet_prefetch(base,build->fleet_prefetch);
        smt::CallRedirect made[smt::fleet_prefetch_sites];
        const std::size_t sites=smt::prepare_fleet_prefetch(base,build->fleet_prefetch,made);
        if(!sites) return SMT_FAILED(smt::hook_error);
        for(std::size_t i=0;i<sites;++i) call_redirects[call_redirect_count++]=made[i];
    }
    // The micro prefetch's relays: two direct calls in the micro update, written with the others.
    if(config.features2&smt::bit(smt::Feature2::micro_prefetch)) {
        smt::configure_micro_prefetch(base,build->micro_prefetch);
        smt::CallRedirect made[smt::micro_prefetch_sites];
        const std::size_t sites=smt::prepare_micro_prefetch(base,build->micro_prefetch,made);
        if(!sites) return SMT_FAILED(smt::hook_error);
        for(std::size_t i=0;i<sites;++i) call_redirects[call_redirect_count++]=made[i];
    }
    // The megastructure placement scores' three calls in the scoring routine, written with the others.
    if(config.features2&smt::bit(smt::Feature2::mega_scores)) {
        smt::CallRedirect made[smt::mega_scores_sites];
        const std::size_t sites=smt::prepare_mega_scores(base,build->mega_scores,made);
        if(!sites) return SMT_FAILED(smt::hook_error);
        for(std::size_t i=0;i<sites;++i) call_redirects[call_redirect_count++]=made[i];
    }
    // The combat map's two redirected calls in the micro update's fifth loop, written with the others. It needs
    // combat_skip_empty, whose hook keeps the record of the inserts it answers from.
    if((config.features2&smt::bit(smt::Feature2::combat_map_lean)) && !(config.features&smt::combat_skip_empty)) {
        smt::crash_note("combat_map_lean: needs combat_skip_empty on");
        declined2|=smt::bit(smt::Feature2::combat_map_lean);
    } else if(config.features2&smt::bit(smt::Feature2::combat_map_lean)) {
        smt::set_combat_map_lean_sink(&smt::append_dll_log);
        smt::configure_combat_map_lean(base,build->combat_map_lean);
        // With the fifth loop's read-ahead on, the shared lookup site goes through its relay, which jumps to this
        // feature's lookup: one write, its target fixed here from both settings (fleet_loop5_prefetch.hpp).
        const bool loop5=(config.features2&smt::bit(smt::Feature2::fleet_loop5_prefetch))!=0;
        if(loop5) smt::configure_fleet_loop5_prefetch(base,build->fleet_loop5_prefetch,
                                                      reinterpret_cast<const void*>(&smt_combat_map_lookup));
        smt::CallRedirect made[smt::combat_map_lean_sites];
        const std::size_t sites=smt::prepare_combat_map_lean(base,build->combat_map_lean,made,
                                                             loop5?smt::fleet_loop5_prefetch_relay_address():nullptr);
        if(!sites) return SMT_FAILED(smt::hook_error);
        for(std::size_t i=0;i<sites;++i) call_redirects[call_redirect_count++]=made[i];
    }
    // The fifth loop's read-ahead alone (combat_map_lean off): the shared site to its relay, which jumps to the engine's
    // lookup. With combat_map_lean on, its own preparation above wrote the site through the relay.
    if((config.features2&smt::bit(smt::Feature2::fleet_loop5_prefetch)) &&
       !(config.features2&smt::bit(smt::Feature2::combat_map_lean))) {
        smt::configure_fleet_loop5_prefetch(base,build->fleet_loop5_prefetch);
        smt::CallRedirect made[smt::fleet_loop5_prefetch_sites];
        const std::size_t sites=smt::prepare_fleet_loop5_prefetch(base,build->fleet_loop5_prefetch,made);
        if(!sites) return SMT_FAILED(smt::hook_error);
        for(std::size_t i=0;i<sites;++i) call_redirects[call_redirect_count++]=made[i];
    }
    // The daily ship prefetch's relay: the day's ship loop's call, written with the others.
    if(config.features2&smt::bit(smt::Feature2::daily_ship_prefetch)) {
        smt::configure_daily_ship_prefetch(base,build->daily_ship_prefetch,build->ship_daily,build->weekly_ai,
                                           build->fleet_hibernate.fleet_flags);
        smt::CallRedirect made[smt::daily_ship_prefetch_sites];
        const std::size_t sites=smt::prepare_daily_ship_prefetch(base,build->daily_ship_prefetch,made);
        if(!sites) return SMT_FAILED(smt::hook_error);
        for(std::size_t i=0;i<sites;++i) call_redirects[call_redirect_count++]=made[i];
    }
    // The strike craft prefetch's relay: the strike craft pass's per-item call, written with the others.
    if(config.features2&smt::bit(smt::Feature2::strike_craft_prefetch)) {
        smt::configure_strike_craft_prefetch(base,build->strike_craft_prefetch);
        smt::CallRedirect made[smt::strike_craft_prefetch_sites];
        const std::size_t sites=smt::prepare_strike_craft_prefetch(base,build->strike_craft_prefetch,made);
        if(!sites) return SMT_FAILED(smt::hook_error);
        for(std::size_t i=0;i<sites;++i) call_redirects[call_redirect_count++]=made[i];
    }
    if(call_redirect_count) {
        if(!smt::apply_call_redirects(call_redirects,call_redirect_count)) {
            if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
            return SMT_FAILED(smt::hook_error);
        }
        calls_redirected=true;
    }
    if(ai_mid_count) {
        if(!smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count)) {
            if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
            if(calls_redirected) calls_redirected=!smt::apply_call_redirects(call_redirects,call_redirect_count,true);
            return SMT_FAILED(smt::hook_error);
        }
        ai_mid_written=true;
    }
    if(heap_guards) {
        if(!smt::apply_mid_hooks(&link_hook,1)) {
            if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
            if(calls_redirected) calls_redirected=!smt::apply_call_redirects(call_redirects,call_redirect_count,true);
            if(ai_mid_written) ai_mid_written=!smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count,true);
            return SMT_FAILED(smt::hook_error);
        }
        link_written=true;
    }
    numeric_count=smt::numeric_fix_patches(base,build->numeric_fixes,config.features2,numeric_patches);
    if(numeric_count) {
        if(!smt::apply_live_patches(numeric_patches,numeric_count)) {
            if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
            if(calls_redirected) calls_redirected=!smt::apply_call_redirects(call_redirects,call_redirect_count,true);
            if(ai_mid_written) ai_mid_written=!smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count,true);
            if(link_written) link_written=!smt::apply_mid_hooks(&link_hook,1,true);
            return SMT_FAILED(smt::hook_error);
        }
        numeric_written=true;
    }
    if((config.features2&smt::bit(smt::Feature2::isqrt_exact)) && !smt::isqrt_cpu_supported())
        declined2|=smt::bit(smt::Feature2::isqrt_exact);
    if((config.features2&~declined2)&smt::bit(smt::Feature2::isqrt_exact)) {
        isqrt_count=smt::prepare_isqrt_patches(base,build->isqrt_exact,isqrt_patches,smt::isqrt_site_capacity);
        if(!isqrt_count || !smt::apply_live_patches(isqrt_patches,isqrt_count)) {
            if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
            if(calls_redirected) calls_redirected=!smt::apply_call_redirects(call_redirects,call_redirect_count,true);
            if(ai_mid_written) ai_mid_written=!smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count,true);
            if(link_written) link_written=!smt::apply_mid_hooks(&link_hook,1,true);
            if(numeric_written) numeric_written=!smt::apply_live_patches(numeric_patches,numeric_count,true);
            return SMT_FAILED(smt::hook_error);
        }
        isqrt_written=true;
    }
    if(config.features2&smt::bit(smt::Feature2::strike_angle_wrap)) {
        // The closed form over the strike craft pass's two wrap loops, written like the square root's jumps.
        if(!smt::prepare_strike_angle_wrap(base,build->strike_angle_wrap,angle_patch) ||
           !smt::apply_live_patches(&angle_patch,1)) {
            if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
            if(calls_redirected) calls_redirected=!smt::apply_call_redirects(call_redirects,call_redirect_count,true);
            if(ai_mid_written) ai_mid_written=!smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count,true);
            if(link_written) link_written=!smt::apply_mid_hooks(&link_hook,1,true);
            if(numeric_written) numeric_written=!smt::apply_live_patches(numeric_patches,numeric_count,true);
            if(isqrt_written) isqrt_written=!smt::apply_live_patches(isqrt_patches,isqrt_count,true);
            return SMT_FAILED(smt::hook_error);
        }
        angle_written=true;
    }
    if(config.features2&smt::bit(smt::Feature2::fixed_sine)) {
        // The sine series' body with constant divisions, written like the square root's jumps.
        if(!smt::prepare_fixed_sine(base,build->fixed_sine,sine_patch) ||
           !smt::apply_live_patches(&sine_patch,1)) {
            if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
            if(calls_redirected) calls_redirected=!smt::apply_call_redirects(call_redirects,call_redirect_count,true);
            if(ai_mid_written) ai_mid_written=!smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count,true);
            if(link_written) link_written=!smt::apply_mid_hooks(&link_hook,1,true);
            if(numeric_written) numeric_written=!smt::apply_live_patches(numeric_patches,numeric_count,true);
            if(isqrt_written) isqrt_written=!smt::apply_live_patches(isqrt_patches,isqrt_count,true);
            if(angle_written) angle_written=!smt::apply_live_patches(&angle_patch,1,true);
            return SMT_FAILED(smt::hook_error);
        }
        sine_written=true;
    }
    if(config.features2&smt::bit(smt::Feature2::modifier_mark_once)) {
        // The definitions' mark stored only when clear, written like the square root's jumps.
        mark_count=smt::prepare_modifier_mark(base,build->modifier_mark_once,mark_patches,smt::modifier_mark_capacity);
        if(!mark_count || !smt::apply_live_patches(mark_patches,mark_count)) {
            if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
            if(calls_redirected) calls_redirected=!smt::apply_call_redirects(call_redirects,call_redirect_count,true);
            if(ai_mid_written) ai_mid_written=!smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count,true);
            if(link_written) link_written=!smt::apply_mid_hooks(&link_hook,1,true);
            if(numeric_written) numeric_written=!smt::apply_live_patches(numeric_patches,numeric_count,true);
            if(isqrt_written) isqrt_written=!smt::apply_live_patches(isqrt_patches,isqrt_count,true);
            if(angle_written) angle_written=!smt::apply_live_patches(&angle_patch,1,true);
            if(sine_written) sine_written=!smt::apply_live_patches(&sine_patch,1,true);
            if(mark_written) mark_written=!smt::apply_live_patches(mark_patches,mark_count,true);
            return SMT_FAILED(smt::hook_error);
        }
        mark_written=true;
    }
    if(save_splitting || save_watching) {
        if(!smt::apply_save_sections()) {
            if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
            if(calls_redirected) calls_redirected=!smt::apply_call_redirects(call_redirects,call_redirect_count,true);
            if(ai_mid_written) ai_mid_written=!smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count,true);
            if(link_written) link_written=!smt::apply_mid_hooks(&link_hook,1,true);
            if(numeric_written) numeric_written=!smt::apply_live_patches(numeric_patches,numeric_count,true);
            if(isqrt_written) isqrt_written=!smt::apply_live_patches(isqrt_patches,isqrt_count,true);
            if(angle_written) angle_written=!smt::apply_live_patches(&angle_patch,1,true);
            if(sine_written) sine_written=!smt::apply_live_patches(&sine_patch,1,true);
            if(mark_written) mark_written=!smt::apply_live_patches(mark_patches,mark_count,true);
            return SMT_FAILED(smt::hook_error);
        }
        save_sections_written=true;
    }
    if(config.features2&smt::bit(smt::Feature2::phase_clock)) {
        // Last, so it sees the code every feature left: a span whose routine or call site a feature changed is left
        // out (and logged), never forced.
        clock_base=base;
        clock_weekly=&build->weekly_ai;
        smt::PhaseClockInstall clock{};
        if(!smt::install_phase_clock(base,build->phase_map,&clock_day,&clock_file,&smt::append_dll_log,clock)) {
            declined2|=smt::bit(smt::Feature2::phase_clock);
        } else if(!smt::apply_phase_clock_sites()) {
            smt::append_dll_log("phase_clock: its call sites could not be written");
            declined2|=smt::bit(smt::Feature2::phase_clock);
        } else {
            clock_sites_written=true;
        }
    }
    // All or nothing (docs/DIRECTION.md): a requested feature that declined turns the whole extension off here, before
    // any hook is enabled. The patches written above go back, the queued hooks are never applied, and the threads that
    // read ahead or sample stop. The loader then tells the player the extension is off.
    if(declined || declined2) {
        char names[900];
        name_features({declined,declined2},names,sizeof names);
        char line[1000];
        std::snprintf(line,sizeof line,"start-up: %s could not start, so the whole extension stays off",names);
        smt::append_dll_log(line);
        MH_QueueDisableHook(MH_ALL_HOOKS);
        if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
        if(calls_redirected) calls_redirected=!smt::apply_call_redirects(call_redirects,call_redirect_count,true);
        if(ai_mid_written) ai_mid_written=!smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count,true);
        if(link_written) link_written=!smt::apply_mid_hooks(&link_hook,1,true);
        if(numeric_written) numeric_written=!smt::apply_live_patches(numeric_patches,numeric_count,true);
        if(isqrt_written) isqrt_written=!smt::apply_live_patches(isqrt_patches,isqrt_count,true);
        if(angle_written) angle_written=!smt::apply_live_patches(&angle_patch,1,true);
        if(sine_written) sine_written=!smt::apply_live_patches(&sine_patch,1,true);
        if(mark_written) mark_written=!smt::apply_live_patches(mark_patches,mark_count,true);
        if(save_sections_written) save_sections_written=!smt::apply_save_sections(true);
        if(clock_sites_written) clock_sites_written=!smt::apply_phase_clock_sites(true);
        smt::stop_asset_read_ahead();
        smt::stop_script_sampler();
        InterlockedExchange(&initialization,0);
        return smt::incomplete_feature_set;
    }
    if(MH_ApplyQueued()!=MH_OK) {
        // Attempt to disable partial activation, retain every trampoline and the DLL.
        // Caller must treat this process as unqualified and restart it.
        MH_DisableHook(MH_ALL_HOOKS);
        if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
        if(calls_redirected) calls_redirected=!smt::apply_call_redirects(call_redirects,call_redirect_count,true);
        if(ai_mid_written) ai_mid_written=!smt::apply_mid_hooks(ai_mid_hooks,ai_mid_count,true);
        if(link_written) link_written=!smt::apply_mid_hooks(&link_hook,1,true);
        if(numeric_written) numeric_written=!smt::apply_live_patches(numeric_patches,numeric_count,true);
        if(isqrt_written) isqrt_written=!smt::apply_live_patches(isqrt_patches,isqrt_count,true);
        if(angle_written) angle_written=!smt::apply_live_patches(&angle_patch,1,true);
        if(sine_written) sine_written=!smt::apply_live_patches(&sine_patch,1,true);
        if(mark_written) mark_written=!smt::apply_live_patches(mark_patches,mark_count,true);
        if(save_sections_written) save_sections_written=!smt::apply_save_sections(true);
        if(clock_sites_written) clock_sites_written=!smt::apply_phase_clock_sites(true);
        return SMT_FAILED(smt::hook_error);
    }
    // Defines the game already read are tuned now; later reads are tuned by the reader hooks.
    if(config.features&smt::define_tuning) smt::tune_loaded_defines();
    InterlockedExchange64(&active_features,static_cast<LONG64>(config.features&~declined));
    InterlockedExchange64(&active_features2,static_cast<LONG64>(config.features2&~declined2));
    {
        // The activity summary's first line: which active features have a counter (feature_activity.hpp). Its 30-day
        // lines come from map_end_guard's merge task, so without that guard there are none, and the line says so.
        char line[700];
        smt::ActivitySummary::start_line({config.features&~declined,config.features2&~declined2},line,sizeof line);
        smt::append_dll_log(line);
        if(!(config.features2&~declined2&smt::bit(smt::Feature2::map_end_guard)))
            smt::append_dll_log("activity: no 30-day lines: they run on map_end_guard's merge task, which is off");
    }
    InterlockedExchange(&initialization,2);
    // Single-player for the rest of the process: a multiplayer session opened later turns every feature off. A build
    // without the guard keeps its old behaviour; the installer only accepts builds that have it.
    if(build->multiplayer.routine.size) {
        latch_base=base;
        latch_build=build;
        if(!smt::start_multiplayer_latch({&latch_read,&latch_shut_down,nullptr})) {
            shut_down_retried();
            return smt::system_error;
        }
    }
    return smt::ok;
}

// The engine's multiplayer flag now: 0 single-player, 1 multiplayer, 2 unknown (unsupported build or modified
// guard routine). For a loader that starts the DLL with the game; it does not need SMT_Initialize first.
extern "C" __declspec(dllexport) DWORD WINAPI SMT_MultiplayerState(void*) {
    // After initialization the verified guard answers with two loads; before it, verify the host first.
    if(const auto armed=smt::armed_multiplayer_state(); armed!=smt::MultiplayerState::unknown) return static_cast<DWORD>(armed);
    const smt::BuildAdapter* build=smt::supported_host();
    if(!build || !build->multiplayer.routine.size) return static_cast<DWORD>(smt::MultiplayerState::unknown);
    auto* base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    if(!expected_routine(base,build->multiplayer.routine)) return static_cast<DWORD>(smt::MultiplayerState::unknown);
    return static_cast<DWORD>(smt::read_multiplayer(base,build->multiplayer));
}

// The stable release's start, called by a loader built without a settings file: the feature set this game build's
// manifest fixes (BuildAdapter::stable_features), and no stellaris_mt.ini, so every section keeps its defaults. An
// unknown build starts nothing (unsupported_build); a build without a stable set starts nothing (unavailable_feature).
// Otherwise it is SMT_Initialize with that set, all or nothing.
extern "C" __declspec(dllexport) DWORD WINAPI SMT_InitializeStable(void*) {
    const smt::BuildAdapter* build=smt::supported_host();
    if(!build) return smt::unsupported_build;
    if(!build->stable_features && !build->stable_features2) return smt::unavailable_feature;
    smt::ignore_dll_settings();
    smt::StartConfig config;
    config.features=build->stable_features;
    config.features2=build->stable_features2;
    return SMT_Initialize(&config);
}

// For the start test only (tests/start_all_test.cpp): SMT_Initialize on `image`, a build's executable that the test
// mapped into its own memory (each section at its offset, relocated), with the test's settings, so every requested
// feature installs at once as it would in the game. It refuses inside a supported game, whose own executable is the
// only image a start may touch, and after any start. Each feature's lines and the report go to stellaris_mt.log
// beside this DLL, as in the game.
extern "C" __declspec(dllexport) DWORD WINAPI SMT_StartImageForTests(void* parameter) {
    if(!parameter) return smt::invalid_config;
    smt::TestStart request;
    std::memcpy(&request,parameter,sizeof request);
    if(request.magic!=smt::api_magic || request.size!=sizeof(smt::TestStart) || !request.image || !request.build_id ||
       !request.config) return smt::invalid_config;
    if(smt::supported_host()) return smt::invalid_config;   // a game's own executable: never a test image
    if(initialization!=0) return smt::already_initialized;
    const smt::BuildAdapter* build=smt::find_build_id(request.build_id);
    if(!build) return smt::unsupported_build;
    test_image=request.image;
    test_build=build;
    return SMT_Initialize(const_cast<smt::StartConfig*>(request.config));
}

// Turns every feature off, as a multiplayer session does: the loader's last resort when a start reports success but
// fewer features than it asked for. 1 when everything is off, 0 when nothing was started.
extern "C" __declspec(dllexport) DWORD WINAPI SMT_TurnOff(void*) {
    if(!latch_build) return 0;
    shut_down_retried();
    return InterlockedCompareExchange64(&active_features,0,0)==0 && InterlockedCompareExchange64(&active_features2,0,0)==0;
}

// The first-word features hooked in this process. A thread routine returns 32 bits, so the whole 64-bit word is written to
// `mask` (a std::uint64_t*, may be null) and the return value says only whether any feature is active.
extern "C" __declspec(dllexport) DWORD WINAPI SMT_ActiveFeatures(void* mask) {
    const auto active=static_cast<std::uint64_t>(InterlockedCompareExchange64(&active_features,0,0));
    if(mask) std::memcpy(mask,&active,sizeof(active));
    return active!=0;
}

// The same for the second mask word (Feature2): its active bits go to `mask` (a std::uint64_t*, may be null).
extern "C" __declspec(dllexport) DWORD WINAPI SMT_ActiveFeatures2(void* mask) {
    const auto active=static_cast<std::uint64_t>(InterlockedCompareExchange64(&active_features2,0,0));
    if(mask) std::memcpy(mask,&active,sizeof(active));
    return active!=0;
}

// The safety net's counts for the research split (Feature2::research_split; country_safety_net.hpp), for the profile:
// `counts` (an smt::SafetyNetStats*, may be null) gets the totals since start-up, and `served` (in the same struct's
// trailing std::uint64_t, see SafetyNetCounters) the values the modifier hook handed back. Returns whether the
// feature is active.
extern "C" __declspec(dllexport) DWORD WINAPI SMT_ResearchSplitCounts(void* counts) {
    struct SafetyNetCounters { smt::SafetyNetStats net; std::uint64_t served; };
    const SafetyNetCounters now{smt::research_split_counts(),smt::research_split_served()};
    if(counts) std::memcpy(counts,&now,sizeof(now));
    return (static_cast<std::uint64_t>(InterlockedCompareExchange64(&active_features2,0,0))&smt::bit(smt::Feature2::research_split))!=0;
}

// The country pieces' counts (Feature2::piece_*; country_pieces.hpp), for the profile: `counts` (an
// smt::PieceCounts[smt::split_piece_capacity] followed by one smt::SplitEnablerCounts, may be null), in the order of the
// build's SplitEnablersLayout::pieces. Returns whether any piece is active.
extern "C" __declspec(dllexport) DWORD WINAPI SMT_CountryPieceCounts(void* counts) {
    struct Counters { smt::PieceCounts pieces[smt::split_piece_capacity]; smt::SplitEnablerCounts enablers; } now{};
    for(std::size_t i=0;i<smt::split_piece_capacity;++i) now.pieces[i]=smt::country_piece_counts(i);
    now.enablers=smt::split_enabler_counts();
    if(counts) std::memcpy(counts,&now,sizeof(now));
    constexpr std::uint64_t piece_bits=smt::bit(smt::Feature2::piece_research)|smt::bit(smt::Feature2::piece_projects)|
                                       smt::bit(smt::Feature2::piece_diplomacy)|smt::bit(smt::Feature2::piece_detection);
    return (static_cast<std::uint64_t>(InterlockedCompareExchange64(&active_features2,0,0))&piece_bits)!=0;
}

// Ships monthly's counts (Feature2::ships_monthly; ships_monthly.hpp), for the profile: `counts` (an
// smt::ShipsMonthlyCounts*, may be null). Returns whether the feature is active.
extern "C" __declspec(dllexport) DWORD WINAPI SMT_ShipsMonthlyCounts(void* counts) {
    const smt::ShipsMonthlyCounts now=smt::ships_monthly_counts();
    if(counts) std::memcpy(counts,&now,sizeof(now));
    return (static_cast<std::uint64_t>(InterlockedCompareExchange64(&active_features2,0,0))&smt::bit(smt::Feature2::ships_monthly))!=0;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
