# What the multithreading mod can do for the five costliest mods

> **Engine-only estimate and plan:** `research/Modded Engine Plan.md` breaks the whole modded day down (GUI, script,
> ships and fleets, pops, the AI) and ranks the engine changes for it. Realistic result: about 1.06 s per modded day
> against today's 1.456 s (1.37×); best case about 0.62 s.

2026-11-30. Research only: nothing was built, and Stellaris was not started. The question: the owner keeps the five
mods that each cost more than 3% of script time. What can be built into this project to make the game faster with
them? Changing the mods' own scripts is a later phase; those fixes are listed at the end.

Statements are marked **[E]** for evidence (a number from a log or report, or a file and line) and **[I]** for
inference.

## Inputs

- **The script profile.** Stellaris's built-in `script_profiler`, run for 112 game days on the 61-mod save at
  2260 ([E] `Modded Stellaris Performance Profiler\captures\2260_twenty_minutes\`). It counted 28,626 ms of script,
  255.6 ms per game day, CPU summed over threads, with 2.2% unattributed ([E] `report\report.md`).
  - The full analysis was re-run with every row (`python -m msp analyze ... --top 100000`): 17,157 entry points and
    3,065 scripts.
- **Purity analysis.** A script on top of the profiler's own definition index (`msp.mod_index.build_index`, the same
  read order the report uses) classified every winning scripted trigger of the 61-mod playset (4,073 with a body) by
  what it reads. It then charged the profiler tree's time to the outermost node of each class. Method: *Method* at the
  end.
- **The day.** The unprofiled modded day:
  - 1.456 s wall with this project and 1.529 s without, over 5,475 days;
  - 1.43 to 1.49 s of main-thread CPU per day;
  - 2.2 to 2.5 s of process CPU per day.
  - Source: [E] `research/Modded Benchmark 2026-11-30.md`.
- **The mods' files.** `D:\SteamLibrary\steamapps\workshop\content\281990\<id>`, and the base game.

## Summary

**The script these five mods own is at most 8% of a modded day, and the parts the engine can safely skip are at most
about 4%.** The rest of the modded day is engine work their content makes larger (more planet classes, jobs,
modifiers, megastructures and ships) and the GUI. No CPU sample of the modded game exists yet to rank that work. Taking
one is the first suggestion, because every engine-side proposal below is ranked by inference until it exists.

| # | Suggestion | Removes (profiled script) | Upper bound on the day | Risk | Effort |
|---|---|---|---|---|---|
| 1 | **Sample the modded day** with `tools/hotspot_compare.py` on the 61-mod 2260 save, multithreaded against vanilla | nothing by itself | ranks the remaining ~92% | none | low |
| 2 | **Content-keyed trigger memo:** answer scripted triggers that read only the planet's class or the country's type from a table keyed by that id, everywhere | 3,339 ms, **11.8%** of script ([E]) | ≤ 2.0% ([I]) | low | medium |
| 3 | **Duplicate casus belli potentials:** evaluate structurally identical `potential` blocks once per (country, target) | ~1,350 ms, **4.7%** ([E]) | ≤ 0.8% ([I]) | low to medium | medium to high |
| 4 | **Country-static trigger memo:** the same as 2 for triggers that read only type, ethics, authority, civics and origin, with an epoch bumped when any of those changes | 1,691 ms more, **6.0%** ([E]) | ≤ 1.0% ([I]) | medium | high |
| 5 | **Owned-ship size index:** answer `any_owned_ship = { is_ship_size = X }` from a per-country count | 537 ms, **1.9%** ([E]) | ≤ 0.3% ([I]) | medium | medium |
| 6 | **Triggered pop-group modifiers:** skip re-evaluating a pop group's 60-odd triggered blocks when its inputs did not change, through the existing modifier cascade gate | up to 667 ms, **2.3%** ([E]) | ≤ 0.4% ([I]) | high | high |

Taken together, 2 to 6 remove at most about 7.6 s of the profiled 28.6 s, about 27% of script, which is at most about
4.6% of the day ([I], *Ceilings*). Of the script-side work, only 2 is clearly worth building now:

- it is the largest;
- it needs no invalidation, because the key carries the input;
- it reuses a hook the project already installs (the scripted trigger evaluation, `src/scripted_trigger_cache.cpp`).

## Ceilings

- **Script is at most about a sixth of the modded day.** The profiler's 255.6 ms per day is CPU summed over threads,
  and it includes the profiler's own timer overhead. Against the 1.456 s unprofiled day that is at most 17.6% ([I]: an
  upper bound, because both corrections lower it).
  - The capture's folder is named "twenty minutes". If that was its wall time, a profiled day took about 10.7 s
    against 1.5 s unprofiled ([I]). The overhead is then large, and every ms-per-hit figure here is inflated, most of
    all for cheap triggers called very often.
- **The five mods' own script:** 13,077 ms of 28,626, 45.7% ([E]). That is 116.8 ms per profiled day, **at most 8.0%**
  of the 1.456 s day ([I]). If all five mods' scripts cost nothing, the day would be at most 8% shorter.
- **The safely skippable part** (2 to 6) is about a quarter of all script, **at most about 4.6%** of the day ([I]). The
  real gain is smaller, because unprofiled script is cheaper than profiled script, and a memo hit is not free.
- **This project's current gain** on the modded game is 0.073 s per day (1.05x), about the same absolute saving as on
  vanilla (0.050 s per day, 1.35x on vanilla's shorter day) ([E] the benchmark note). Suggestion 2 alone would add
  about 30 ms per day of profiled time; real time is less ([I]).
- **Where the rest of the day goes is not measured.** On a vanilla save the GUI pass and draw were 52% of the main
  thread and the tick 41% ([E] `research/Modded Hotspots.md`, a vanilla 2271 save). Nothing measures that split on the
  modded save. The five mods add GUI script too, for example Giga's 1,023 `button_effects`, but the costly GUI line in
  the profile belongs to another mod ([E]).

## The mechanisms

### 2. Content-keyed trigger memo (recommended)

**What is hot.** [E], from the profiler tree, outermost occurrences only:

| Trigger (winning definition) | Reads only | Calls | ms | µs per call |
|---|---|---|---|---|
| `habitable_planet` (Giga's override, `zzz_overwrites.txt`) | planet class | 30,031 | 2,183.7 | 72.7 |
| `is_planet_habitable` (Giga) | planet class | 4,419 | 341.8 | 77.4 |
| `gpm_is_planet_class_habitat` and the other small planet-class checks | planet class | ~78,000 | ~160 | 0.9 to 58 |
| `is_fallen_empire` (base) | country type | 199,239 | 274.0 | 1.38 |
| `gpm_is_country_type_default` (Guilli's) | country type | 448,827 | 255.5 | 0.57 |
| the other country-type checks, Giga's `atw_is_*` stubs (`always = no`) and similar | country type, or constant | ~490,000 | ~315 | 0.5 to 1.1 |
| **All planet-class-pure and country-type-pure triggers** | | 891,436 | **3,338.5** | |

- **Why `habitable_planet` costs 73 µs** [E]. Giga's override is an OR of `habitable_planet_not_urban`, three
  `is_planet_class` checks and `pd_is_planet_class_all`.
  - `habitable_planet_not_urban` is an OR of eleven `giga_is_<type>` triggers, `giga_is_lifeless`, a class check and
    `pd_is_planet_class_all` again.
  - Each `giga_is_<type>` is an OR of `is_planet_class`, Planetary Diversity's `pd_is_<type>` (an OR of about 12
    `is_planet_class` checks: 105,948 hits for 8,829 calls) and an `atw_is_<type>` compatibility stub that is
    `always = no` (`giga_planet_class_triggers.txt:158`, `00_giga_compat_overwrite_me.txt:130`).
  - So one call walks about 150 class comparisons and about 40 scripted-trigger calls, every one of which depends only
    on the planet's class.
- **Who pays** [E]. Four decision `potential` checks hold most of the class-pure time:
  - `decision_banish` (base game, 859 ms);
  - Ancient Cache of Technologies' `decision_pmc_service_colonize_package_large` (662 ms),
    `..._terraform_package_large` (401 ms) and `..._terraform_package` (83 ms).
  - Each runs about 11,200 times, about 100 a game day. Through the base `colonizable_planet` trigger they reach
    `habitable_planet`.
  - Then `planet_possible.find_planet` (250 ms), and Giga's megastructure `placement_rules` (about 250 ms over five).
- **What to build.** Extend the existing scripted-trigger hook with a second, permanent table:
  1. At game start, after the database is loaded, classify each scripted trigger template:
     - *class-pure*: its tree holds only `is_planet_class`, `always`, logic (`AND`, `OR`, `NOT`, `NOR`, `NAND`,
       `hidden_trigger`) and calls to other class-pure triggers;
     - *type-pure*: the same with `is_country_type`.

     The tree must be walked in memory, which needs the trigger node layout (recover it beside
     `research/Trigger Node Writer.md`). Alternatively, ship the list offline: the purity script below derives it from
     the playset's files. It must then be checked by name at load, and refused if the files changed.
  2. On a call of a pure template with a planet (or country) scope, read the planet's class id (the country's type id)
     and index a byte table per template: unknown, false or true. Fill it with the engine's own answer the first time.
- **Why it stays correct.**
  - The answer is a function of the key, so a terraform, an awakening or a load needs no invalidation: a new class is
    a new key.
  - The triggers have no side effects and no random rolls; the classification refuses anything else.
  - A load or new game re-runs the classification, because the templates are rebuilt with the database.
  - A scope that is not a planet (or country) goes to the engine, as do saved event targets and parameters, as the
    current cache already does.
- **Race and crash risk: low** [I].
  - The table is per template and per id, written with a relaxed byte store of a value every thread would compute the
    same way.
  - The hook is already installed; the new path reads one id field, which must be recovered and byte-checked like the
    project's other layouts.
  - The failure mode is a wrong id offset, which the start-up check must refuse.
- **Gain.** 3,339 ms of 28,626 is 11.8% of profiled script ([E]). Realistically:
  - most of `habitable_planet`'s and `is_planet_habitable`'s 2.5 s goes;
  - perhaps half of the 0.5 to 1.4 µs calls goes, because the call into the hook is still paid.
  - That is about 2.9 s, about 10% of script and at most 1.7% of the day ([I]).

### 3. Duplicate casus belli potentials

- **What is hot** [E]. Guilli's mod defines 83 relic casus belli (`gpm_casus_belli.txt`, for example
  `cb_gpm_r_power_core`), 166 entry points with their `is_valid`. Each `potential` is evaluated 5,405 times, and
  together they cost 1,369 ms (4.8% of script); their `is_valid` adds 196 ms.
  - All 83 `potential` blocks are the same: the country type, not in a federation with `from`, `is_neighbor_of from`,
    and an intel level.
  - The relic itself is checked only in `is_valid`. For each pair of countries the same block runs 83 times.
- **What to build.** At load, hash each casus belli's `potential` tree structurally, and group equal trees. In the
  engine's loop that evaluates every casus belli for one (country, target) pair, answer later members of a group from
  the first member's result.
- **What SMT must hook.** The casus belli evaluation loop, which is not recovered yet. The per-pair window is short and
  the inputs cannot change inside it, so there is no invalidation.
- **Risk** [I]. Low for correctness:
  - the trees are equal and side-effect free;
  - `potential` blocks have no random rolls, and the hash must refuse any block with one.
  - The risk is in recovering the loop.
- **Gain.** At most about 1,350 ms of profiled script (82 of 83 evaluations), 0.8% of the day ([I]).
- **Mod-side alternative.** Put `from = { has_relic = gpm_r_<x> }` first in each `potential`. That removes most of the
  same cost with no engine work.

### 4. Country-static trigger memo

- **What is hot** [E]. Triggers that read only the country's type, ethics, authority, civics or origin: 1,691 ms beyond
  the type-pure ones. For example:
  - `is_regular_empire` (Giga's override: country type or not gestalt), 184 ms over 69,723 calls;
  - `is_gestalt` 154 ms; `is_machine_empire` 134 ms;
  - `is_spiritualist`, `is_xenophile`, `is_xenophobe`, `is_militarist`, `is_pacifist` and `is_authoritarian`,
    434 ms together;
  - Ethics and Civics Classic's `is_democratic_authority`, 60 ms.
- **What to build.** The same table as in 2, keyed by (template, country id, epoch). The epoch is a counter bumped by
  every change of a country's type, ethics, authority, civics or origin.
- **What SMT must hook.** Those setters, every one of them. A missed setter serves a stale answer for the rest of the
  game, which is why this is ranked below 2 and 3. A per-day key without setter hooks is not safe: an event can change
  a civic and read it back on the same day ([I]).
- **Gain.** 6.0% of profiled script, at most 1.0% of the day ([I]).

### 5. Owned-ship size index

- **What is hot** [E]. Ancient Cache of Technologies' `decision_acot_recall_lumiya` `potential` costs 537 ms for 612
  calls (878 µs each). It walks every owned ship: `owner` → `any_owned_ship` → `is_ship_size`, 1,034,859 checks, about
  1,690 ships per call.
- **What to build.** Recognise the shape `any_owned_ship = { is_ship_size = X }` and answer it from a per-country count
  of ships by size.
- **What SMT must hook.** Ship creation, destruction, transfer and refit, which is fragile ([I]). A cheaper variant
  caches the whole decision `potential` per (decision, scope, day) for `owned_planets_only` decisions. That variant is
  only safe for the player's interface pass, not for effects.
- **Gain** at most 0.3% of the day. The mod-side fix (a country flag set when the Lumiya ship is built) is simpler.

### 6. Triggered pop-group modifiers

- **What is hot** [E]. Ethics and Civics Classic overrides the base game's pop categories:
  - `specialist` 335 ms, `worker` 214 ms, `ruler` 117 ms, about 190 µs per evaluation;
  - each evaluation runs about 64 triggered blocks (116,928 inner evaluations for 1,827 specialist evaluations);
  - they come from its inline scripts `pop_categories/social_classes_triggered_modifiers` (19 blocks) and
    `..._no_happiness` (39), each a `potential` and a `mult` that reads a modifier;
  - `is_enslaved` and the psionic checks repeat across blocks.
- **What to build.** Skip a pop group's re-evaluation when nothing it reads changed. That ties into the existing
  modifier cascade gate and pop-job node batch (`research/Modifier Cascade Gate.md`, `research/Pop Jobs Node Batch.md`).
  The blocks' `mult` values read modifiers, so "unchanged" means the group's whole modifier input, which the cascade
  already tracks as dirty ([I]).
- **Risk: high**, because a missed dependency changes the economy. Ranked last.

### Spreading evaluations across threads

Not recommended for these five mods.

- Their hot entries are decision `potential`s, casus belli and triggered modifiers. The engine runs them inside serial
  passes that the player's interface or the AI reads back at once ([I]).
- The profiler already saw 588 nodes timed across threads ([E] report, *Profiler anomalies*), so the engine does run
  some script in parallel.
- `research/Work Ahead.md` found no engine computation that can run beside the main thread's serial work without racing
  it.

Memoizing removes the work; spreading only moves it.

## Engine cost the profiler does not see

The profiler counts script only. The content these mods add makes engine systems larger, as the table shows. It counts
definitions that win in the playset ([E]), from the same index.

| Kind | Base game | Giga | ECC | ACoT | PD | GPM |
|---|---|---|---|---|---|---|
| planet classes | 13 | 59 | 0 | 14 | **167** | 1 |
| deposits | 421 | 230 | 45 | 40 | 63 | 215 |
| static modifiers | 3,274 | 716 | 140 | 144 | 189 | 632 |
| buildings | 330 | 122 | 172 | 120 | 15 | 6 |
| pop jobs | 277 | 88 | 137 | 89 | 137 | 0 |
| districts | 115 | 162 | 12 | 24 | 0 | 0 |
| zones | 90 | 126 | 33 | 52 | 65 | 2 |
| megastructures | 39 | **853** | 9 | 78 | 1 | 10 |
| component templates | 286 | 284 | 25 | **1,497** | 0 | 5 |
| army types | 39 | 46 | 16 | **354** | 0 | 26 |
| technologies | 514 | 303 | 169 | 773 | 2 | 103 |
| events | 10,016 | 2,225 | 969 | 799 | 63 | 364 |
| decisions | 116 | 93 | 21 | 75 | 37 | 70 |
| casus belli | 43 | 6 | 6 | 2 | 0 | 83 |
| GUI button effects | 2 | 1,023 | 0 | 0 | 0 | 0 |
| base definitions overridden | | 244 | **1,589** | 242 | 58 | 31 |

(GPM is Guilli's Planet Modifiers and Features. The base game's planet-class count is low because many vanilla classes
share one entry per file in the index; it does not change the comparison.)

**How it reaches the engine systems the project maps** [I], except where marked:

- **Habitability and terraforming rules.**
  - PD's 167 planet classes multiply the base game's rules per (species, planet):
    - `CGameRules::IsTerraformingCandidate`, 354 ms with 200,875 hits, and its `Evaluate`, 253 ms;
    - `SpeciesHasUncappedHabitabilityOnPlanet`, 250 ms;
    - `SpeciesCanLiveOnPlanet`, PD's override, 38 ms ([E]).
  - Their trigger parts are covered by suggestion 2 when they reach `habitable_planet`. The engine's own habitability
    maths per (species, planet class) is a further candidate for a table keyed the same way, after the modded sample
    confirms it is hot.
- **The modifier cascade.**
  - GPM's 632 and Giga's 716 static modifiers, the triggered modifiers of ECC's 172 buildings and 137 jobs, and PD's
    137 jobs all feed the planet, colony and pop-group nodes that `modifier_cascade_gate`, `modifier_coalesce` and
    `pop_jobs_node_batch` already batch.
  - More modifiers per node make each rebuild longer. The gate's skip rate on the modded save is not measured; it
    should be read from the sample.
- **Pop jobs and the colony monthly batch.** ECC's and PD's 274 extra jobs widen the job-weight passes:
  - `job.*.weight` and `possible` are in the profile, for example ECC's `job.enforcer.weight` and PD's
    `job.technician.weight`, each about 25 ms ([E]);
  - the engine's assignment loop around them is not profiled. `colony_monthly_batch` and `pop_jobs_node_batch` cover it.
- **Megastructures and the AI.**
  - Giga's 853 megastructures are evaluated by the AI per system: `placement_rules` 299 ms and `ai_weight` 388 ms ([E]).
  - The AI weight cache (`src/ai_weight_cache.*`) already holds answers inside one country's AI update. Whether it
    covers megastructure weights should be checked in the sample before anything is built.
- **Ships and armies.**
  - ACoT's 1,497 component templates and 354 army types make the fleet and army passes and their script larger. For
    example, its army types cost 468 ms over 356 entry points, 462 ms of it in their `potential` checks ([E]).
  - The fleet passes are covered by the fleet caches and `fleet_parallel_grain`.

**What to do there.** Take the modded sample (suggestion 1). Then rank the engine routines that are larger on the
modded save than on vanilla per game day, as `research/Modded Hotspots.md` did for a vanilla save. Every engine-side
proposal above is a candidate, not a ranking, until that sample exists.

## The five mods

### Gigastructural Engineering & More (4.6), 1121692237: 3,605 ms own code, 12.6%

- **Split** [E]:
  - 2,167 ms in its scripts (scripted triggers 1,598 ms; script values 295 ms);
  - about 1,438 ms in its own entry points: megastructures 865 ms, its `resource_table` 353 ms, decisions 304 ms,
    technologies 301 ms, game rules 283 ms and events 279 ms.
- **Hottest scripts** [E]:

  | Script | ms | Hits | µs per hit |
  |---|---|---|---|
  | `is_regular_empire` | 185.8 | 70,180 | 2.65 |
  | `habitable_planet_not_urban` | 156.9 | 34,450 | 4.55 |
  | `script_value.giga_ai_core_territory` | 108.0 | 5,046 | 21.4 |
  | `habitable_planet` | 79.6 | 34,450 | 2.31 |
  | `giga_is_<type>`, 26 triggers | 568 | 444,612 | about 1.3 |
  | `atw_is_<type>` stubs, 11 triggers | 182 | 344,021 | about 0.5 |

- **Hottest entry points** [E]:
  - `resource_table.giga_kilostructures.cost`: 336 ms, 6,629 hits, 51 µs. 93% of that is the table's own cost
    arithmetic, not a trigger.
  - `CGameRules::CanOrbitableRepairShips` (its override): 198 ms, 30,599 hits.
  - `megastructure.planetary_seeder_nexus_0.placement_rules`: 134 ms, 234 hits, 572 µs.
  - `event.giga_tradition.1.immediate`: 94 ms, 33 hits.
- **Why it costs** [E]. Its planet-type triggers wrap PD's and the stubs of mods that are not installed, three levels
  deep, under every habitability check of the game (see 2).
- **Engine side** [I]: suggestion 2 removes the planet-type layers; suggestion 4 covers `is_regular_empire`.

### Ethics and Civics Classic, 1100284147: 2,933 ms own code, 10.2%

- **Split** [E]. Only 534 ms is in its scripts. About 2,400 ms is in the entry points it defines, most of them
  overrides of the base game's:
  pop factions 716 ms, pop categories 667 ms, jobs 534 ms, diplomatic actions 486 ms, decisions 374 ms, policy groups
  342 ms and opinion modifiers 309 ms.
- **Hottest entry points** [E]:

  | Entry point | ms | Hits | µs per hit |
  |---|---|---|---|
  | `pop_category.specialist.triggered_pop_group_modifiers` | 335 | 1,827 | 183 |
  | `decision.decision_market_nomination.ai_weight` | 283 | 554 | 512 |
  | `pop_category.worker.triggered_pop_group_modifiers` | 214 | 1,130 | 190 |
  | `diplomatic_action.action_form_commercial_pact.should_ai_propose` | 208 | 320 | 649 |
  | `diplomatic_action.action_make_rival.possible` | 145 | 110 | 1,318 |
  | `pop_faction.xenoist.demands` | 86 | 108 | 795 |

  - The market nomination weight spends 271 ms in `planet_resource_compare`, 136,962 inner evaluations.
- **Why it costs** [E]: many triggered blocks per pop group (see 6), and AI weights that loop over planets.
- **Engine side** [I]:
  - suggestion 6 for the pop categories;
  - the AI weights (`ai_weight`, `should_ai_propose`) run inside the country AI update. The existing scripted-trigger
    cache already holds repeated trigger answers there; extending its window to whole `ai_weight` blocks per
    (decision, scope) inside one update is a further, low-risk candidate, worth about 0.5 s of profiled script.

### Ancient Cache of Technologies, 1419304439: 2,430 ms own code, 8.5%

- **Split** [E]. 424 ms in its scripts, about 2,007 ms in its own entry points:
  - decisions 2,156 ms by entry point, of which `potential` is 2,123;
  - technologies 650 ms; army types 468 ms; component templates 299 ms.
- **Hottest entry points** [E]:

  | Entry point | ms | Hits | µs per hit |
  |---|---|---|---|
  | `decision.decision_pmc_service_colonize_package_large.potential` | 741 | 11,215 | 66 |
  | `decision.decision_acot_recall_lumiya.potential` | 537 | 612 | 878 |
  | `decision.decision_pmc_service_terraform_package_large.potential` | 469 | 11,213 | 42 |
  | `decision.decision_pmc_service_terraform_package.potential` | 130 | 11,215 | 12 |

- **Why it costs** [E]:
  - The colonise package's `potential` (`acot_planets_decisions.txt:1927`) checks `is_colony`, `space_owner`, a
    country flag, `is_acot_fractured_planet_class` and then the base `colonizable_planet`.
  - 92% of its time is in `colonizable_planet`, which is Giga's and PD's planet-type chain (see 2).
  - The Lumiya recall walks every owned ship (see 5).
- **Engine side** [I]. Suggestion 2 removes about 1.15 s of the three package `potential`s. Suggestion 5, or the mod
  fix, removes the Lumiya recall's 0.54 s.

### Planetary Diversity, 819148835: 2,100 ms own code, 7.3%

- **Split** [E]. 1,674 ms in its scripts, almost all of it the `pd_is_<type>` and `pd_is_planet_class_<group>`
  triggers: 1,618 ms over 20 triggers and 696,254 calls.
- **Hottest scripts** [E]:
  - `pd_is_planet_class_superhabitable` 145 ms, `..._tidally_locked` 142, `..._all` 141 and `..._cave` 141, each about
    68,000 calls at 2.1 µs;
  - `pd_is_planet_class_pd_gaia` 137 ms, 103,501 calls;
  - `pd_is_desert` 105 ms, `pd_is_arid` 102, `pd_is_tropical` 102 and six more at about 97 each, each about 34,000
    calls at about 2.9 µs.
- **Hottest entry points** [E]:
  - `decision.decision_consecrated_worlds.potential` (its override): 162 ms, 11,216 hits;
  - `CGameRules::SpeciesCanLiveOnPlanet` (its override): 38 ms.
- **Why it costs** [E]. Each trigger is an OR of about 12 `is_planet_class` checks (`pd_scripted_triggers.txt:55`), and
  Giga's and the base game's habitability triggers call them for every planet.
- **Engine side** [I]. Suggestion 2 removes nearly all of it: every one of these triggers is planet-class-pure.

### Guilli's Planet Modifiers and Features, 865040033: 2,009 ms own code, 7.0%

- **Split** [E]. 341 ms in its scripts, about 1,667 ms in its own entry points: casus belli 1,564 ms (83 casus belli,
  166 entry points, 587,806 hits) and decisions 193 ms.
- **Hottest** [E]:

  | Row | ms | Hits | µs per hit |
  |---|---|---|---|
  | the 83 `cb_gpm_r_*` `potential` checks together | 1,369 | 5,405 each | about 3.3 |
  | `gpm_is_country_type_default` (a single `is_country_type = default`) | 256 | 448,827 | 0.57 |
  | `arc_site.gpm_precursor_generic_digsite.visible` | 79 | 1,638 | 48 |

- **Why it costs** [E]: the casus belli duplication (see 3), and a one-line wrapper trigger called 449,000 times.
- **Engine side** [I]:
  - suggestion 3 for the casus belli;
  - suggestion 2 for the wrapper. Most of its 0.57 µs is the call itself, so the memo saves only part of it.

## Mod-script fixes for the later phase

Each is a small change in the mod's own files, listed with what it removes ([E] for the cost, [I] for the fix):

- **Guilli's: relic casus belli.** Move `from = { has_relic = gpm_r_<x> }` from `is_valid` to the top of each
  `potential` (`gpm_casus_belli.txt`). Up to about 1.3 s of 1.4 s.
- **Guilli's: the type wrapper.** Replace `gpm_is_country_type_default = yes` with `is_country_type = default` at its
  call sites (or inline it). About 0.25 s of call overhead.
- **Giga: drop the stubs from the planet-type triggers.** The `giga_is_<type>` triggers call `atw_is_<type>` stubs
  that are `always = no` when the other mod is absent. About 0.18 s of stub calls (344,021).
- **Giga: one class list.** `habitable_planet` and `habitable_planet_not_urban` call `pd_is_planet_class_all` twice per
  evaluation. Both could be one flat `is_planet_class` list generated for the installed mods. Up to about 2 s, the same
  time suggestion 2 removes on the engine side.
- **ACoT: decision `potential`s.** Test the country flag before anything planet-wide (the colonise and terraform
  packages already do, but the flag holds for the whole empire's scope), and gate the Lumiya recall on a flag set when
  the ship exists instead of walking every ship. About 0.5 s for Lumiya.
- **ECC: pop categories.** Merge triggered blocks with the same `potential` (for example the two `is_enslaved` blocks)
  and order cheap checks first. Part of 0.67 s.
- **ECC: market nomination weight.** Its `planet_resource_compare` evaluates 136,962 inner checks for 554 weights;
  compute the compared value once per country (a script value) instead of per planet. Up to 0.27 s.

## Method

- **Profiler rows**: `python -m msp analyze --logs captures\2260_twenty_minutes\logs --dlc-load <dlc_load_61.json>
  --days 112 --top 100000 --out <scratch>`, run from the profiler project. Totals check passed.
- **Purity**: a scratch script imports `msp.mod_index.build_index` and `msp.profile_log.parse_tree`.
  1. For every scripted trigger it takes the winning definition, in the game's read order, and tokenises its block.
  2. A trigger is class-pure when every leaf is `is_planet_class` or `always` (logic containers and `optimize_memory`
     allowed) or a call `= yes`/`= no` of another class-pure trigger; type-pure likewise with `is_country_type`, and
     country-static with type, ethics, authority, civics and origin.
  3. Results: 421 class-pure, 198 type-pure, 381 country-static.
  4. Time is the subtree sum of the profiler's self times under the outermost node of each set, so nested calls are
     counted once.
- **Content counts**: the same index, counting the definitions that win per kind and mod, and the base-game
  definitions each mod overrides.
- **The day**: `research/Modded Benchmark 2026-11-30.md` (same mod list and save year).
