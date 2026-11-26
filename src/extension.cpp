#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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
#include <cstring>

static volatile LONG initialization=0;
static DWORD active_features=0;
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
static bool expected_targets(unsigned char* base,const smt::TraceTarget* targets,std::size_t count) noexcept {
    for(std::size_t i=0;i<count;++i)
        if(!smt::expected_code(base+targets[i].rva,targets[i].size,targets[i].sha256)) return false;
    return true;
}

extern "C" __declspec(dllexport) DWORD WINAPI SMT_Initialize(void* parameter) {
    if(!parameter) return smt::invalid_config;
    const auto config=*static_cast<const smt::StartConfig*>(parameter);
    if(config.magic!=smt::api_magic || config.size!=sizeof(config) || config.economic_maximum_chunk>1024 ||
       (!(config.features&smt::economic_batch) && config.economic_maximum_chunk) ||
       (config.features & ~smt::all_features)) return smt::invalid_config;
    if(InterlockedCompareExchange(&initialization,1,0)!=0) return smt::already_initialized;
    const smt::BuildAdapter* build=smt::supported_host();
    if(!build) { InterlockedExchange(&initialization,0); return smt::unsupported_build; }
    if(smt::unavailable_features(*build,config.features) ||
       ((config.features&smt::task_trace) && build->trace_target_count!=trace_count)) {
        InterlockedExchange(&initialization,0); return smt::unavailable_feature;
    }
    auto* base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    void* compare=base+build->byte_compare.rva;
    void* equality=base+build->string_equal.rva;
    void* economic=base+build->economic_batch.rva;
    void* context=base+build->task_context.rva;
    void* scratch=base+build->modifier_scratch.rva;
    void* resources=base+build->resource_scale.rva;
    // Validate all dependencies before touching any code, even in a one-feature run.
    if((build->byte_compare.size && !expected_routine(base,build->byte_compare)) ||
       (build->string_equal.size && !expected_routine(base,build->string_equal))) {
        InterlockedExchange(&initialization,0); return smt::modified_code;
    }
    if((config.features&(smt::economic_batch|smt::task_trace)) && !expected_routine(base,build->economic_batch)) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    if((config.features&smt::task_context) && !expected_routine(base,build->task_context)) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    if((config.features&smt::modifier_scratch) && !expected_routine(base,build->modifier_scratch)) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    // Code patches (Balthazar): every requested patch's routine must hold its reviewed bytes before anything is written.
    constexpr std::uint32_t patch_features=smt::fleet_parallel_grain|smt::combat_no_copy;
    if((config.features&patch_features) && !smt::code_patches_match(base,*build,config.features&patch_features)) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    if((config.features&smt::render_cap) && !smt::render_cap_routines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    if((config.features&smt::fleet_trace) && !smt::fleet_kernels_match(base,*build)) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    if((config.features&smt::define_tuning) && !smt::defines_match(base,*build)) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    // Weekly AI and weekly jobs share one predicate: the country update holds the field reads it relies on, the
    // is_at_war evaluator the war count. Weekly AI also checks the planner it hooks; weekly jobs the job pass it hooks,
    // the driver that pass calls, and the host resolver it re-implements.
    // Research cadence (Caspar) asks the same predicate, so it shares these checks and the binding below.
    constexpr std::uint32_t cadence_features=smt::weekly_ai|smt::weekly_jobs|smt::research_cadence;
    if((config.features&cadence_features) && (!build->multiplayer.routine.size ||
       !expected_routine(base,build->weekly_ai.country_update) || !expected_routine(base,build->weekly_ai.at_war_evaluator))) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    if((config.features&smt::weekly_ai) && !expected_routine(base,build->weekly_ai.planner)) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    if((config.features&smt::weekly_jobs) && (!expected_routine(base,build->weekly_jobs.daily_jobs) ||
       !expected_routine(base,build->weekly_jobs.job_driver) || !expected_routine(base,build->weekly_jobs.host_resolver))) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    // Research cadence: the modifier routine it hooks, and the two callers that tie a research status to its country.
    if((config.features&smt::research_cadence) && (!expected_routine(base,build->research_cadence.modifier) ||
       !expected_routine(base,build->research_cadence.gain) || !expected_routine(base,build->research_cadence.daily_update))) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    if((config.features&smt::resource_scale) && !expected_routine(base,build->resource_scale)) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    if((config.features&smt::task_trace) &&
       (!expected_targets(base,build->trace_targets,build->trace_target_count) ||
        !expected_targets(base,build->trace_dependencies,build->trace_dependency_count))) {
        InterlockedExchange(&initialization,0);return smt::modified_code;
    }
    // Single-player only. A build with the guard is checked first; a multiplayer session gets no hook at all.
    if(build->multiplayer.routine.size) {
        if(!expected_routine(base,build->multiplayer.routine)) { InterlockedExchange(&initialization,0); return smt::modified_code; }
        if(smt::read_multiplayer(base,build->multiplayer)!=smt::MultiplayerState::single_player) {
            InterlockedExchange(&initialization,0); return smt::multiplayer_session;
        }
        smt::arm_multiplayer_guard(base,build->multiplayer);
    }
    if(config.features==0) { InterlockedExchange(&initialization,0); return smt::ok; }
    HMODULE pinned;
    // The DLL stays resident until process exit. No unsafe hot-unload path.
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(&SMT_Initialize),&pinned)) return smt::system_error;
    trace_enabled=(config.features&smt::task_trace)!=0;
    economic_enabled=(config.features&smt::economic_batch)!=0;
    if(trace_enabled && !smt::initialize_trace(SMT_TraceData,config.features))return smt::system_error;
    // Fleet tracing shares the exported buffer; it initializes it when task tracing does not.
    if(!trace_enabled && (config.features&smt::fleet_trace) && !smt::initialize_trace(SMT_TraceData,config.features))
        return smt::system_error;
    if(MH_Initialize()!=MH_OK) return smt::hook_error;
    if((config.features&smt::fleet_trace) && !smt::queue_fleet_trace_hooks(base,*build,SMT_TraceData)) return smt::hook_error;
    if((config.features&smt::byte_compare) &&
       MH_CreateHook(compare,reinterpret_cast<void*>(&smt::compare_bytes),nullptr)!=MH_OK) return smt::hook_error;
    if((config.features&smt::string_equal) &&
       MH_CreateHook(equality,reinterpret_cast<void*>(&smt::equal_strings),nullptr)!=MH_OK) return smt::hook_error;
    if(config.features&(smt::economic_batch|smt::task_trace)) {
        smt::economic_policy={reinterpret_cast<smt::EconomicCompute>(base+build->economic_callback_rva),static_cast<std::int32_t>(config.economic_maximum_chunk)};
        // With tracing off, the existing economic optimization gets no timing
        // branch or observer frame in its hot entry path.
        auto entry=trace_enabled?&traced_economic_entry:&smt::economic_batch_entry;
        if(MH_CreateHook(economic,reinterpret_cast<void*>(entry),reinterpret_cast<void**>(&smt::original_economic))!=MH_OK)return smt::hook_error;
    }
    if(config.features&smt::task_context) smt::task_context_layout=build->task_context_layout;
    if((config.features&smt::task_context) &&
       MH_CreateHook(context,reinterpret_cast<void*>(&smt::task_context_entry),
                     reinterpret_cast<void**>(&smt::original_task_context))!=MH_OK)return smt::hook_error;
    if(config.features&smt::modifier_scratch) smt::modifier_scratch_layout=build->modifier_scratch_layout;
    if((config.features&smt::modifier_scratch) &&
       MH_CreateHook(scratch,reinterpret_cast<void*>(&smt::modifier_scratch_entry),
                     reinterpret_cast<void**>(&smt::original_modifier_scratch))!=MH_OK)return smt::hook_error;
    if((config.features&smt::resource_scale) &&
       MH_CreateHook(resources,reinterpret_cast<void*>(&smt::scale_resources),nullptr)!=MH_OK)return smt::hook_error;
    if(trace_enabled)for(std::size_t i=1;i<trace_count;++i)if(i!=range_trace) {
        if(MH_CreateHook(base+build->trace_targets[i].rva,reinterpret_cast<void*>(traced_entries[i]),
                         reinterpret_cast<void**>(&original_traced[i]))!=MH_OK)return smt::hook_error;
    }
    if(trace_enabled && MH_CreateHook(base+build->trace_targets[range_trace].rva,reinterpret_cast<void*>(&traced_modifier_range),
                                      reinterpret_cast<void**>(&original_modifier_range))!=MH_OK)return smt::hook_error;
    if((config.features&smt::byte_compare) && MH_QueueEnableHook(compare)!=MH_OK) return smt::hook_error;
    if((config.features&smt::string_equal) && MH_QueueEnableHook(equality)!=MH_OK) return smt::hook_error;
    if((config.features&(smt::economic_batch|smt::task_trace)) && MH_QueueEnableHook(economic)!=MH_OK) return smt::hook_error;
    if((config.features&smt::task_context) && MH_QueueEnableHook(context)!=MH_OK) return smt::hook_error;
    if((config.features&smt::modifier_scratch) && MH_QueueEnableHook(scratch)!=MH_OK)return smt::hook_error;
    if((config.features&smt::resource_scale) && MH_QueueEnableHook(resources)!=MH_OK)return smt::hook_error;
    void* define_readers[]={base+build->define_readers.int32.rva,base+build->define_readers.fixed64.rva};
    if(config.features&smt::define_tuning) {
        smt::configure_define_tuning(base,build->defines,build->define_count);
        if(MH_CreateHook(define_readers[0],reinterpret_cast<void*>(&smt::int32_reader_entry),
                         reinterpret_cast<void**>(&smt::original_int32_reader))!=MH_OK ||
           MH_CreateHook(define_readers[1],reinterpret_cast<void*>(&smt::fixed64_reader_entry),
                         reinterpret_cast<void**>(&smt::original_fixed64_reader))!=MH_OK ||
           MH_QueueEnableHook(define_readers[0])!=MH_OK || MH_QueueEnableHook(define_readers[1])!=MH_OK)
            return smt::hook_error;
    }
    if(config.features&cadence_features) smt::configure_weekly_ai(base,build->weekly_ai);
    if(config.features&smt::weekly_jobs) {
        void* pass=base+build->weekly_jobs.daily_jobs.rva;
        smt::configure_weekly_jobs(base,build->weekly_ai,build->weekly_jobs);
        if(MH_CreateHook(pass,reinterpret_cast<void*>(&smt::daily_jobs_entry),
                         reinterpret_cast<void**>(&smt::original_daily_jobs))!=MH_OK || MH_QueueEnableHook(pass)!=MH_OK)
            return smt::hook_error;
    }
    if(config.features&smt::weekly_ai) {
        void* planner=base+build->weekly_ai.planner.rva;
        if(MH_CreateHook(planner,reinterpret_cast<void*>(&smt::ai_planner_entry),
                         reinterpret_cast<void**>(&smt::original_ai_planner))!=MH_OK || MH_QueueEnableHook(planner)!=MH_OK)
            return smt::hook_error;
    }
    if(config.features&smt::research_cadence) {
        void* modifier=base+build->research_cadence.modifier.rva;
        smt::configure_research_cadence(base,build->weekly_ai,build->research_cadence);
        if(MH_CreateHook(modifier,reinterpret_cast<void*>(&smt::research_modifier_entry),
                         reinterpret_cast<void**>(&smt::original_research_modifier))!=MH_OK || MH_QueueEnableHook(modifier)!=MH_OK)
            return smt::hook_error;
    }
    if(trace_enabled)for(std::size_t i=1;i<trace_count;++i)if(i!=range_trace)
        if(MH_QueueEnableHook(base+build->trace_targets[i].rva)!=MH_OK)return smt::hook_error;
    if(trace_enabled && MH_QueueEnableHook(base+build->trace_targets[range_trace].rva)!=MH_OK)return smt::hook_error;
    if(config.features&smt::render_cap) {
        void* frame=base+build->render_cap.render_frame.rva;
        void* tick=base+build->render_cap.micro_update.rva;
        smt::configure_render_cap(build->render_cap);
        if(MH_CreateHook(frame,reinterpret_cast<void*>(&smt::render_frame_entry),reinterpret_cast<void**>(&smt::original_render_frame))!=MH_OK ||
           MH_CreateHook(tick,reinterpret_cast<void*>(&smt::micro_update_entry),reinterpret_cast<void**>(&smt::original_micro_update))!=MH_OK ||
           MH_QueueEnableHook(frame)!=MH_OK || MH_QueueEnableHook(tick)!=MH_OK)
            return smt::hook_error;
    }
    // Written with every other thread suspended and outside the patched bytes; nothing is hooked yet if this fails.
    if((config.features&patch_features) && !smt::apply_code_patches(base,*build,config.features&patch_features))
        return smt::hook_error;
    if(MH_ApplyQueued()!=MH_OK) {
        // Attempt to disable partial activation, retain every trampoline and the DLL.
        // Caller must treat this process as unqualified and restart it.
        MH_DisableHook(MH_ALL_HOOKS);
        if(config.features&patch_features) smt::apply_code_patches(base,*build,config.features&patch_features,true);
        return smt::hook_error;
    }
    // Defines the game already read are tuned now; later reads are tuned by the reader hooks.
    if(config.features&smt::define_tuning) smt::tune_loaded_defines();
    InterlockedExchange(reinterpret_cast<volatile LONG*>(&active_features),static_cast<LONG>(config.features));
    InterlockedExchange(&initialization,2);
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

extern "C" __declspec(dllexport) DWORD WINAPI SMT_ActiveFeatures(void*) {
    return static_cast<DWORD>(InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(&active_features),0,0));
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
