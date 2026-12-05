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
    return (build.features&(smt::fleet_parallel_grain|smt::combat_no_copy|smt::ai_war_distance|smt::ai_survey_monthly))!=0;
}

int main() {
    unsigned builds=0;
    for(const auto* build:smt::supported_builds) {
        ++builds;
        check(smt::find_build(build->executable_sha256)==build,"exact hash selects its own adapter");
        check(smt::find_build_id(build->id)==build,"build id selects its own adapter");
        check((build->features&~smt::all_features)==0 && (build->features2&~smt::all_features2)==0,"adapter offers only known feature bits, in both mask words");
        check(smt::unavailable_features(*build,build->features)==0 && !smt::unavailable_features(*build,smt::offered_features(*build)),
              "every offered feature is available");
        check(smt::unavailable_features(*build,smt::FeatureSet(0,~build->features2))==smt::FeatureSet(0,~build->features2) &&
              smt::unavailable_features(*build,smt::FeatureSet(~build->features,0))==smt::FeatureSet(~build->features,0),
              "a feature the build does not offer is unavailable, word by word");
        check(std::strlen(build->executable_sha256)==64 &&
              std::string(build->id).ends_with(std::string(build->executable_sha256,8)),"build id carries the hash prefix");
        // Country write watch (second mask word): its candidates, class and call sites exactly when offered.
        const auto& watch=build->country_write_watch;
        const bool watched=(build->features2&smt::bit(smt::Feature2::country_write_watch))!=0;
        check((watch.candidate_count!=0)==watched && (watch.daily_update.size!=0)==watched && (watch.country_size!=0)==watched,
              "country write watch layout iff offered");
        check(watch.candidate_count<=smt::watch_candidate_capacity && !(watched && !build->weekly_ai.country_registry_global_rva),
              "country write watch: at most the capacity of candidates, and the country registry it walks");
        for(std::size_t i=0;i<watch.candidate_count;++i) {
            const auto& candidate=watch.candidates[i];
            check(candidate.routine.size!=0 && candidate.country_offset<watch.country_size &&
                  candidate.call_site_rva>=watch.daily_update.rva && candidate.call_site_rva<watch.daily_update.rva+watch.daily_update.size,
                  "a watch candidate is a routine called from the daily update with a part of its country");
            for(std::size_t j=0;j<i;++j) check(std::strcmp(watch.candidates[j].name,candidate.name)!=0 && watch.candidates[j].routine.rva!=candidate.routine.rva,
                                               "watch candidates differ");
        }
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
        // Fleet line: fleet kernels listed iff fleet tracing is offered, ids 101.. in order, one per address.
        check((build->fleet_trace_count!=0)==((build->features&smt::fleet_trace)!=0),"fleet kernels iff fleet tracing offered");
        for(std::size_t i=0;i<build->fleet_trace_count;++i) {
            const auto& kernel=build->fleet_traces[i];
            check(kernel.id==101+i && kernel.size && kernel.abi<=1 && std::strlen(kernel.sha256)==64,"fleet kernel ids, sizes, abis and hashes");
            for(std::size_t j=0;j<i;++j)check(build->fleet_traces[j].rva!=kernel.rva,"fleet kernels are distinct routines");
        }
        check((build->code_patch_count!=0)==build_has_patches(*build),"code patches listed iff a patch feature is offered");
        check((build->render_cap.render_frame.size!=0)==((build->features&smt::render_cap)!=0),"render cap routines iff offered");
        check((build->fleet_power_cache.site_count!=0)==((build->features&smt::fleet_power_cache)!=0) &&
              (build->fleet_power_cache.power.size!=0)==((build->features&smt::fleet_power_cache)!=0),"fleet power cache iff offered");
        for(std::size_t i=0;i<build->fleet_power_cache.site_count;++i) {
            const auto& site=build->fleet_power_cache.sites[i];
            check(site.site>=site.routine.rva && site.site+5<=site.routine.rva+site.routine.size && std::strlen(site.routine.sha256)==64,
                  "each fleet power GUI site lies inside its reviewed routine");
        }
        for(std::size_t i=0;i<build->code_patch_count;++i) {
            const auto& patch=build->code_patches[i];
            check((patch.feature&build->features)==patch.feature && patch.length>0 && patch.length<=smt::code_patch_max_bytes &&
                  patch.site>=patch.routine.rva && patch.site+patch.length<=patch.routine.rva+patch.routine.size &&
                  std::memcmp(patch.original,patch.patched,patch.length)!=0,"code patch inside its routine, offered, and changes bytes");
        }
        check((build->save_writer.write_data.size!=0)==((build->features&smt::save_fast_writer)!=0),"save writer routines iff offered");
        check((build->pop_jobs_pass.job_routine.size!=0)==((build->features&smt::pop_jobs_single_pass)!=0),"pop-job pass routines iff offered");
        check((build->save_format.sprintf_thunk.size!=0)==((build->features&smt::save_fast_format)!=0),"save format thunks iff offered");
        check((build->modifier_cascade_gate.cascade.size!=0)==((build->features&smt::modifier_cascade_gate)!=0),"cascade gate routines iff offered");
        check((build->alloc_cache.operator_new.size!=0)==((build->features&smt::alloc_cache)!=0),"allocation cache routines iff offered");
        check((build->colony_monthly_batch.monthly_pass.size!=0)==((build->features&smt::colony_monthly_batch)!=0),"colony batch routines iff offered");
        check((build->pop_jobs_node_batch.promotions.size!=0)==((build->features&smt::pop_jobs_node_batch)!=0),"pop-job node batch routines iff offered");
        check((build->flag_scan.has_flag.size!=0)==((build->features&(smt::flag_simd|smt::flag_expiry_skip))!=0),"flag scan routines iff offered");
        check((build->ai_weight_cache.weight_factor.size!=0)==((build->features&smt::ai_weight_cache)!=0),"AI weight cache routines iff offered");
        check((build->ai_update_caches.game_rule.size!=0)==((build->features&(smt::rule_cache|smt::opinion_cache))!=0),"rule and opinion cache routines iff offered");
        check((build->logistics_class_cache.class_routine.size!=0)==((build->features&smt::logistics_class_cache)!=0),"logistics class cache routines iff offered");
        check((build->path_cache.request.size!=0)==((build->features&(smt::path_day_cache|smt::cursor_eta_throttle))!=0),"path cache routines iff offered");
        check((build->galaxy_offscreen.prepare.size!=0)==((build->features2&smt::bit(smt::Feature2::galaxy_offscreen_skip))!=0),"galaxy off-screen routines iff offered");
        check((build->frame_day_batch.tick_runner.size!=0)==((build->features2&smt::bit(smt::Feature2::frame_day_batch))!=0),"frame day batch routines iff offered");
        check(!(build->features2&smt::bit(smt::Feature2::frame_day_batch)) || (build->features&smt::tick_batch),"frame day batch only with tick_batch");
        check((build->spam_guard.ethics.entry.size!=0)==((build->features2&smt::bit(smt::Feature2::spam_guard))!=0),"spam guard routines iff offered");
        check(!(build->features2&smt::bit(smt::Feature2::spam_guard)) || build->weekly_ai.game_state_global_rva!=0,"spam guard only with the game day of weekly AI");
        check((build->scripted_trigger_cache.evaluate.size!=0)==((build->features2&smt::bit(smt::Feature2::scripted_trigger_cache))!=0),"scripted trigger evaluation iff offered");
        check((build->ai_decisions_weekly.planner.size!=0)==((build->features2&smt::bit(smt::Feature2::ai_decisions_weekly))!=0),"decision planner iff offered");
        check((build->engine_task_threads.spawn.size!=0)==((build->features2&smt::bit(smt::Feature2::engine_task_threads))!=0),"engine task threads iff offered");
        check((build->strike_craft_speed.update.size!=0)==((build->features2&smt::bit(smt::Feature2::strike_craft_speed))!=0),"strike craft update iff offered");
        check((build->ship_step_skip.step.size!=0)==((build->features2&smt::bit(smt::Feature2::ship_step_skip))!=0),"ship step iff offered");
        check((build->aura_apply_skip.apply.size!=0)==((build->features2&smt::bit(smt::Feature2::aura_apply_skip))!=0),"aura apply iff offered");
        check((build->planet_icon_resources.helper.size!=0)==((build->features2&smt::bit(smt::Feature2::planet_icon_resources))!=0),"planet icon helper iff offered");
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
    check(current->features2==smt::all_features2 && !smt::unavailable_features(*current,smt::every_feature),"4.6.0 offers every feature of the second mask word");
    check(current->country_write_watch.candidate_count==4 && current->country_write_watch.country_size==0x3c48 &&
          !std::strcmp(current->country_write_watch.candidates[0].name,"research") && current->country_write_watch.candidates[0].country_offset==0x1aa0,
          "4.6.0 watches four subtrees of the country daily update, research first, in a 0x3c48-byte country");
    check(current->task_context_layout.flags_offset==0x10658 && current->task_context_layout.pointer_offset==0x10660,"4.6.0 TLS layout moved by 8");
    const auto& scratch=current->modifier_scratch_layout;
    check(scratch.flags_offset==0x10404 && scratch.entries_offset==0x10410 && scratch.inline_count==30,"4.6.0 scratch layout as 4.4.6");
    check(current->trace_flush.disabled==0x989 && current->trace_flush.busy==0x940 && current->trace_flush.pending==0x941,"4.6.0 flush gates moved by 0x40");
    check(current->trace_dependency_count==2 && current->trace_targets[2].body==0 && current->trace_targets[3].body==1,
          "4.6.0 modifier pass B and pathfinding forward to their bodies");
    check(current->fleet_trace_count==14 && current->fleet_traces[0].rva==0x3a1a60 && current->fleet_traces[13].rva==0x1843ec0,
          "4.6.0 observes fourteen fleet and ship kernels, ship daily update first, fleet upkeep state last");
    const auto* prototype=smt::find_build("bc451c72d9654c8901f1bb0bee1dd78d76f415465c2fbf746e9f98ade333173a");
    check(prototype && prototype->features==(smt::all_features&~(smt::define_tuning|smt::fleet_trace|smt::weekly_ai|smt::fleet_parallel_grain|smt::combat_no_copy|smt::render_cap|smt::weekly_jobs|smt::research_cadence|smt::fleet_power_cache|smt::fleet_upgrade_cache|smt::fleet_reinforce_throttle|smt::combat_skip_empty|smt::mega_afford_cache|smt::save_fast_writer|smt::tick_batch|smt::pop_jobs_single_pass|smt::save_fast_format|smt::modifier_cascade_gate|smt::alloc_cache|smt::colony_monthly_batch|smt::pop_jobs_node_batch|smt::flag_simd|smt::flag_expiry_skip|smt::ai_weight_cache|smt::rule_cache|smt::opinion_cache|smt::income_target_rounds|smt::fleet_intel_cache|smt::tooltip_cache|smt::cursor_path_cache|smt::ship_exp_idle|smt::ai_ship_regen_weekly|smt::mimalloc_heap|smt::ai_war_distance|smt::ai_survey_monthly|smt::modifier_coalesce|smt::logistics_class_cache|smt::path_day_cache|smt::cursor_eta_throttle|smt::ai_unmet_monthly|smt::ai_colony_ships|smt::ai_construction_ships|smt::ai_boss_threat_floor|smt::ai_opportunist_wars|smt::ai_war_plan_check|smt::ai_build_plan_keep|smt::ai_build_plan_skip)),
          "4.4.6 prototype keeps every feature but define tuning, fleet tracing, weekly AI and jobs, the code patches, the render cap and research cadence");
    check(prototype->fleet_trace_count==0 && prototype->fleet_traces==nullptr,"4.4.6 lists no fleet kernels");
    check(prototype->features2==0 && prototype->country_write_watch.candidate_count==0,"4.4.6 offers nothing of the second mask word");
    // Weekly AI: 4.6.0 gates the base AI planner, which the country-AI update tail-calls; 4.4.6 has none.
    check(current->weekly_ai.planner.rva==0x1cb0f70 && current->weekly_ai.country_update.rva==0xc79860 &&
          current->weekly_ai.human_players_offset==0x35dc && current->weekly_ai.cadence_days==7,"4.6.0 weekly AI planner and fields");
    check(prototype->weekly_ai.planner.size==0,"4.4.6 has no weekly AI");
    // Weekly jobs: 4.6.0 filters the daily job pass; the war count gates both; 4.4.6 has none.
    check(current->weekly_ai.at_war_evaluator.rva==0x1b03010 && current->weekly_ai.at_war_offset==0x303c,"4.6.0 is_at_war war count");
    check(current->weekly_jobs.daily_jobs.rva==0xf66ae0 && current->weekly_jobs.job_driver.rva==0xc2f8a0 &&
          current->weekly_jobs.host_resolver.rva==0xde29c0 && current->weekly_jobs.manager_ids_offset==0x8 &&
          current->weekly_jobs.manager_count_offset==0x14 && current->weekly_jobs.colony_host_offset==0x10f8 &&
          current->weekly_jobs.hosts[0].registry_global_rva==0x33410d0 && current->weekly_jobs.hosts[1].interface_offset==0x40 &&
          current->weekly_jobs.owner_slot_offset==0x58,"4.6.0 weekly jobs pass, colony fields and host registries");
    check(prototype->weekly_jobs.daily_jobs.size==0,"4.4.6 has no weekly jobs");
    // Research cadence: 4.6.0 caches the research speed modifier of held AI countries; 4.4.6 has none.
    check(current->research_cadence.modifier.rva==0x8f6f40 && current->research_cadence.gain.rva==0x8f7f60 &&
          current->research_cadence.daily_update.rva==0x8f8480 && current->research_cadence.owner_offset==0x10 &&
          current->research_cadence.status_offset==0x1aa0 && current->research_cadence.categories==3,
          "4.6.0 research modifier, its daily callers and the status embedding");
    check(current->research_cadence.month_days==30 && current->research_cadence.research_day==1,
          "4.6.0 computes research on day 1 of every 30-day month");
    check(prototype->research_cadence.modifier.size==0,"4.4.6 has no research cadence");
    // Fast save writer: 4.6.0 hooks the memory file's data write and four writer entries; 4.4.6 has none.
    check(current->save_writer.write_data.rva==0x1cfd200 && current->save_writer.write_token.rva==0x182c10 &&
          current->save_writer.write_indent.rva==0x1d61010 && current->save_writer.write_key.rva==0x1d62300 &&
          current->save_writer.write_string.rva==0x1d60af0 && current->save_writer.file_blob==0x80 &&
          current->save_writer.file_position==0x94 && current->save_writer.slot_write_data==0x48 &&
          current->save_writer.token_indent==0x11 && current->save_writer.token_fixed_point==0x167,
          "4.6.0 save writer entries, memory-file fields and token ids");
    check(prototype->save_writer.write_data.size==0,"4.4.6 has no fast save writer");
    // Single pop-job pass: 4.6.0 skips the second job pass of the monthly colony update and its daily variant.
    check(current->pop_jobs_pass.job_routine.rva==0xc2f8a0 && current->pop_jobs_pass.monthly_update.rva==0xf66b60 &&
          current->pop_jobs_pass.daily_update.rva==0xf66ae0 && current->pop_jobs_pass.monthly_second_call==0xf66d6e &&
          current->pop_jobs_pass.daily_second_call==0xf66b46 && current->pop_jobs_pass.call_length==5,
          "4.6.0 pop-job routine, its two paired callers and their second calls");
    check(prototype->pop_jobs_pass.job_routine.size==0,"4.4.6 has no single pop-job pass");
    // Fast save formats: 4.6.0 hooks the sprintf and snprintf thunks the save's numbers go through.
    check(current->save_format.sprintf_thunk.rva==0xe50500 && current->save_format.snprintf_thunk.rva==0x1cfb990 &&
          current->save_format.vsnprintf.rva==0x1cfb920 && current->save_format.options_getter.rva==0x173720 &&
          current->save_format.runtime.rva==0x21ed494 && current->save_format.sprintf_option==1 &&
          current->save_format.snprintf_option==2,"4.6.0 printf thunks, the runtime entry and the option bits");
    check(prototype->save_format.sprintf_thunk.size==0,"4.4.6 has no fast save formats");
    check(current->modifier_cascade_gate.cascade.rva==0x2d18c0 && current->modifier_cascade_gate.rebuild.rva==0x2d1270 &&
          current->modifier_cascade_gate.enqueue.rva==0x2d2b50 && current->modifier_cascade_gate.node_lock==0x110 &&
          current->modifier_cascade_gate.node_modifier==0x50 && current->modifier_cascade_gate.name_hash_slot==0x28 &&
          current->modifier_cascade_gate.site_count==2 && current->modifier_cascade_gate.sites[0].site==0x2d9757 &&
          current->modifier_cascade_gate.sites[1].site==0xbdce60 && current->modifier_cascade_gate.call_length==5,
          "4.6.0 cascade, rebuild and enqueue routines, the node fields and the two held sites");
    check(prototype->modifier_cascade_gate.cascade.size==0,"4.4.6 has no modifier cascade gate");
    check(current->alloc_cache.operator_new.rva==0x21da170 && current->alloc_cache.free.rva==0x21e8ed4 &&
          current->alloc_cache.malloc_base.rva==0x220e1cc && current->alloc_cache.free_base.rva==0x220e0ac &&
          current->alloc_cache.size_base.rva==0x2204900,"4.6.0 operator new, free and the three base allocator routines");
    check(prototype->alloc_cache.operator_new.size==0,"4.4.6 has no allocation cache");
    check(current->colony_monthly_batch.monthly_pass.rva==0xee2a50 && current->colony_monthly_batch.rebuild.rva==0x2d1270 &&
          current->colony_monthly_batch.cached_values.rva==0xef5d90 && current->colony_monthly_batch.flush.rva==0x33be00 &&
          current->colony_monthly_batch.clear.rva==0x3aeae0 && current->colony_monthly_batch.invalidate.rva==0xeca8f0 &&
          current->colony_monthly_batch.colony_node==0x120 && current->colony_monthly_batch.colony_modifier==0x170 &&
          current->colony_monthly_batch.colony_flags==0x1210 && current->colony_monthly_batch.clear_node_bit==2 &&
          current->colony_monthly_batch.call_length==5 && current->colony_monthly_batch.cached_site_count==2 &&
          current->colony_monthly_batch.cached_sites[0].site==0xecd632 && current->colony_monthly_batch.cached_sites[1].site==0xecd6b4 &&
          current->colony_monthly_batch.group_site_count==3 && current->colony_monthly_batch.group_sites[0].site==0xeceae4 &&
          current->colony_monthly_batch.group_sites[1].site==0xecebc6 && current->colony_monthly_batch.group_sites[2].site==0xecebcf,
          "4.6.0 colony pass, rebuild, cached values, flush, clear and invalidate routines, the colony fields and the five sites");
    check(prototype->colony_monthly_batch.monthly_pass.size==0,"4.4.6 has no colony monthly batch");
    check(current->pop_jobs_node_batch.rebuild.rva==0x2d1270 && current->pop_jobs_node_batch.promotions.rva==0xc3fd70 &&
          current->pop_jobs_node_batch.source_site==0xc4033b && current->pop_jobs_node_batch.created_site==0xc40344 &&
          current->pop_jobs_node_batch.call_length==5,"4.6.0 rebuild and promotion routines and the two forced rebuild sites");
    check(prototype->pop_jobs_node_batch.promotions.size==0,"4.4.6 has no pop-job node batch");
    check(current->flag_scan.has_flag.rva==0x1b017c0 && current->flag_scan.update_flags.rva==0x1c2fd70 &&
          current->flag_scan.trigger_dynamic==0x248 && current->flag_scan.trigger_flag==0x220 &&
          current->flag_scan.trigger_get_flags==0xf8 && current->flag_scan.flags_ids==0x10 &&
          current->flag_scan.flags_count==0x1c && current->flag_scan.flags_days==0x40,
          "4.6.0 has-flag evaluator, daily flag update, and the trigger and container fields");
    check(prototype->flag_scan.has_flag.size==0,"4.4.6 has no flag scan");
    check(current->ai_weight_cache.weight_factor.rva==0x3d7640 && current->ai_weight_cache.country_update.rva==0xc79860 &&
          current->ai_weight_cache.scope_constructor.rva==0x428040 && current->ai_weight_cache.scope_table_rva==0x25488c8 &&
          current->ai_weight_cache.scope_identity==0x8 && current->ai_weight_cache.scope_identity_size==0x20 &&
          current->ai_weight_cache.scope_root==0x30 && current->ai_weight_cache.scope_from==0x38 &&
          current->ai_weight_cache.scope_previous==0x40 && current->ai_weight_cache.scope_targets==0x48 &&
          current->ai_weight_cache.scope_parameter_count==0x84,
          "4.6.0 weight factor routine, country AI update, scope constructor and the scope fields");
    check(prototype->ai_weight_cache.weight_factor.size==0,"4.4.6 has no AI weight cache");
    check(current->ai_update_caches.game_rule.rva==0x626b20 && current->ai_update_caches.country_opinion.rva==0x7d2d30,
          "4.6.0 game rule evaluator and opinion routine");
    check(prototype->ai_update_caches.game_rule.size==0,"4.4.6 has no rule or opinion cache");
    // Code patches: a patch table iff a patch feature is offered; 4.6.0's two sites, each inside its routine.
    check((build_has_patches(*current)) && current->code_patch_count==4 && current->code_patches[2].site==0xd5204d &&
          current->code_patches[2].routine.rva==0xd519f0 && current->code_patches[3].site==0xcc1c36 &&
          current->code_patches[3].routine.rva==0xcc1b90 && current->code_patches[0].site==0x2ee32a &&
          current->code_patches[0].routine.rva==0x2ee100 && current->code_patches[1].site==0x2edbe8 &&
          current->code_patches[1].routine.rva==0x2edab0,"4.6.0 patches the fleet chunk clamp and the combat participants copy, and the two AI patches");
    check(prototype->code_patch_count==0 && prototype->code_patches==nullptr,"4.4.6 has no code patches");
    check(current->render_cap.render_frame.rva==0x2e6fb0 && current->render_cap.micro_update.rva==0x2ee400 &&
          current->render_cap.call_sites==35 && current->render_cap.max_fps==10 && current->render_cap.running_window_ms==250,
          "4.6.0 caps RenderFrame (35 call sites) at 10 frames a second within 250 ms of a micro update");
    check(prototype->render_cap.render_frame.size==0,"4.4.6 has no render cap");
    // Combat skip-empty: the combat map insert and its layout on 4.6.0; 4.4.6 has none.
    check(current->combat_skip_empty.insert.rva==0x362ed0 && current->combat_skip_empty.micro_update.rva==0x2ee400 &&
          current->combat_skip_empty.count_rva==0x372c990 && current->combat_skip_empty.first_count_offset==0x14 &&
          current->combat_skip_empty.array_stride==0x18 && current->combat_skip_empty.array_count==7 &&
          current->combat_skip_empty.tail_offset==0xa8 && current->combat_skip_empty.inserted_offset==8,
          "4.6.0 combat map insert, entry count and SCombatParticipants layout");
    check(prototype->combat_skip_empty.insert.size==0,"4.4.6 has no combat skip-empty");
    // Megastructure affordability cache: CanAfford and the placement search on 4.6.0; 4.4.6 has none.
    check(current->mega_afford_cache.can_afford.rva==0xe69400 && current->mega_afford_cache.can_afford.size==299 &&
          current->mega_afford_cache.find_best.rva==0xce6400 && current->mega_afford_cache.find_best.size==1047,
          "4.6.0 CanAfford and FindBestPositionForMegaStructure");
    check(prototype->mega_afford_cache.can_afford.size==0,"4.4.6 has no megastructure affordability cache");
    // Tick batching: CheckTick, HandleTurnTick and the fields on 4.6.0; 4.4.6 has none.
    check(current->tick_batch.check_tick.rva==0xa3e2d0 && current->tick_batch.turn_tick.rva==0x2ecf40 &&
          current->tick_batch.game_state_global_rva==0x3340908 && current->tick_batch.state_tick_offset==8 &&
          current->tick_batch.idler_speed_offset==0x590 && current->tick_batch.idler_multiplayer_offset==0x180 &&
          current->tick_batch.turn_times_rva==0x2588630 && current->tick_batch.speed_count==5 &&
          current->tick_batch.commands_per_turn_rva==0x3341a9c && current->tick_batch.ticks_per_turn_rva==0x2a1c844 &&
          current->tick_batch.ai_tick==4 && current->tick_batch.day_ticks==10,
          "4.6.0 CheckTick, HandleTurnTick, the tick and speed fields, the define and the AI and day ticks");
    check(prototype->tick_batch.check_tick.size==0,"4.4.6 has no tick batching");
    check(current->income_target_rounds.calculate.rva==0xc5c090 && current->income_target_rounds.calculate.size==1347 &&
          current->income_target_rounds.scaling.rva==0xc5ccb0 && current->income_target_rounds.return_site==0xc5c249,
          "4.6.0 income target rounds: CalculateIncomeTarget, CalcScalingSubplans and the loop's return site");
    check(prototype->income_target_rounds.calculate.size==0,"4.4.6 has no income target rounds");
    check(current->fleet_intel_cache.lookup.rva==0x828310 && current->fleet_intel_cache.lookup.size==359 &&
          current->fleet_intel_cache.search_count==2 && current->fleet_intel_cache.searches[0].rva==0xf7b000 &&
          current->fleet_intel_cache.searches[1].rva==0xf7bac0 && current->fleet_intel_cache.relations_data==0x30e0 &&
          current->fleet_intel_cache.hash_find_rva==0xbf99e0,"4.6.0 fleet intel cache: the lookup, both searches and the layout");
    check(prototype->fleet_intel_cache.lookup.size==0,"4.4.6 has no fleet intel cache");
    check(current->mimalloc_heap.malloc_base.rva==0x220e1cc && current->mimalloc_heap.calloc_base.rva==0x220e0ec &&
          current->mimalloc_heap.realloc_base.rva==0x2210b60 && current->mimalloc_heap.free_base.rva==0x220e0ac &&
          current->mimalloc_heap.msize_base.rva==0x2204900 && current->mimalloc_heap.crt_heap_rva==0x3336fd0,
          "4.6.0 mimalloc heap: the five C runtime heap routines and the heap handle");
    check(prototype->mimalloc_heap.malloc_base.size==0,"4.4.6 has no mimalloc heap");
    // Fleet power cache: 4.6.0 answers 19 GUI call sites of CalcMilitaryPower from the cache; 4.4.6 has none.
    check(current->fleet_power_cache.power.rva==0xd947d0 && current->fleet_power_cache.power.size==244 &&
          current->fleet_power_cache.ships_offset==0x320 && current->fleet_power_cache.ship_count_offset==0x32c &&
          current->fleet_power_cache.max_age_ms==1000 && current->fleet_power_cache.site_count==19 &&
          current->fleet_power_cache.sites[0].site==0xd87055 && current->fleet_power_cache.sites[18].site==0x17b6180,
          "4.6.0 CalcMilitaryPower, the ship array and 19 GUI call sites, fleet tooltip first, hover fleet list last");
    check(prototype->fleet_power_cache.site_count==0,"4.4.6 has no fleet power cache");
    // Fleet upgrade cache: 4.6.0 answers the upgrade button's CanAffordUpgrade call; 4.4.6 has none.
    check(current->fleet_upgrade_cache.afford.rva==0xf92820 && current->fleet_upgrade_cache.append.rva==0x1ce2220 &&
          current->fleet_upgrade_cache.reason_text_offset==0x10 && current->fleet_upgrade_cache.max_age_ms==1000 &&
          current->fleet_upgrade_cache.settle_ms==100 && current->fleet_upgrade_cache.site_count==1 &&
          current->fleet_upgrade_cache.sites[0].site==0x16cc911,"4.6.0 CanAffordUpgrade, its CString append and the upgrade button site");
    check(prototype->fleet_upgrade_cache.site_count==0,"4.4.6 has no fleet upgrade cache");
    // Fleet reinforce throttle: 4.6.0 throttles the fleet manager's expensive pass; 4.4.6 has none.
    check(current->fleet_reinforce_throttle.grid_update.rva==0x15f85d0 && current->fleet_reinforce_throttle.controller_offset==0x690 &&
          current->fleet_reinforce_throttle.flag_offset==0x32f0 && current->fleet_reinforce_throttle.interval_ms==1000 &&
          current->fleet_reinforce_throttle.site_count==1 && current->fleet_reinforce_throttle.sites[0].site==0x125b837,
          "4.6.0 fleet manager grid update, its controller and flag in the view, and the view update's call");
    check(prototype->fleet_reinforce_throttle.site_count==0,"4.4.6 has no reinforce throttle");
    // Tooltip cache: 4.6.0 redirects CTooltipManager::Update's two provider calls; 4.4.6 has none.
    check(current->tooltip_cache.update.rva==0x11432b0 && current->tooltip_cache.update.size==4970 &&
          current->tooltip_cache.assign.rva==0x173dd0 && current->tooltip_cache.reset.rva==0x2d9590 &&
          current->tooltip_cache.handler_site==0x1143536 && current->tooltip_cache.idler_site==0x11435a6 &&
          current->tooltip_cache.mouse_site==0x1143353 && current->tooltip_cache.handler_slot_offset==0x230 &&
          current->tooltip_cache.build_slot_offset==0x100 && current->tooltip_cache.mouse_slot_offset==0xc8 &&
          current->tooltip_cache.idler_global_rva==0x3341138 && current->tooltip_cache.input_offset==0xf8 &&
          current->tooltip_cache.strings==4 && current->tooltip_cache.state_offset==0xc0 && current->tooltip_cache.max_age_ms==250,
          "4.6.0 tooltip manager update, its two provider sites, the mouse read, the assign and the tooltip layout");
    check(prototype->tooltip_cache.update.size==0,"4.4.6 has no tooltip cache");
    // Cursor path cache: 4.6.0 answers the cursor and hover indicator calls of CalcCanMoveTo; 4.4.6 has none.
    check(current->cursor_path_cache.can_move.rva==0xf53010 && current->cursor_path_cache.max_age_ms==500 &&
          current->cursor_path_cache.site_count==2 && current->cursor_path_cache.sites[0].site==0xa31203 &&
          current->cursor_path_cache.sites[1].site==0x178d193,"4.6.0 CalcCanMoveTo, the cursor site and the hover site");
    check(prototype->cursor_path_cache.site_count==0,"4.4.6 has no cursor path cache");
    check(current->ship_daily.update.rva==0xdaf6e0 && current->ship_daily.experience.rva==0xdb3670 &&
          current->ship_daily.regen.rva==0xdcffc0 && current->ship_daily.owner.rva==0xdbb1b0 &&
          current->ship_daily.regen_return==0xdaf72f && current->ship_daily.hull_rate==0x1028 &&
          current->ship_daily.shield_ratio==0xfd0,"4.6.0 ship daily update, its hooked routines and the regen site");
    check(prototype->ship_daily.update.size==0,"4.4.6 has no ship daily layout");
    check(current->logistics_class_cache.class_routine.rva==0xd9a470 && current->logistics_class_cache.kernel.rva==0x1843ec0 &&
          current->logistics_class_cache.driver.rva==0x17de540 && current->logistics_class_cache.site==0x184409f &&
          current->logistics_class_cache.dock_state_value==2 && current->logistics_class_cache.fleet_owner_id==0x448,
          "4.6.0 logistics class cache, its hooked routines and the site");
    check(prototype->logistics_class_cache.class_routine.size==0,"4.4.6 has no logistics class cache");
    check(current->path_cache.request.rva==0xf49110 && current->path_cache.context.rva==0xb6b120 &&
          current->path_cache.insert.rva==0xf58060 && current->path_cache.builder.rva==0xb49640 &&
          current->path_cache.owner_changed.rva==0x96afd0 && current->path_cache.site_count==11 &&
          current->path_cache.eta_site_count==1 && current->path_cache.eta_sites[0].site==0xa28739 &&
          current->path_cache.waypoint_size==0x30 && current->path_cache.eta_max_age_ms==250,
          "4.6.0 path cache: the request, its context builder and append, both epoch writers and the sites");
    check(prototype->path_cache.request.size==0,"4.4.6 has no path cache");
    check(current->galaxy_offscreen.prepare.rva==0x178dc40 && current->galaxy_offscreen.update.rva==0x178dcc0 &&
          current->galaxy_offscreen.run.site==0x178dd61 && current->galaxy_offscreen.run.length==15 &&
          current->galaxy_offscreen.due==0x178dd70 && current->galaxy_offscreen.skip==0x178e200 &&
          current->galaxy_offscreen.refresh_offset==0x93b && current->galaxy_offscreen.margin_px==256,
          "4.6.0 galaxy off-screen skip: the prepare, the update's run and its two continuations");
    check(prototype->galaxy_offscreen.prepare.size==0,"4.4.6 has no galaxy off-screen skip");
    check(current->frame_day_batch.tick_runner.rva==0x1dc7a0 && current->frame_day_batch.idler_frame.rva==0x3ce320 &&
          current->frame_day_batch.per_frame.rva==0xa321e0 && current->frame_day_batch.after_run.rva==0xa31f10 &&
          current->frame_day_batch.idler_global_rva==0x3341140 && current->frame_day_batch.idler_vtable_rva==0x2588648 &&
          current->frame_day_batch.after_run_slot==0x118 && current->frame_day_batch.session_offset==0x140 &&
          current->frame_day_batch.state_day_offset==0xc4 && current->frame_day_batch.budget_ms==100,
          "4.6.0 frame day batch layout");
    check(prototype->frame_day_batch.tick_runner.size==0,"4.4.6 has no frame day batch");
    const auto& ethics=current->spam_guard.ethics;
    check(ethics.caller.rva==0x7bdd90 && ethics.caller.size==4123 && ethics.entry.rva==0x48b8f0 && ethics.entry.size==1443 &&
          ethics.pass.rva==0x48b8b0 && ethics.pass.size==51 && ethics.entry_site==0x7bec8b && ethics.entry_resume==0x7bec90 &&
          ethics.pass_site==0x48be55 && ethics.pass_resume==0x48be5a && ethics.cap_rva==0x3341948 &&
          ethics.container_offset==0x1a20 && ethics.list_offset==0x10 && ethics.count_offset==0x1c && ethics.cost_offset==0x158 &&
          ethics.country_id_offset==0x20 && ethics.pass_limit==1000,
          "4.6.0 spam guard: the ethics repair, its recount, the daily call and the pass limit");
    check(prototype->spam_guard.ethics.entry.size==0,"4.4.6 has no spam guard");
    check(prototype->task_context_layout.flags_offset==0x10650 && prototype->task_context_layout.pointer_offset==0x10658,"4.4.6 TLS layout unchanged");
    check(prototype->modifier_scratch_layout.flags_offset==0x10404 && prototype->modifier_scratch_layout.entries_offset==0x10410 &&
          prototype->modifier_scratch_layout.inline_count==30,"4.4.6 scratch layout unchanged");
    check(prototype->trace_flush.disabled==0x949 && prototype->trace_flush.busy==0x900 && prototype->trace_flush.pending==0x901,"4.4.6 flush gates unchanged");
    check(prototype->trace_dependency_count==1 && prototype->trace_targets[3].body==0,"4.4.6 pathfinding forwards to its body");
    std::printf("PASS: %u build adapters; exact-hash selection, unknown and truncated hashes refused, per-build feature sets consistent.\n",builds);
}
