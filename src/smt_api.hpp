#pragma once
#include <cstdint>

namespace smt {
constexpr std::uint32_t api_magic = 0x534d5431;
// One bit per feature. The mask is two 64-bit words everywhere it travels (StartConfig, the adapters, the injector, the
// settings file): `Feature` names the bits of the first word, `Feature2` (below) the bits of the second.
enum Feature : std::uint64_t { byte_compare = 1, string_equal = 2, economic_batch = 4, task_context = 8, task_trace = 16, modifier_scratch = 32, resource_scale = 64,
    // Engine defines tuned in memory over their vanilla values (define_tuning.hpp).
    define_tuning = 32768,
    // AI empires plan on their own weekday; human empires, and AI empires at war, every day (weekly_ai.hpp).
    weekly_ai = 65536,
    // AI colonies reassign jobs on their owner's weekday; the rest every day (weekly_jobs.hpp).
    weekly_jobs = 131072,
    // Empty combat-participant entries are not inserted into the per-tick fleet map; a missing entry already
    // reads as empty (combat_skip_empty.hpp; from stellaris-engine-fixes by Anodarai, MIT).
    combat_skip_empty = 262144,
    // Within one AI megastructure placement search, a (type, country) affordability answer is computed once
    // (mega_afford_cache.hpp; from stellaris-engine-fixes by Anodarai, MIT).
    mega_afford_cache = 1ull << 27,
    // At the fastest speed, a frame queues the ticks up to the next AI or day tick instead of 2
    // (tick_batch.hpp; from stellaris-engine-fixes by Anodarai, MIT).
    tick_batch = 1ull << 28,
    // Worker spans of the fleet and ship kernels, observed only (fleet_trace.hpp).
    fleet_trace = 2048,
    // Code patches from stellaris-perf (Yidhar, MIT), re-implemented (code_patch.hpp):
    // one fleet per work chunk in the ship micro update's parallel-for (same results, better balance);
    fleet_parallel_grain = 4096,
    // the ship micro update passes the combat table's own participants object instead of a deep copy per ship.
    combat_no_copy = 8192,
    // At most 10 frames a second while the simulation runs (render_cap.hpp; from stellaris-perf).
    render_cap = 16384,
    // Range 128-1024; 128 is kept for the country split. An AI empire's research speed modifier settles on
    // its own weekday; human empires, and AI empires at war, compute it every time (research_cadence.hpp). No work on
    // 4.6: the engine computes research once a month.
    research_cadence = 256,
    // Save text appended straight into the memory file's blob when the engine's own
    // writes would be plain in-capacity appends (save_writer.hpp; from stellaris-perf).
    save_fast_writer = 1ull<<19,
    // The save's number formats written by plain integer code instead of the runtime's printf, each one only
    // after it matched the runtime at start-up (save_format.hpp; from stellaris-perf).
    save_fast_format = 1ull<<21,
    // A country's or relay network's modifier node invalidated at a reviewed call site is rebuilt at once,
    // and its children are invalidated only when its content changed (modifier_cascade_gate.hpp; from stellaris-perf).
    modifier_cascade_gate = 1ull<<22,
    // While a colony's monthly pass runs, its modifier node is frozen and the modifier flush is held; the
    // refreshes the pass forces are made once, when it ends (colony_batch.hpp; from stellaris-perf).
    colony_monthly_batch = 1ull<<33,
    // A has-flag trigger's scan of the flag id array runs eight ids per step (flag_scan.hpp; from
    // stellaris-perf).
    flag_simd = 1ull<<36,
    // Inside one country's AI update, a scripted weight's factor is evaluated once per weight and scope and
    // remembered for the rest of that update (ai_weight_cache.hpp; from stellaris-perf).
    ai_weight_cache = 1ull<<38,
    // Inside one country's AI update, a scripted game rule asked without a reason is evaluated once per rule
    // and scope (ai_update_caches.hpp; from stellaris-perf).
    rule_cache = 1ull<<34,
    // The GUI's fleet power answers kept per fleet for up to a second, the same game
    // day (fleet_power_cache.hpp; from stellaris-perf).
    fleet_power_cache = 1ull<<23,
    // The fleet window upgrade button's affordability answer kept for up to a second while no input happens
    // (fleet_upgrade_cache.hpp; from stellaris-perf).
    fleet_upgrade_cache = 1ull<<24,
    // The fleet manager's reinforcement and navy usage pass at most once a second while its window is open
    // (fleet_reinforce_throttle.hpp; from stellaris-perf).
    fleet_reinforce_throttle = 1ull<<25,
    // A tooltip's content kept for up to 250 ms while the mouse, the hovered object, the game day and every
    // key and button stay as they were (tooltip_cache.hpp; from stellaris-perf).
    tooltip_cache = 1ull<<26,
    // The cursor's and the map hover indicator's "can the selected fleets move there" answers kept for up
    // to half a second on the same game day (cursor_path_cache.hpp; from stellaris-perf).
    cursor_path_cache = 1ull<<40,
    // The daily experience routine returns at once on the days the engine's own combat test gives every
    // ship a zero gain; exact (ship_daily.hpp).
    ship_exp_idle = 1ull<<41,
    // A full-strength AI ship out of combat recomputes its regen rates on its empire's weekday only; repair
    // cannot use them until it is damaged (ship_daily.hpp).
    ai_ship_regen_weekly = 1ull<<42,
    // Task 114's logistics class answer kept per thread for each (system owner, fleet owner) pair during
    // one run of the economy graph's fleet pass; docked fleets and every other caller get the engine; exact
    // (logistics_cache.hpp).
    logistics_class_cache = 1ull<<43,
    // The general path request's answers for fleets no human plays, kept per thread for one game day and
    // one path epoch (hyperlane edits and border changes move it); a human's fleets always compute (path_cache.hpp).
    path_day_cache = 1ull<<44,
    // The cursor's ETA path for the selected fleet and the hovered system, kept for 250 ms on the GUI
    // thread and drawn again (path_cache.hpp).
    cursor_eta_throttle = 1ull<<45,
    // New blocks of the executable's C runtime heap come from mimalloc; blocks of the old heap
    // stay on it (heap_swap.hpp; from stellaris-engine-fixes by Anodarai, MIT; mimalloc by Microsoft, MIT). The engine's
    // deferred modifier links skip values destroyed before Init Game links them (modifier_links.hpp).
    mimalloc_heap = 1ull << 48,
    // Code patches from stellaris-engine-fixes (Anodarai, MIT), re-implemented (code_patch.hpp,
    // tools/ai_code_patches.py): the AI war score's distance malus counts the jumps above
    // WAR_DECLARATION_MALUS_DISTANCE, as the define says, instead of every jump;
    ai_war_distance = 1ull << 49,
    // an AI's list of systems its science ships could not survey is emptied every month, not once a year.
    ai_survey_monthly = 1ull << 50,
    // On top of modifier_cascade_gate: an AI country's node is rebuilt by the gate at its first held
    // invalidation of a game day; later ones that day are left to the engine's own single rebuild
    // (modifier_coalesce.hpp). Needs modifier_cascade_gate.
    modifier_coalesce = 1ull << 51,
    // On top of weekly_ai: an AI empire that has no communications with any human-controlled country
    // plans on one day a month instead of one a week; its weekly, monthly and yearly updates keep their days
    // (weekly_ai.hpp).
    ai_unmet_monthly = 1ull << 55,
    // AI fixes from stellaris-engine-fixes (Anodarai, MIT) on mid-routine hooks (mid_hook.hpp,
    // ai_mid_fixes.hpp): a colony ship idle for 180 days no longer stops another being built;
    ai_colony_ships = 1ull << 52,
    // a construction ship without work for 60 days searches with half the distance penalty, from 120 days with none;
    ai_construction_ships = 1ull << 53,
    // a hostile boss counts for at least its cached fleet power, not only BOSS_MILITARY_POWER.
    ai_boss_threat_floor = 1ull << 54,
    // An opportunist AI weighing war counts half the power of the target's enemies in the
    // target's own wars, not one side of its own wars (ai_mid_fixes.hpp; from stellaris-engine-fixes, Anodarai, MIT).
    ai_opportunist_wars = 1ull << 60,
    // A war the game's own rules forbid declaring scores 0 for an AI's war plan, and a stopped preparation asks
    // for a strategic refresh (ai_mid_fixes.hpp; from stellaris-engine-fixes, Anodarai, MIT).
    ai_war_plan_check = 1ull << 61,
    // The AI build plan (ai_build_plan.hpp; from stellaris-engine-fixes, Anodarai, MIT): the plan the monthly
    // update makes lasts the month, and items whose colony cannot build now wait at its end instead of being deleted;
    ai_build_plan_keep = 1ull << 62,
    // the weekly walk passes over an item it cannot order instead of stopping there.
    ai_build_plan_skip = 1ull << 63 };
constexpr std::uint64_t all_features=byte_compare|string_equal|economic_batch|task_context|task_trace|modifier_scratch|resource_scale|define_tuning|fleet_trace|weekly_ai|fleet_parallel_grain|combat_no_copy|render_cap|weekly_jobs|research_cadence|combat_skip_empty|mega_afford_cache|tick_batch|fleet_power_cache|save_fast_writer|fleet_upgrade_cache|fleet_reinforce_throttle|save_fast_format|modifier_cascade_gate|colony_monthly_batch|flag_simd|ai_weight_cache|rule_cache|mimalloc_heap|tooltip_cache|cursor_path_cache|ship_exp_idle|ai_ship_regen_weekly|ai_war_distance|ai_survey_monthly|modifier_coalesce|logistics_class_cache|path_day_cache|cursor_eta_throttle|ai_unmet_monthly|ai_colony_ships|ai_construction_ships|ai_boss_threat_floor|ai_opportunist_wars|ai_war_plan_check|ai_build_plan_keep|ai_build_plan_skip;
// The second mask word. A scoped enum, so a bit of this word is never mistaken for the same bit of the first: write
// `Feature2::name` where a FeatureSet is wanted, and `bit(Feature2::name)` against a raw second word.
// Any bit that was never used and is not retired (retired_features2) may be taken; a new feature names its bit
// before it is written, so that no two take the same one. Bits were once given out in ranges by work lane
// (0-20, 21-41, 42-62); those ranges no longer bind.
enum class Feature2 : std::uint64_t {
    // Diagnostic for the country split: while a chosen subtree of one country's daily update runs, every other
    // country and the listed shared globals are write-protected, and each access that trips is logged and then let
    // through; the game's results do not change (country_write_watch.hpp).
    country_write_watch = 1ull<<0,
    // The research speed modifiers of the AI empires are computed in parallel at the start of the monthly
    // research day, on the safety net: every country object and the watched globals are write-protected, and a run
    // that reaches them is discarded and computed serially (research_split.hpp, country_safety_net.hpp).
    research_split = 1ull<<1,
    // One whole piece of the country daily update runs for every AI empire on the worker pool at
    // the start of the day, with each empire's own random stream, its own null message and its posts replayed in country
    // order (split_enablers.hpp, country_pieces.hpp). Off by default: each is switched on only when the A3
    // sitting shows that piece writes nothing shared (research/A3 Diagnostic Run.md).
    piece_research = 1ull<<2,
    piece_projects = 1ull<<3,
    piece_diplomacy = 1ull<<4,
    piece_detection = 1ull<<5,
    // CGameState::MonthlyUpdate's per-fleet work runs on the safety net, one run per fleet, each
    // fleet its run's own range on the sub-page fence; off by default until the A3 evidence covers a fleet's ships
    // (ships_monthly.hpp).
    ships_monthly = 1ull<<6,
    // CEconomyCountryModule::AddResource keeps whole units in 64 bits instead of wrapping above
    // 2,147,483,647 (numeric_fixes.hpp; from stellaris-engine-fixes, Anodarai, MIT, resource_amount_rounding).
    numeric_resource_amount = 1ull<<42,
    // A galaxy map system entry that is due but projects outside the viewport is neither
    // prepared nor updated; it is refreshed with the engine's own refresh byte when it comes back on screen
    // (galaxy_offscreen.hpp).
    galaxy_offscreen_skip = 1ull<<21,
    // A kept AI fleet path lasts across days until something the galaxy search
    // reads changes (its parameters, the owner's path tables and intel, the relations, the storms, hyperlanes and
    // borders); a computation that reads live fleets keeps the day, as without this bit (path_cache.hpp).
    path_keep_days = 1ull<<22,
    // The route line of each of the player's selected fleets, asked for every drawn frame, is kept
    // for 250 ms on the GUI thread and drawn again; the line can lag the fleet by that long (path_cache.hpp).
    route_line_throttle = 1ull<<23,
    // Diagnostic for the modded load crash: every freed mimalloc block is watched. Blocks of 1,793
    // to 2,048 bytes and 3,585 bytes to 1 GiB get pages, never reused after the free, so a stale access faults at its
    // instruction and is logged with its stack; smaller blocks are zeroed and held in a quarantine, and a byte written
    // while held is logged with its offset, value, class and free site. Needs mimalloc_heap. Off in a fresh install,
    // like the observers (block_guard.hpp).
    freed_block_guard = 1ull<<25,
    // The spam guard: an engine operation that repeats far beyond its normal rate without reaching its goal is cut to
    // the fewest passes a day that keep it working, else to one run every N days, else skipped, per scope, until its
    // inputs change or the game is loaded. It guards the ethics repair and the engine's four retry loops for names,
    // species names and traits (cut to 2 tries a call, through the engine's own fallback); each scope found spamming
    // gets a line in the log, and `cut = off` only watches (spam_guard.hpp).
    spam_guard = 1ull<<26,
    // The fleet ceiling: a country using the configured naval capacity or more (4,000 by default) can start no new
    // military ship, whoever orders it, the player or the AI; its existing ships stay. Single player (fleet_ceiling.hpp).
    fleet_ceiling = 1ull<<27,
    // The script watch: per event, its trigger checks and runs and the time they take (events started inside
    // subtracted); every 30 game days the events that cost most per day go to stellaris_mt_script.log by event id
    // with each one's mod (its event files are read, never written). Detection only: nothing changes (script_watch.hpp).
    script_watch = 1ull<<28,
    // Idle AI fleets sleep: a ship of an AI fleet at peace (or, with war_front_cadence, at war without a front) that has
    // nothing to move, is out of combat and at full strength skips its daily self-update and its repair on the off days of its owner's week, and runs them on the
    // owner's weekday. Changes the simulation (up to six days for a drive cooldown or a timed entry on such a ship);
    // the player's ships never sleep (fleet_hibernate.hpp).
    fleet_hibernate = 1ull<<29,
    // The map end guard: before the engine task that merges per-object id sets walks them, a table whose end marker
    // is 0 gets back the 0xff its grow wrote (an unbounded walk past it crashed a new game). Exact (map_end_guard.hpp).
    map_end_guard = 1ull<<30,
    // Cold regions, the galaxy level of detail's first slice: the repair core of an idle, full-strength AI ship whose country
    // is at war may sleep on off days when its fleet sits in a system the country itself owns; its daily update still runs.
    // Changes the simulation; off until its A/B shows war outcomes unchanged (fleet_hibernate.hpp).
    lod_cold_regions = 1ull<<31,
    // The exact integer square root: each inlined Newton loop the engine uses for floor(sqrt(n)) (a 64-bit divide per
    // step) becomes a hardware square root with an integer correction, then the loop's own last step replayed once, so
    // every register and flag ends as the loop leaves them. Exact; needs SSE4.1 (isqrt_exact.hpp).
    isqrt_exact = 1ull<<33,
    // Texture read-ahead: the texture files the engine loaded on demand in earlier sessions are read again at the next
    // start, on a background thread at low I/O priority, through the engine's own file calls, so its later read comes
    // from the system's file cache; every texture load on the main thread is timed in the log. The engine's decode,
    // device texture and draw are untouched (asset_read_ahead.hpp).
    asset_read_ahead = 1ull<<34,
    // The per-ship upkeep and second table passes: the category modifier step after each table is answered from memory
    // when every input it reads repeats, compared in full, for categories whose triggered rules cannot run, decided
    // per category and logged (resource_table_memo.hpp).
    resource_table_memo = 1ull<<36,
    // The combat capture: a logging-only diagnostic (off by default). While the per-fleet combat step runs, each virtual
    // call it makes is recorded with its target, and each write to the executable's data (combat_capture.hpp).
    combat_capture = 1ull<<32,
    // The modifier value lookups: the engine's two routines that find a modifier id in a container one id per step
    // answer the same way four ids per step, for ships, planets, pops and countries alike. Exact (modifier_scan.hpp).
    modifier_scan = 1ull<<35,
    // An AI country's on_monthly_pulse_country and on_yearly_pulse_country fire on its own day of the
    // month and year instead of the first; each still fires once a month and once a year (pulse_spread.hpp).
    pulse_spread = 1ull<<43,
    // The system threat sum the AI asks from its own call sites is kept per thread for one game day,
    // for AI countries only; the hostile_military_power trigger and human countries compute (threat_cache.hpp).
    ai_threat_day_cache = 1ull<<44,
    // Inside one country's AI update on a thread, a scripted trigger call site asked again for the same
    // scope gets the answer it gave in that update; outside an update every evaluation is the engine's
    // (scripted_trigger_cache.hpp).
    scripted_trigger_cache = 1ull<<45,
    // The save sections the manifest marks parallel are written on the worker pool into private
    // memory files and spliced into the save in section order; the first save of a process writes them both ways and
    // must find them equal (save_split.hpp). Default off; no section is parallel until the sitting's save watch.
    save_split = 1ull<<46,
    // An AI empire at war keeps the daily rhythm of the weekly features (the planner, the job pass, the ship regen and
    // hibernation, the research cadence) only while it has a live front: a fleet in combat, a fleet across a border with
    // another empire at war, either in the last 30 days, or a war joined in the last 30 days; otherwise it keeps the
    // rhythm of an empire at peace. Changes the simulation (war_front.hpp).
    war_front_cadence = 1ull<<47,
    // The per-subsystem clock (phase_clock.hpp): spans on the phase map's routines time the main thread's day; they
    // change nothing in the game. Off by default; profile_only starts it alone.
    phase_clock = 1ull<<48,
    // An AI empire weighs its decisions only on the days an empire at peace plans (its weekday, or its day of the month
    // while ai_unmet_monthly holds it), at war too; one decision at most is enacted per weighing, as before. Changes the
    // simulation (an AI at war enacts its decisions up to a week, or a month, later); a human's empire weighs every day
    // it plans (ai_decisions_weekly.hpp).
    ai_decisions_weekly = 1ull<<49,
    // The strike craft update takes each craft's top speed from a table the worker pool fills before the manager's
    // serial loop; the engine's own computation is skipped for a craft whose entry is usable, and checked passes
    // compare the two (strike_craft_speed.hpp). The offload framework's pilot.
    strike_craft_speed = 1ull<<50,
    // The micro update's per-ship loop skips the step of a ship out of combat whose groups hold no hangar, a step
    // that changes nothing; the worker pool walks every ship before the loop to find them, and engine-checked passes
    // compare the walk at each call (ship_step_skip.hpp). Off until its first bench.
    ship_step_skip = 1ull<<52,
    // The aura dispatcher's serial loop skips the apply of a fleet whose auras are unchanged, an apply that stores
    // what the fleet already holds; the worker pool compares every fleet before the loop, with the engine's hash,
    // and engine-checked passes compare again at each call (aura_apply_skip.hpp). Off until its first bench.
    aura_apply_skip = 1ull<<53,
    // The system view's planet icons take each planet's resource tables from a pass the worker pool computes before
    // the icons' serial update loop; the engine's call is skipped for a planet whose result is usable, and checked
    // passes compare the two (planet_icon_resources.hpp). Off until its first bench.
    planet_icon_resources = 1ull<<51,
    // The engine's parallel passes use the machine's hardware threads: right after the engine starts its job system,
    // which sizes the normal priority group from the physical cores, the group grows to the hardware threads less one
    // through the engine's own resize (its Threading.TaskThreadCount command). The same work in more tasks, the same
    // results (engine_task_threads.hpp). On by default since its bench year (run I, 2026-12-05).
    engine_task_threads = 1ull<<54,
    // The strike craft pass's angle wrap, two loops that turn once per 2 pi, is written in closed form over the
    // loops: one multiplication gives the same result, exact for the engine's period (strike_angle_wrap.hpp). Off
    // until its first bench.
    strike_angle_wrap = 1ull<<63,
    // The engine's fixed-point sine series divides its terms by 6 and 120 with a multiplication instead of a 64-bit
    // division, in a body written over the routine's that leaves every register and flag as the engine's does
    // (fixed_sine.hpp). Off until its first bench.
    fixed_sine = 1ull<<7,
    // The strike craft manager's serial loop skips a craft whose update would only store its new speed and return:
    // the worker pool decides every craft's update beside its top speed, from code proven to write nothing, and
    // engine-checked passes compare each decision with the engine's update (strike_craft_speed.hpp). Needs
    // strike_craft_speed. On by default since its bench.
    strike_craft_skip = 1ull<<55,
    // The offload framework's lean passes: a site whose apply writes only its own per-index slots lets the workers
    // apply on unchecked passes, so the calling thread neither applies nor holds the results, and every pass of the
    // pool joins lean (the caller spins briefly for the last worker, and only the last worker to leave wakes it)
    // (offload.hpp). Off until its bench.
    offload_lean = 1ull<<61,
    // The AI dispatcher's items start costliest first: on the dispatcher's frame-smoothing path the engine gets a
    // copy of the AI phase's list of country AIs ordered by each item's cost on the same weekday of an earlier week;
    // one day in four keeps the engine's order, and the log compares the two (ai_item_order.hpp). Off until its bench.
    ai_item_order = 1ull<<8,
    // The megastructure placement search's system scores (each reachable system's possible, CanQueue and ai_weight)
    // are computed on the worker pool before the search's loop, inside a country's AI update, and the loop's three
    // calls take them from that pass; engine-checked passes compare every answer with the engine's (mega_scores.hpp).
    // Off until its bench.
    mega_scores = 1ull<<9,
    // The ship designer's component weights (each candidate's ai_weight: script triggers and factors at a call site
    // that only reads) are computed on the worker pool before its search's loop, which takes them from that pass;
    // engine-checked passes compare every weight with the engine's (component_weights.hpp). Off until its bench.
    component_weights = 1ull<<58,
    // The engine's parallel passes hand out their items in finer chunks: every split of a range from a call site
    // proven to size its tasks by the thread count gives each task 16 claims instead of one to seven, so a run of
    // costly items no longer keeps the threads that finished first waiting; the main thread's wait is timed per
    // pass, with one game day in four on the engine's own chunks (pass_grain.hpp). On by default since its bench.
    pass_grain = 1ull<<56,
    // The micro update's two serial fleet loops (the movement apply loop and the micro step loop) call their
    // per-fleet routine through a relay that asks for the lines the routine reads a few fleets ahead, then jumps to
    // it with every argument register and the stack as the loop left them (fleet_prefetch.hpp). Prefetches change
    // no memory. On by default since its bench.
    fleet_prefetch = 1ull<<57,
    // The research alternatives' scan asks the can-research check (the tech's potential trigger, the queue, what is
    // researched, the prerequisites, the previous tier) for every tech of an area: those checks are computed on the
    // worker pool before its loop, which takes them from that pass; engine-checked passes compare every answer with
    // the engine's (tech_scan.hpp). Only the daily refresh's call forks. Off until its first bench.
    tech_scan = 1ull<<59,
    // On ship_step_skip: for a ship out of combat with hangars, the ship walk on the worker pool also runs the
    // engine's hangar update on a copy of each hangar, and the loop stores the two values and skips the step;
    // engine-checked passes compare the step's own values at the next ship (ship_step_skip.hpp). Off until its bench.
    hangar_refill = 1ull<<60,
    // The micro update's engagement loop and its list of alive ships call their per-item routine through a relay
    // that asks for the lines it reads a few items ahead, and its ship loop asks for the ships' lines ahead from the
    // ship walk's entries (with ship_step_skip) (micro_prefetch.hpp). Prefetches change no memory. Off until its bench.
    micro_prefetch = 1ull<<62,
    // The micro update's fifth fleet loop asks its map of combat participants with no probe for a fleet the insert never
    // saw since the map was emptied, and hands a found fleet's participants to its missile update in place instead of
    // a copy (combat_map_lean.hpp). Needs combat_skip_empty. Exact. Off until its bench.
    combat_map_lean = 1ull<<40,
    // The day's ship loop calls each ship's serial daily update through a relay that asks for the lines the next ships'
    // updates read (the ship, its fleet, the fleet's combat part, its owner country), one to six ships ahead
    // (daily_ship_prefetch.hpp). Prefetches change no memory. Off until its bench.
    daily_ship_prefetch = 1ull<<41,
    // The worker pool wakes as a tree: the submitting thread wakes two sleeping workers, each woken worker wakes two
    // more while chunks remain, instead of one broadcast from the main thread (parallel_pool.hpp). Every pass's results
    // are unchanged. Off until its bench.
    pool_wake_tree = 1ull<<39,
    // The strike craft pass's per-item loop calls the engine's per-item routine through a relay that asks for the
    // lines the next items' lookups read (the craft table's slot, the craft, the ship table's slot, the ship), one to
    // four items ahead inside the thread's claim (strike_craft_prefetch.hpp). Prefetches change no memory. Off until
    // its bench.
    strike_craft_prefetch = 1ull<<38,
    // The modifier definitions' "in use" mark is stored only when it is not already set, at the five places that add a
    // modifier to a running sum (modifier_mark_once.hpp): the same memory without rewriting a line every engine thread
    // reads. Off until its bench.
    modifier_mark_once = 1ull<<12,
    // The micro update's fifth fleet loop calls its combat map lookup through a relay that asks for the next fleets'
    // table slots and id lines (fleet_loop5_prefetch.hpp); the call is the one combat_map_lean redirects, and with both
    // on the relay jumps to combat_map_lean's lookup. Prefetches change no memory. Off until its bench.
    fleet_loop5_prefetch = 1ull<<13 };
constexpr std::uint64_t bit(Feature2 feature) noexcept { return static_cast<std::uint64_t>(feature); }
constexpr std::uint64_t all_features2=bit(Feature2::country_write_watch)|bit(Feature2::research_split)|bit(Feature2::piece_research)|bit(Feature2::piece_projects)|bit(Feature2::piece_diplomacy)|bit(Feature2::piece_detection)|bit(Feature2::ships_monthly)|bit(Feature2::numeric_resource_amount)|bit(Feature2::pulse_spread)|bit(Feature2::ai_threat_day_cache)|bit(Feature2::galaxy_offscreen_skip)|bit(Feature2::scripted_trigger_cache)|bit(Feature2::path_keep_days)|bit(Feature2::route_line_throttle)|bit(Feature2::save_split)|bit(Feature2::freed_block_guard)|bit(Feature2::spam_guard)|bit(Feature2::script_watch)|bit(Feature2::fleet_ceiling)|bit(Feature2::fleet_hibernate)|bit(Feature2::lod_cold_regions)|bit(Feature2::combat_capture)|bit(Feature2::resource_table_memo)|bit(Feature2::modifier_scan)|bit(Feature2::map_end_guard)|bit(Feature2::isqrt_exact)|bit(Feature2::asset_read_ahead)|bit(Feature2::war_front_cadence)|bit(Feature2::phase_clock)|bit(Feature2::ai_decisions_weekly)|bit(Feature2::strike_craft_speed)|bit(Feature2::ship_step_skip)|bit(Feature2::aura_apply_skip)|bit(Feature2::planet_icon_resources)|bit(Feature2::engine_task_threads)|bit(Feature2::strike_craft_skip)|bit(Feature2::strike_angle_wrap)|bit(Feature2::fixed_sine)|bit(Feature2::offload_lean)|bit(Feature2::ai_item_order)|bit(Feature2::mega_scores)|bit(Feature2::component_weights)|bit(Feature2::pass_grain)|bit(Feature2::fleet_prefetch)|bit(Feature2::tech_scan)|bit(Feature2::hangar_refill)|bit(Feature2::micro_prefetch)|bit(Feature2::combat_map_lean)|bit(Feature2::daily_ship_prefetch)|bit(Feature2::pool_wake_tree)|bit(Feature2::strike_craft_prefetch)|bit(Feature2::modifier_mark_once)|bit(Feature2::fleet_loop5_prefetch);

// Both words as one value: what the settings file, the installer and the injector pass around. A first-word bit or mask
// converts by itself, and so does a Feature2.
struct FeatureSet {
    std::uint64_t first=0, second=0;
    constexpr FeatureSet() noexcept=default;
    constexpr FeatureSet(std::uint64_t first_word,std::uint64_t second_word=0) noexcept : first(first_word),second(second_word) {}
    constexpr FeatureSet(Feature2 feature) noexcept : second(bit(feature)) {}
    constexpr explicit operator bool() const noexcept { return (first|second)!=0; }
    friend constexpr bool operator==(const FeatureSet&,const FeatureSet&) noexcept=default;
    friend constexpr FeatureSet operator&(FeatureSet a,FeatureSet b) noexcept { return {a.first&b.first,a.second&b.second}; }
    friend constexpr FeatureSet operator|(FeatureSet a,FeatureSet b) noexcept { return {a.first|b.first,a.second|b.second}; }
    constexpr FeatureSet operator~() const noexcept { return {~first,~second}; }
    constexpr FeatureSet& operator|=(FeatureSet other) noexcept { first|=other.first; second|=other.second; return *this; }
};
constexpr FeatureSet every_feature{all_features,all_features2};
// Bits of features that were cut. No feature may take one again: a settings file written before the cut may still
// name it, and the reader ignores that name (feature_names.hpp, retired_feature_names).
constexpr std::uint64_t retired_features=0
    |1ull<<29  // fleet_intel_cache: no work on 4.6
    |1ull<<30  // income_target_rounds
    |1ull<<20  // pop_jobs_single_pass
    |1ull<<32  // alloc_cache
    |1ull<<35  // pop_jobs_node_batch
    |1ull<<37  // flag_expiry_skip
    |1ull<<39  // opinion_cache
    ;
constexpr std::uint64_t retired_features2=0
    |1ull<<24  // frame_day_batch
    ;
constexpr FeatureSet retired_feature_set{retired_features,retired_features2};
static_assert(!(all_features&retired_features) && !(all_features2&retired_features2), "a cut feature's bit is taken");
enum Status : std::uint32_t {
    ok=0, invalid_config=1, unsupported_build=2, modified_code=3,
    hook_error=4, already_initialized=5, system_error=6,
    // The executable is supported, but a requested feature is not qualified for it. Nothing is hooked.
    unavailable_feature=7,
    // The game is in a multiplayer session (the engine's own is_multiplayer reads true). Nothing is hooked: the mod
    // is single-player only. Parallel features also re-check this before every split, so a session that becomes
    // multiplayer later runs the original code (parallel_guard.hpp).
    multiplayer_session=8,
    // The game's C runtime has not started: its heap handle is still null, so a feature that calls the game as it
    // starts would fault (backlog I10). Nothing is hooked. A loader starts the DLL at WinMain, after the runtime.
    runtime_not_started=9,
    // A requested feature declined or could not start (a prerequisite off, a processor without the instructions it
    // needs, the clock unable to place its spans). All or nothing: every patch already written is put back and no hook
    // is enabled, so the whole extension stays off (docs/DIRECTION.md, All or nothing).
    incomplete_feature_set=10
};
// The start-up contract between a loader and the DLL. `size` is its version: SMT_Initialize reads `magic` and `size`
// first and refuses any other size, so a loader and a DLL built around different layouts refuse each other
// (invalid_config) before a feature field is read.
struct StartConfig {
    std::uint32_t magic=api_magic;
    std::uint32_t size=sizeof(StartConfig);
    std::uint64_t features=0;                  // first mask word (Feature)
    std::uint32_t economic_maximum_chunk=0;
    // Feature2::country_write_watch only: one bit per candidate of the build's list, in its order, plus
    // watch_reads. Zero without the feature; at least one candidate with it.
    std::uint32_t write_watch=0;
    std::uint64_t features2=0;                 // second mask word (Feature2)
    constexpr FeatureSet requested() const noexcept { return {features,features2}; }
};
static_assert(sizeof(StartConfig)==32);
// SMT_StartImageForTests's request (tests/start_all_test.cpp): the mapped executable, its build id and the settings.
struct TestStart {
    std::uint32_t magic=api_magic;
    std::uint32_t size=sizeof(TestStart);
    unsigned char* image=nullptr;
    const char* build_id=nullptr;
    const StartConfig* config=nullptr;
};
// StartConfig::write_watch: also trap reads of the other countries (their pages become inaccessible, not read-only).
constexpr std::uint32_t watch_reads=0x100;
// StartConfig::write_watch: also fence the rest of the process's writable memory, the heap and the executable's own
// data, so a run's writes there are seen too (A7, country_write_watch.hpp). It needs the executable's allocation
// routines to itself, so the DLL refuses it beside mimalloc_heap.
constexpr std::uint32_t watch_heap=0x200;
// StartConfig::write_watch: also watch the save, one window per section of the gamestate writer (
// save_split.hpp). It may stand without a country candidate.
constexpr std::uint32_t watch_save=0x400;
constexpr std::uint32_t watch_candidate_bits=0xff;
constexpr std::uint32_t watch_choice_bits=watch_candidate_bits|watch_reads|watch_heap|watch_save;
// The layouts this one replaced (a 32-bit mask, then one 64-bit word); kept only so the size check can never accept
// one by accident.
constexpr std::uint32_t retired_start_config_sizes[]={16,24};
static_assert(sizeof(StartConfig)!=retired_start_config_sizes[0] && sizeof(StartConfig)!=retired_start_config_sizes[1]);
// Supported executables and their features live in the generated build adapters (build_adapter.hpp).
}
