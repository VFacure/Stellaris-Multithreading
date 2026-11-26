// Build adapter table: exact-hash selection, per-build feature availability and internal consistency.
#include "build_adapter.hpp"
#include "adapters/build_adapters.generated.hpp"
#include "smt_api.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static void check(bool ok,const char* why){if(!ok){std::fprintf(stderr,"FAIL: %s\n",why);std::exit(1);}}

static bool build_has_patches(const smt::BuildAdapter& build) {
    return (build.features&(smt::fleet_parallel_grain|smt::combat_no_copy))!=0;
}

int main() {
    unsigned builds=0;
    for(const auto* build:smt::supported_builds) {
        ++builds;
        check(smt::find_build(build->executable_sha256)==build,"exact hash selects its own adapter");
        check(smt::find_build_id(build->id)==build,"build id selects its own adapter");
        check((build->features&~smt::all_features)==0,"adapter offers only known feature bits");
        check(smt::unavailable_features(*build,build->features)==0,"every offered feature is available");
        check(std::strlen(build->executable_sha256)==64 &&
              std::string(build->id).ends_with(std::string(build->executable_sha256,8)),"build id carries the hash prefix");
        // A routine is present exactly when a qualified feature needs it.
        const bool compare=build->features&(smt::byte_compare|smt::string_equal);
        check((build->byte_compare.size!=0)==compare,"comparator present iff used");
        check((build->string_equal.size!=0)==((build->features&smt::string_equal)!=0),"equality present iff used");
        check((build->economic_batch.size!=0)==((build->features&(smt::economic_batch|smt::task_trace))!=0),"economic wrapper present iff used");
        check((build->economic_callback_rva!=0)==((build->features&smt::economic_batch)!=0),"economic callback present iff used");
        check((build->task_context.size!=0)==((build->features&smt::task_context)!=0),"task context present iff used");
        check((build->task_context_layout.pointer_offset!=0)==((build->features&smt::task_context)!=0),"task-context layout present iff used");
        check((build->modifier_scratch.size!=0)==((build->features&smt::modifier_scratch)!=0),"modifier scratch present iff used");
        check((build->modifier_scratch_layout.inline_count!=0)==((build->features&smt::modifier_scratch)!=0),"modifier-scratch layout present iff used");
        check((build->trace_flush.busy!=0)==((build->features&smt::task_trace)!=0),"flush gate layout present iff tracing offered");
        check((build->resource_scale.size!=0)==((build->features&smt::resource_scale)!=0),"resource scaling present iff used");
        check((build->trace_target_count==7)==((build->features&smt::task_trace)!=0),"seven trace targets iff tracing offered");
        // Fleet line (Balthazar): fleet kernels listed iff fleet tracing is offered, ids 101.. in order, one per address.
        check((build->fleet_trace_count!=0)==((build->features&smt::fleet_trace)!=0),"fleet kernels iff fleet tracing offered");
        for(std::size_t i=0;i<build->fleet_trace_count;++i) {
            const auto& kernel=build->fleet_traces[i];
            check(kernel.id==101+i && kernel.size && kernel.abi<=1 && std::strlen(kernel.sha256)==64,"fleet kernel ids, sizes, abis and hashes");
            for(std::size_t j=0;j<i;++j)check(build->fleet_traces[j].rva!=kernel.rva,"fleet kernels are distinct routines");
        }
        check((build->code_patch_count!=0)==build_has_patches(*build),"code patches listed iff a patch feature is offered");
        check((build->render_cap.render_frame.size!=0)==((build->features&smt::render_cap)!=0),"render cap routines iff offered");
        for(std::size_t i=0;i<build->code_patch_count;++i) {
            const auto& patch=build->code_patches[i];
            check((patch.feature&build->features)==patch.feature && patch.length>0 && patch.length<=smt::code_patch_max_bytes &&
                  patch.site>=patch.routine.rva && patch.site+patch.length<=patch.routine.rva+patch.routine.size &&
                  std::memcmp(patch.original,patch.patched,patch.length)!=0,"code patch inside its routine, offered, and changes bytes");
        }
        for(std::size_t i=0;i<build->trace_target_count;++i)check(build->trace_targets[i].id==i+1,"trace ids are 1..7 in order");
        std::size_t forwarded=0;
        for(std::size_t i=0;i<build->trace_target_count;++i) {
            const auto body=build->trace_targets[i].body;
            check(body<static_cast<std::int32_t>(build->trace_dependency_count),"forwarding entry names a reviewed body");
            if(body>=0) {
                ++forwarded;
                check(build->trace_dependencies[body].rva>build->trace_targets[i].rva,"forwarded body follows its entry");
            }
        }
        check(forwarded==build->trace_dependency_count,"each trace dependency is one entry's forwarded body");
        if(build->trace_target_count)check(build->trace_targets[0].rva==build->economic_batch.rva &&
                                           !std::strcmp(build->trace_targets[0].sha256,build->economic_batch.sha256),"trace target 1 is the economic wrapper");
    }
    check(builds>=2,"adapter table lists the reviewed builds");
    check(!smt::find_build("0000000000000000000000000000000000000000000000000000000000000000"),"unknown hash selects nothing");
    check(!smt::find_build_id("4_6_0"),"partial build id selects nothing");
    check(!smt::find_build("bc451c72d9654c8901f1bb0bee1dd78d76f415465c2fbf746e9f98ade333173"),"truncated hash selects nothing");

    // The reviewed decisions for the installed 4.6.0 build (research/builds/4_6_0_6b23d65a/manifest.json).
    const auto* current=smt::find_build("6b23d65a93d2a96b1544fed649d1f383a23e84dbe31082ee25897ab4cef0971c");
    check(current && !std::strcmp(current->id,"4_6_0_6b23d65a"),"installed 4.6.0 executable is recognised");
    check(current->features==smt::all_features,"4.6.0 offers every offline-qualified feature");
    check(smt::unavailable_features(*current,smt::all_features)==0,"4.6.0 refuses no known bit");
    check(current->task_context_layout.flags_offset==0x10658 && current->task_context_layout.pointer_offset==0x10660,"4.6.0 TLS layout moved by 8");
    const auto& scratch=current->modifier_scratch_layout;
    check(scratch.flags_offset==0x10404 && scratch.entries_offset==0x10410 && scratch.inline_count==30,"4.6.0 scratch layout as 4.4.6");
    check(current->trace_flush.disabled==0x989 && current->trace_flush.busy==0x940 && current->trace_flush.pending==0x941,"4.6.0 flush gates moved by 0x40");
    check(current->trace_dependency_count==2 && current->trace_targets[2].body==0 && current->trace_targets[3].body==1,
          "4.6.0 modifier pass B and pathfinding forward to their bodies");
    check(current->fleet_trace_count==14 && current->fleet_traces[0].rva==0x3a1a60 && current->fleet_traces[13].rva==0x1843ec0,
          "4.6.0 observes fourteen fleet and ship kernels, ship daily update first, fleet upkeep state last");
    const auto* prototype=smt::find_build("bc451c72d9654c8901f1bb0bee1dd78d76f415465c2fbf746e9f98ade333173a");
    check(prototype && prototype->features==(smt::all_features&~(smt::define_tuning|smt::fleet_trace|smt::weekly_ai|smt::fleet_parallel_grain|smt::combat_no_copy|smt::render_cap|smt::weekly_jobs|smt::research_cadence)),
          "4.4.6 prototype keeps every feature but define tuning, fleet tracing, weekly AI and jobs, the code patches, the render cap and research cadence");
    check(prototype->fleet_trace_count==0 && prototype->fleet_traces==nullptr,"4.4.6 lists no fleet kernels");
    // Weekly AI (Melchior): 4.6.0 gates the base AI planner, which the country-AI update tail-calls; 4.4.6 has none.
    check(current->weekly_ai.planner.rva==0x1cb0f70 && current->weekly_ai.country_update.rva==0xc79860 &&
          current->weekly_ai.human_players_offset==0x35dc && current->weekly_ai.cadence_days==7,"4.6.0 weekly AI planner and fields");
    check(prototype->weekly_ai.planner.size==0,"4.4.6 has no weekly AI");
    // Weekly jobs (Melchior): 4.6.0 filters the daily job pass; the war count gates both; 4.4.6 has none.
    check(current->weekly_ai.at_war_evaluator.rva==0x1b03010 && current->weekly_ai.at_war_offset==0x303c,"4.6.0 is_at_war war count");
    check(current->weekly_jobs.daily_jobs.rva==0xf66ae0 && current->weekly_jobs.job_driver.rva==0xc2f8a0 &&
          current->weekly_jobs.host_resolver.rva==0xde29c0 && current->weekly_jobs.manager_ids_offset==0x8 &&
          current->weekly_jobs.manager_count_offset==0x14 && current->weekly_jobs.colony_host_offset==0x10f8 &&
          current->weekly_jobs.hosts[0].registry_global_rva==0x33410d0 && current->weekly_jobs.hosts[1].interface_offset==0x40 &&
          current->weekly_jobs.owner_slot_offset==0x58,"4.6.0 weekly jobs pass, colony fields and host registries");
    check(prototype->weekly_jobs.daily_jobs.size==0,"4.4.6 has no weekly jobs");
    // Research cadence (Caspar): 4.6.0 caches the research speed modifier of held AI countries; 4.4.6 has none.
    check(current->research_cadence.modifier.rva==0x8f6f40 && current->research_cadence.gain.rva==0x8f7f60 &&
          current->research_cadence.daily_update.rva==0x8f8480 && current->research_cadence.owner_offset==0x10 &&
          current->research_cadence.status_offset==0x1aa0 && current->research_cadence.categories==3,
          "4.6.0 research modifier, its daily callers and the status embedding");
    check(prototype->research_cadence.modifier.size==0,"4.4.6 has no research cadence");
    // Code patches (Balthazar): a patch table iff a patch feature is offered; 4.6.0's two sites, each inside its routine.
    check((build_has_patches(*current)) && current->code_patch_count==2 && current->code_patches[0].site==0x2ee32a &&
          current->code_patches[0].routine.rva==0x2ee100 && current->code_patches[1].site==0x2edbe8 &&
          current->code_patches[1].routine.rva==0x2edab0,"4.6.0 patches the fleet chunk clamp and the combat participants copy");
    check(prototype->code_patch_count==0 && prototype->code_patches==nullptr,"4.4.6 has no code patches");
    check(current->render_cap.render_frame.rva==0x2e6fb0 && current->render_cap.micro_update.rva==0x2ee400 &&
          current->render_cap.call_sites==35 && current->render_cap.max_fps==10 && current->render_cap.running_window_ms==250,
          "4.6.0 caps RenderFrame (35 call sites) at 10 frames a second within 250 ms of a micro update");
    check(prototype->render_cap.render_frame.size==0,"4.4.6 has no render cap");
    check(prototype->task_context_layout.flags_offset==0x10650 && prototype->task_context_layout.pointer_offset==0x10658,"4.4.6 TLS layout unchanged");
    check(prototype->modifier_scratch_layout.flags_offset==0x10404 && prototype->modifier_scratch_layout.entries_offset==0x10410 &&
          prototype->modifier_scratch_layout.inline_count==30,"4.4.6 scratch layout unchanged");
    check(prototype->trace_flush.disabled==0x949 && prototype->trace_flush.busy==0x900 && prototype->trace_flush.pending==0x901,"4.4.6 flush gates unchanged");
    check(prototype->trace_dependency_count==1 && prototype->trace_targets[3].body==0,"4.4.6 pathfinding forwards to its body");
    std::printf("PASS: %u build adapters; exact-hash selection, unknown and truncated hashes refused, per-build feature sets consistent.\n",builds);
}
