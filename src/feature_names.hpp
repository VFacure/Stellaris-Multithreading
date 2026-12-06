#pragma once
#include "smt_api.hpp"
#include <cstdint>
#include <string_view>

// The name of every feature bit, as the settings file (stellaris_mt.ini) spells it. The names are the enum's own, so a
// player and a developer use one word for one feature. tests/settings_file_test.cpp checks that this table names every
// bit of both mask words exactly once and nothing else. A feature of the second word is written `Feature2::name`.
namespace smt {
struct FeatureName { std::string_view name; FeatureSet bit; };
inline constexpr FeatureName feature_names[]={
    {"country_write_watch",Feature2::country_write_watch},{"research_split",Feature2::research_split},{"piece_research",Feature2::piece_research},{"piece_projects",Feature2::piece_projects},{"piece_diplomacy",Feature2::piece_diplomacy},{"piece_detection",Feature2::piece_detection},{"ships_monthly",Feature2::ships_monthly},{"numeric_resource_amount",Feature2::numeric_resource_amount},{"pulse_spread",Feature2::pulse_spread},{"ai_threat_day_cache",Feature2::ai_threat_day_cache},{"scripted_trigger_cache",Feature2::scripted_trigger_cache},{"galaxy_offscreen_skip",Feature2::galaxy_offscreen_skip},{"path_keep_days",Feature2::path_keep_days},{"route_line_throttle",Feature2::route_line_throttle},{"save_split",Feature2::save_split},{"freed_block_guard",Feature2::freed_block_guard},{"spam_guard",Feature2::spam_guard},{"script_watch",Feature2::script_watch},{"fleet_ceiling",Feature2::fleet_ceiling},{"fleet_hibernate",Feature2::fleet_hibernate},{"lod_cold_regions",Feature2::lod_cold_regions},{"map_end_guard",Feature2::map_end_guard},{"combat_capture",Feature2::combat_capture},{"resource_table_memo",Feature2::resource_table_memo},{"modifier_scan",Feature2::modifier_scan},{"isqrt_exact",Feature2::isqrt_exact},{"asset_read_ahead",Feature2::asset_read_ahead},{"phase_clock",Feature2::phase_clock},{"strike_craft_speed",Feature2::strike_craft_speed},{"strike_craft_skip",Feature2::strike_craft_skip},{"strike_angle_wrap",Feature2::strike_angle_wrap},{"fixed_sine",Feature2::fixed_sine},{"planet_icon_resources",Feature2::planet_icon_resources},{"ship_step_skip",Feature2::ship_step_skip},{"hangar_refill",Feature2::hangar_refill},{"aura_apply_skip",Feature2::aura_apply_skip},{"tech_scan",Feature2::tech_scan},{"fleet_prefetch",Feature2::fleet_prefetch},{"micro_prefetch",Feature2::micro_prefetch},{"fleet_loop5_prefetch",Feature2::fleet_loop5_prefetch},{"modifier_mark_once",Feature2::modifier_mark_once},{"strike_craft_prefetch",Feature2::strike_craft_prefetch},{"pool_wake_tree",Feature2::pool_wake_tree},{"daily_ship_prefetch",Feature2::daily_ship_prefetch},{"combat_map_lean",Feature2::combat_map_lean},{"engine_task_threads",Feature2::engine_task_threads},{"offload_lean",Feature2::offload_lean},{"ai_item_order",Feature2::ai_item_order},{"mega_scores",Feature2::mega_scores},{"component_weights",Feature2::component_weights},{"pass_grain",Feature2::pass_grain},{"war_front_cadence",Feature2::war_front_cadence},{"ai_decisions_weekly",Feature2::ai_decisions_weekly},
    {"byte_compare",byte_compare},{"string_equal",string_equal},{"economic_batch",economic_batch},
    {"task_context",task_context},{"task_trace",task_trace},{"modifier_scratch",modifier_scratch},
    {"resource_scale",resource_scale},{"research_cadence",research_cadence},{"fleet_trace",fleet_trace},
    {"fleet_parallel_grain",fleet_parallel_grain},{"combat_no_copy",combat_no_copy},{"render_cap",render_cap},
    {"define_tuning",define_tuning},{"weekly_ai",weekly_ai},{"weekly_jobs",weekly_jobs},
    {"combat_skip_empty",combat_skip_empty},{"save_fast_writer",save_fast_writer},{"save_fast_format",save_fast_format},{"modifier_cascade_gate",modifier_cascade_gate},{"colony_monthly_batch",colony_monthly_batch},{"flag_simd",flag_simd},{"ai_weight_cache",ai_weight_cache},{"rule_cache",rule_cache},
    {"fleet_power_cache",fleet_power_cache},
    {"fleet_upgrade_cache",fleet_upgrade_cache},{"fleet_reinforce_throttle",fleet_reinforce_throttle},
    {"mega_afford_cache",mega_afford_cache},{"tick_batch",tick_batch},
    {"mimalloc_heap",mimalloc_heap},{"tooltip_cache",tooltip_cache},
    {"cursor_path_cache",cursor_path_cache},{"ship_exp_idle",ship_exp_idle},{"ai_ship_regen_weekly",ai_ship_regen_weekly},{"logistics_class_cache",logistics_class_cache},{"path_day_cache",path_day_cache},{"cursor_eta_throttle",cursor_eta_throttle},
    {"ai_war_distance",ai_war_distance},{"ai_survey_monthly",ai_survey_monthly},{"modifier_coalesce",modifier_coalesce},{"ai_unmet_monthly",ai_unmet_monthly},{"ai_colony_ships",ai_colony_ships},{"ai_construction_ships",ai_construction_ships},{"ai_boss_threat_floor",ai_boss_threat_floor},{"ai_opportunist_wars",ai_opportunist_wars},{"ai_war_plan_check",ai_war_plan_check},{"ai_build_plan_keep",ai_build_plan_keep},{"ai_build_plan_skip",ai_build_plan_skip}};
// Names of features that were cut (their bits: smt_api.hpp, retired_features). The settings reader accepts each, on or
// off, and ignores it, so a file written before the cut still parses and never asks the DLL for a feature no build
// offers; the writer lists none of them.
inline constexpr std::string_view retired_feature_names[]={
    "fleet_intel_cache",
    "income_target_rounds",
    "pop_jobs_single_pass",
    "alloc_cache",
    "pop_jobs_node_batch",
    "flag_expiry_skip",
    "opinion_cache",
    "frame_day_batch",
};

// What `profile_only = on` (settings_file.hpp) starts, whatever the [features] lines say: the measurement alone, so the
// engine runs its own code paths (the bench baseline). Each member is an observer that changes nothing in the game.
// With no member, profile-only starts nothing and the game runs untouched.
inline constexpr FeatureSet profile_features{Feature2::phase_clock};
// Features that only observe (timing spans for the profiling kit, and the freed-block guard's log of stale accesses).
// They change nothing in the game and cost time, so a fresh install leaves them off; every other feature the build
// offers starts on.
inline constexpr FeatureSet observer_features=FeatureSet{task_trace|fleet_trace}|Feature2::freed_block_guard|Feature2::combat_capture|
                                               Feature2::phase_clock;
// Features only the injector starts: each needs a choice the settings file does not carry (StartConfig::write_watch).
// The installer never writes one and the settings reader refuses one, so the loader never asks for it.
inline constexpr FeatureSet injector_only_features=Feature2::country_write_watch;
// Features that wait for evidence: each runs engine code on workers that only the A3 sitting can show writes
// nothing shared (research/A3 Diagnostic Run.md). The settings file may name one; a fresh install leaves them off until
// the sitting's verdict for that piece reads clean, and then the bit leaves this set. piece_projects and
// piece_diplomacy left it on the sitting of 2026-11-27 (research/Sitting 2026-11-27.md, Second round), and save_split
// on that sitting's save watch: the manifest marks its 62 clean sections parallel, and the first save of a process
// still writes both ways and turns the split off on any difference. strike_craft_speed, whose workers call the
// engine's modifier getter, left it on the canon bench of 2026-12-05: a game year with no mismatch, no guard hit and
// no speed that differed after a hit (research/Offload Framework.md, The pilot). engine_task_threads left it on the
// same save's bench of 2026-12-05 (run I): 348.4 ms a game day against 420.7 without it, every phase lower, the AI's
// health equal to vanilla's; a machine with four hardware threads or fewer keeps the engine's own count
// (research/Offload Framework.md, The engine's worker count).
// strike_craft_skip, pass_grain and fleet_prefetch left it on that save's bench of 2026-12-05 (run M, 1.4.6): 343.2 ms a
// game day with the one long monthly update taken out, 9.4% faster than 1.4.5 on the same window, the AI's health
// unchanged; there the skip took 294 million craft and 8,036 whole passes with none differing, the prefetch read
// 41 million fleets ahead, and the finer claims split 50,254 passes. component_weights stays: it took no weight
// from its workers there (research/Offload Framework.md).
inline constexpr FeatureSet evidence_gated_features=FeatureSet{Feature2::piece_research}|Feature2::piece_detection|
                                                    Feature2::ships_monthly|  // a fleet's ships: the A3 evidence
                                                    Feature2::lod_cold_regions|  // reaches countries at war: its A/B
                                                    Feature2::strike_angle_wrap|  // rewrites engine code: its bench
                                                    Feature2::fixed_sine|  // rewrites engine code: its bench
                                                    Feature2::ship_step_skip|  // skips engine steps: its bench
                                                    Feature2::micro_prefetch|  // reads three loops ahead: its bench
                                                    Feature2::combat_map_lean|  // the combat map without probe or copy: its bench
                                                    Feature2::daily_ship_prefetch|  // the day's ship loop reads ahead: its bench
                                                    Feature2::pool_wake_tree|  // the pool wakes as a tree: its bench
                                                    Feature2::strike_craft_prefetch|  // the strike craft lookups read ahead: its bench
                                                    Feature2::modifier_mark_once|  // the definitions' mark stored once: its bench
                                                    Feature2::fleet_loop5_prefetch|  // the fifth fleet loop reads ahead: its bench
                                                    Feature2::tech_scan|  // research checks on the workers: its bench
                                                    Feature2::offload_lean|  // workers apply, lean joins: its bench
                                                    Feature2::ai_item_order|  // the AI items costliest first: its bench
                                                    Feature2::mega_scores|  // placement scores on the workers: its bench
                                                    Feature2::component_weights|  // script weights on the workers: its bench
                                                    Feature2::hangar_refill|  // hangar refills from the workers: its bench
                                                    Feature2::aura_apply_skip|  // skips engine applies: its bench
                                                    Feature2::planet_icon_resources;  // workers call the planet's resource virtual: its bench
// Features a fresh install leaves off by the 1.4 release decision, the only features on in 1.3 that 1.4 turns off:
// piece_projects (a race with the engine during new games: a situation ended on a split worker runs the engine's
// modifier cascade, which grows an id set other threads write, and the Windows heap caught a double free),
// research_split (no measurable gain: the engine computes the research modifier only once a month) and piece_diplomacy
// (unproven against the same race: federation law votes reach the engine's modifier cascade). Each stays available in
// the settings file. Every other feature of 1.3 stays on, and 1.4's own additions start on too.
inline constexpr FeatureSet release_off_features=FeatureSet{Feature2::piece_projects}|Feature2::research_split|
                                                 Feature2::piece_diplomacy;
// Features an upgrade from a settings file written before 1.4 sets back to the 1.4 default (off), whatever the old file
// said: the three split pieces, turned off for a race with the engine. A 1.4 file keeps the player's choice for them.
inline constexpr FeatureSet safety_reset_features=release_off_features;
// Features the settings file the installer writes does not list unless they are on: the developer tools and the
// features still waiting for evidence. A player or a tester who adds one by hand still gets it: the reader accepts
// every name in feature_names.
inline constexpr FeatureSet unlisted_features=observer_features|evidence_gated_features;
constexpr FeatureSet default_features(FeatureSet offered) noexcept {
    return offered&~observer_features&~injector_only_features&~evidence_gated_features&~release_off_features;
}
}
