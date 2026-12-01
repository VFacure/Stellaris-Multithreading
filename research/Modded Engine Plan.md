# Engine-only estimate and plan for modded games

2026-11-30. The question: how much faster can the 61-mod game get from engine changes alone, with every mod left as
it is, and which improvements should be built to get there? Reasoning only: no new samples were taken, Stellaris was
not started, and the saves were only read. It builds on `research/Modded Mods Study.md`, which covers the script side.

**[E]** marks evidence: a measurement, a count from a save or a file, or a file and line. **[I]** marks inference.

## Result

> **Measured (sitting of 2026-11-30, 220 game days on the 61-mod save, sampler on both steps).**
>
> The sample refutes the plan's breakdown below, which was made before any sample.
>
> - **Most of the modded day is one engine loop: the ethics repair in `CCountry::DailyUpdate`.**
>   - Phase 12 of the country update sums a country's ethic points. When they exceed `ETHOS_MAX_POINTS`, it calls
>     `0x48b8f0` (`ethic.cpp`).
>   - That routine re-weighs every ethic through script (`0x490230`, into the trigger evaluator `0x3db240`). It draws a
>     random number, adds or removes an ethic, and recounts. It repeats until the points equal the maximum, or 1,000
>     times.
>   - It costs **3,040 million main-thread cycles per game day, 64% of the day (about 0.90 s of 1.403 s)**. Vanilla
>     Stellaris spends 2,884 million on the same save, so this project does not cause it.
>   - Ethics and Civics Classic sets `ETHOS_MAX_POINTS = 5` (`common/defines/ethic_rebuild_defines.txt:2`); the base
>     game uses 3. The script profiler never saw this time: its 255.6 ms per day counted only named entry points.
> - **The GUI is small:** 1.77 to 1.93 passes per day (the new counter), about 0.09 s.
> - **Ships and fleets are small:** the micro update is 0.18 s, fleet movement 0.07 s.
>
> The new realistic figure is **about 0.61 s per day (2.3× faster than today's measured 1.403 s)**, and the best case
> **about 0.36 s**. Both rest on one improvement: bounding the ethics repair loop (section 5). The rest of this Result
> and sections 1 to 3 are kept as the pre-sample reasoning; sections 4 to 6 are rewritten from the measurement.

*Before the sample:* **Realistic: about 1.06 s per modded game day, against today's 1.456 s, so 1.37× faster than
today and 1.44× faster than vanilla Stellaris (1.529 s).** The best case is about 0.62 s (2.3× faster than today). Two
levers carry most of it:

- **The GUI on slow days, the largest and cheapest lever.** At the fastest speed, a modded day of 1.456 s reaches
  the GUI about 6 to 10 times, because `frame_day_batch` stops batching after 100 ms. Limiting that to two GUI
  passes per game day saves 0.11 to 0.36 s per day ([I]).
- **Work that grows with military ships, the largest share of the day.** The modded save holds 14,659 military
  ships against 1,552 in a late vanilla game of the same galaxy size, 9.4×. Its main thread costs 10.3× as much per
  day, while its colonies, pops and jobs grow only 1.0× to 1.75×. Most of the modded day is per-ship and per-fleet
  serial work ([I]).

The script these mods run is the smaller part, about 6 to 14% of the day. The script-side ideas of the study add
0.03 to 0.07 s.

## 1. What the saves hold

All counts are read from the gamestates ([E]). The two vanilla saves are the project's own benchmark saves, in the
same Small 400-star galaxy with 10 AI empires.

| | Vanilla 2271 | Vanilla 2352 | Modded 2260 | Modded ÷ vanilla 2352 |
|---|---|---|---|---|
| Main thread per day, with this project | 0.107 s | 0.139 s | 1.43 s | **10.3×** |
| Gamestate | 24 MB | 31 MB | 95 MB | 3.1× |
| Countries | 34 | 34 | 54 | 1.6× |
| Colonies | 79 | 156 | 160 | 1.0× |
| Pop groups / pops (sum of sizes) | 356 / 130,707 | 618 / 219,210 | 567 / 383,352 | 0.9× / 1.75× |
| Jobs | 2,047 | 3,775 | 5,263 | 1.4× |
| Buildings | 778 | 1,034 | 1,359 | 1.3× |
| Armies | 686 | 1,229 | 1,671 | 1.4× |
| **Military ships** | 1,064 | 1,552 | **14,659** | **9.4×** |
| Military fleets (median ships per fleet) | 84 | 117 (6) | 494 (24) | 4.2× |
| All ships / all fleets | 3,304 / 2,012 | 4,026 / 2,236 | 16,841 / 2,513 | 4.2× / 1.1× |
| Components per military ship | 3.9 | 5.0 | 4.7 | 0.9× |
| Military stations (components each) | 9 (23) | | 40 (55) | |
| Ship designs | 1,913 | 1,959 | 7,043 | 3.6× |
| Megastructures | 12 | 19 | 95 | 5.0× |
| Ambient objects (drawn map objects) | 33 | 85 | 4,039 | 48× |
| Planet classes in use | 35 | | 105 | |

Main-thread times are from `research/Modded Hotspots.md` (2271), `research/Sitting 2026-11-28.md` (2352) and
`research/Modded Benchmark 2026-11-30.md` (modded).

- **The parallel share shrank** [E]. Vanilla 2352 uses 0.368 s of process CPU for 0.139 s on the main thread, about
  2.6 cores. The modded game uses 2.18 s for 1.43 s, about 1.5. The growth is mostly serial main-thread work ([I]).
- **The ships are spread evenly** [E]: the largest fleet has 128, the top ten hold 8% of the ships. The micro
  update's parallel-for, one fleet per chunk (`fleet_parallel_grain`), has no single doomstack holding it back.

## 2. The modded day, by part

The model:

- Start from vanilla's measured split on the 2271 save with this project: the GUI pass and draw 52%, the micro update
  18% (fleet movement 6.3%), `CGameState::DailyUpdate` 17%, the AI's main-thread share 4.6% and the monthly update
  2.1% ([E] Modded Hotspots).
- At 0.107 s per day and 367 million cycles, the main thread runs at about 3.4 GHz, so a vanilla GUI pass (two per
  day under `tick_batch`, 190 million cycles) is about 28 ms ([I] from [E]).
- Scale each part by the inputs it works on (section 1), then check the sum against the measured 1.43 s.

| Part | How it was estimated | Seconds per day | Share |
|---|---|---|---|
| **GUI pass and draw** | Passes per day: with 10 ticks a day averaging 146 ms, almost every tick exceeds `frame_day_batch`'s 100 ms budget (`src/frame_day_batch.cpp:85`), so 6 to 10 passes, under `render_cap`'s 10 frames a second. Per pass: 28 ms (vanilla) to 45 ms, allowing for 1.1× fleets and 48× ambient objects on the map. | 0.17 to 0.45 | 12 to 31% |
| **Script** (all of it, on the main thread) | Profiled 0.256 s per day, CPU summed over threads ([E]). Divided by the profiler's own overhead (1.3 to 2.5×), 85 to 100% of it on the main thread. Overlaps the rows below, where it is excluded. | 0.09 to 0.20 | 6 to 14% |
| **Pops, jobs, colony modifiers and the economy** | Vanilla 2271 daily plus monthly about 20 ms; 2352 about twice that (2× colonies); the modded game 1.4 to 2× again (1.75× pops, 1.4× jobs, about 1.5× more static modifiers per node). | 0.05 to 0.10 | 3 to 7% |
| **The AI and the per-country serial update** | AI main-thread share 4.9 ms, the country serial loop (`Serial Targets.md` #1); ×1.6 countries, ×2 to 4 for content (3.6× ship designs, 853 Giga megastructure options, more technologies). | 0.05 to 0.11 | 3 to 8% |
| **Pathfinding and the rest** | Path caches already cover AI paths; 1.1× fleets. | 0.01 to 0.05 | 1 to 3% |
| **Ships and fleets** (movement, combat, ship and fleet modifier nodes, per-fleet daily and monthly serial work, upkeep) | The remainder of 1.43 s. Bottom-up check: vanilla's micro update is 19.8 ms for 1,064 military ships, 18.6 µs per ship per day; ×14,659 ships is 0.27 s before modifier nodes and serial fleet work, which adds 0.1 to 0.3 s. | **0.52 to 1.06** | **36 to 74%** |
| **Sum** | Each row's low with the remainder's high, and the reverse. | 1.43 | |

Every row is [I] except the inputs marked in section 1.

- The ships-and-fleets row is a remainder, so its range carries the others' uncertainty.
- It is the only part whose input grows about as much as the day: 9.4× military ships against 10.3× the main thread.
- The bottom-up check (0.37 to 0.57 s) reaches the low end of the remainder.

## 3. The improvements, ranked

Ranked by expected seconds saved per day. Each builds on what the project already maps.

| # | Improvement | Saves per day | Risk | Effort |
|---|---|---|---|---|
| 1 | GUI passes per slow day | 0.11 to 0.36 s | low | low |
| 2 | Ship-side modifier gating | 0.03 to 0.15 s | medium | low to medium |
| 3 | Combat and micro update serial work | 0 to 0.20 s | medium to high | high |
| 4 | Per-fleet daily pre-pass | 0.02 to 0.08 s | medium | high |
| 5 | `ships_monthly` on | 0.01 to 0.04 s | medium | low |
| 6 | Content-keyed trigger memo | 0.01 to 0.03 s | low | medium |
| 7 | Country-static memo | 0.006 to 0.02 s | medium | high |
| 8 | Duplicate casus belli potentials | 0.004 to 0.012 s | low to medium | medium to high |
| 9 | AI weights per update | 0.003 to 0.01 s | low | low |

### 1. Limit GUI passes on slow days

- **Hooks:** `frame_day_batch` (`src/frame_day_batch.cpp`), which already decides when a frame stops running ticks.
  Its stop rule `elapsed_ms < budget_ms` with `budget_ms` = 100 becomes: keep batching until the day boundary, or
  until a longer budget has passed. For example, at most two GUI passes per game day, at least one every 750 ms. Make
  the budget a setting.
- **Why it stays correct:** the simulation runs the same ticks in the same order, only with fewer GUI passes between
  them. This is the feature's own argument, already tested in `tests/frame_day_batch_test.cpp`: AI commands still run
  before the next batch, and every day still reaches the GUI.
- **What the player sees:** at the fastest speed on a slow modded day, the screen and the outliner refresh about 1.4
  times a second instead of 7. The player's commands wait up to that long. Slower speeds and the paused game are
  unchanged.
- **Risk:** low; it is one rule in a tested hook. **Effort:** low.
- **Saves:** 4 to 8 passes per day at 28 to 45 ms, **0.11 to 0.36 s per day** ([I]).

### 2. Ship-side modifier gating

- **Hooks:** `modifier_cascade_gate` and `modifier_coalesce`. The gate holds a country's invalidation, rebuilds the
  node, and cascades only when its content changed. On this save a country's node has hundreds of fleet and ship
  children: 14,659 military ships under 11 regular empires.
  - Add the fleet-level invalidation sites to the gate's manifest. "Adding one is a manifest entry and no code", and
    `tools/modifier_cascade_gate.py --candidates` lists them.
  - Extend `modifier_coalesce` (one rebuild per day for AI countries) to fleet nodes.
- **Why it stays correct:** the gate's content comparison is unchanged and already tested: entries, parent records
  and source-name hashes, compared as sets. A child is skipped only when what it can read is identical.
- **Risk:** medium, because each new site needs review. **Effort:** low to medium.
- **Saves:** a share of the ship modifier rebuilds. Each rebuild merges the parent's entries, about 1.5× more static
  modifiers with these mods, and re-runs triggered ship modifiers such as Real Space's thruster blocks (240 ms
  profiled). Estimated **0.03 to 0.15 s per day** ([I]).

### 3. Recover the micro update's serial work for ships

- **Hooks:** the micro update `0x2ee400`, already partly parallel (`fleet_parallel_grain`, `combat_no_copy`,
  `combat_skip_empty`). Its serial phases (combat resolution, damage, destruction, and the fleet movement routine
  `0xf4cec0` with its MIA handling) are not recovered. `Modded Hotspots.md` ranks movement as the next item.
- **Why it would stay correct:** only by the same split the project uses elsewhere. Pure per-ship calculation in
  parallel, then a serial replay of messages, random draws and object creation or destruction (`Serial Targets.md`).
- **Risk:** medium to high. **Effort:** high.
- **Saves:** **0 to 0.20 s per day** ([I]). The range is wide because the serial share of this part is unknown.

### 4. Per-fleet daily pre-pass

- **Hooks:** the per-fleet daily loop `0x2fb270..0x2fb327` (`Serial Targets.md` #2). A parallel pre-pass decides which
  fleets need any action today (MIA timers, hostile presence); the serial pass runs only those.
- **Why it stays correct:** the pre-pass only reads, and a fleet with nothing to do takes no branch in the engine
  either.
- **Risk:** medium. **Effort:** high, because the 467 KB subtree needs recovering.
- **Saves:** 2,513 fleets a day, most with nothing to do: **0.02 to 0.08 s per day** ([I]).

### 5. Turn on `ships_monthly` for modded games

- **Hooks:** already built and tested standalone, off by default until a validation run (`FEATURES.md`). The monthly
  per-fleet work (naval capacity, design upgrades, bioship growth) runs on the safety net, one run per fleet.
- **Why it stays correct:** as documented for the feature. Naval-capacity sums are per country; design upgrades stay
  serial.
- **Risk:** medium, until the one validation run the feature waits for. **Effort:** low.
- **Saves:** 14,659 ships once a month: **0.01 to 0.04 s per day** ([I]).

### 6 to 9. The script-side ideas of the study

| # | Improvement | Profiled script removed | Real seconds per day ([I]) | Risk | Effort |
|---|---|---|---|---|---|
| 6 | Content-keyed trigger memo (planet class, country type) on the existing scripted-trigger hook | 3.3 s of 28.6, 11.8% | 0.01 to 0.03 | low | medium |
| 7 | Country-static memo with setter epochs | 1.7 s, 6.0% | 0.006 to 0.02 | medium | high |
| 8 | Duplicate casus belli potentials | 1.35 s, 4.7% | 0.004 to 0.012 | low to medium | medium to high |
| 9 | Whole `ai_weight` blocks kept for one country's AI update, on the existing window | about 0.5 s | 0.003 to 0.01 | low | low |

The real seconds divide the profiled seconds by 112 days and by the profiler's overhead (1.3 to 2.5×). Hooks and
correctness arguments are in `research/Modded Mods Study.md`.

### Not on the list

- **Fewer ships.** The 14,659 military ships are the mods' content (naval capacity), and an engine-only change must
  not alter what the game simulates.
- **More threads for the AI.** It is already parallel. The AI weight cache measured no gain at its main site on the
  vanilla save (`Modded Hotspots.md`, row 5).

## 4. The estimate (measured)

**The measured day.** Today's modded day is **1.403 s** with this project (step P) and 1.583 s without (step A), over the
same 220 game days ([E]). The earlier 1.456 s came from the 15-year benchmark.

The main thread runs 4,730 million cycles per game day; 1 million cycles is about 0.30 ms of the day. Section 6 has
every row. The parts:

| Part | Million cycles per day | Share | Seconds of the day |
|---|---|---|---|
| **Ethics repair loop** (`0x48b8f0`, called at `0x7bec8b`) | **3,040** | **64%** | **0.90** |
| The rest of `CGameState::DailyUpdate` | 609 | 13% | 0.18 |
| Micro update `0x2ee400` (fleet movement 232) | 608 | 13% | 0.18 |
| GUI pass and draw (about 1.85 passes per day) | 305 | 6% | 0.09 |
| AI dispatch `0xc91d10` | 192 | 4% | 0.06 |
| Monthly update `0x2fcfc0` | 95 | 2% | 0.03 |

The rows overlap a little at the edges (the AI and monthly calls sit inside the tick), so they add to slightly more than
the day.

**The savings.**

| Improvement | Realistic | Best case | Floor |
|---|---|---|---|
| A. Bound the ethics repair loop (section 5) | 0.72 (80% of 0.90) | 0.88 (98%) | 0.27 (30%) |
| B. Content-keyed trigger memo (old item 6; scripted-trigger evaluation 639 million cycles, 0.19 s) | 0.02 | 0.03 | 0.02 |
| C. Micro update serial work and fleet movement (old item 3) | 0.02 | 0.07 | 0 |
| D. GUI: one pass per day instead of about 1.85 (old item 1) | 0.02 | 0.04 | 0 |
| E. AI weights per update (old item 9) | 0.01 | 0.02 | 0 |
| **Total saved** | **0.79** | **1.04** | **0.29** |
| **Modded day after the plan** | **1.403 − 0.79 = 0.61 s** | **1.403 − 1.04 = 0.36 s** | **1.11 s** |
| Faster than today (1.403 s) | 2.3× | 3.9× | 1.26× |
| Faster than vanilla (1.583 s) | 2.6× | 4.4× | 1.43× |

**Why A's range is so wide.** The sample measures the loop's total but not its shape ([I] below).
- If a few countries a day run all 1,000 passes without reaching the cap, a pass limit removes nearly all of it. Then
  the realistic and best cases hold. The total suggests this: 0.9 s a day is about three runs of 1,000 passes, if a
  pass weighs some thirty ethics at about 10 µs each.
- If many countries converge in a few passes each, only keeping the weights between passes helps. Then the floor holds.
- The observer in section 5 settles this in one sitting.

**Dropped by the measurement.**
- Ship-side modifier gating: rebuild 6 and cascade 3.5 million cycles, under 0.1%.
- The per-fleet daily pre-pass: 29 million, 0.6%.
- `ships_monthly`: the whole monthly update is 95 million.

## 5. Order of work (measured)

1. **Bound the ethics repair loop.** The measured basis: 3,040 million cycles a day, 64% of the main thread; 2,884 in
   vanilla on the same save.
   - **Built, in a general form: the feature `spam_guard` (`research/Spam Guard.md`).** It replaces steps 1 and 2 below:
     - A country whose repair runs 64 passes in a day without reaching the cap is cut to 2 passes a day.
     - At its budget, the recount returns the cap, which ends the loop through the engine's own exit.
     - Its 30-day line in `stellaris_mt.log` carries the calls, passes, trips and cuts.
   - **Step 1, an observer.** Hook `0x48b8f0` and count, per game day: the calls (countries over the cap), the passes
     per call (the down-counter that starts at 1,000, from `0x48b939`), and whether each call ended with the points
     at the cap. Write one line every 30 days to `stellaris_mt.log`, like the GUI pass counter. Behaviour unchanged.
   - **Step 2, a pass limit as a setting.** Patch the limit `mov eax, 0x3e8` at `0x48b939` to a small number (for
     example 20), byte-checked like the project's other code patches.
     - Why it stays correct: the engine itself stops at its limit and keeps the ethics the last pass left; a smaller
       limit stops in the same way, earlier. A country that would have reached the cap between pass 20 and pass 1,000 reaches it on a later
       day instead. Each pass already draws a random number and moves one ethic, so the daily outcome is already
       random.
     - Risk: low to medium, only for countries that converge slowly. The observer shows how many there are.
   - **Step 3, if the observer shows convergence.** Keep each ethic's weight (`0x490230`) between passes of one call,
     recomputing only what the moved ethic changes. This needs the weight's inputs recovered first; risk medium.
2. **The content-keyed trigger memo** (old item 6), on the existing scripted-trigger hook: 0.02 to 0.03 s.
3. **Micro update serial work and fleet movement** `0xf4cec0` (old item 3): 0.07 s at most.
4. **One GUI pass per day** (old item 1): about 0.04 s at most. A setting at most, as section 6 says.
5. **AI weights per update** (old item 9).

**For the later, mod-side phase.** The loop runs because a country's ethic points exceed Ethics and Civics Classic's
`ETHOS_MAX_POINTS = 5` and the repair cannot settle. Telling the mod's authors (with this measurement) may fix it at
the source.

## 6. What the sample must settle

The estimate above rests on inference. One modded sitting with the project's own sampler settles it.

Cycle figures are main-thread cycles per game day at about 3.4 GHz: 0.1 s is about 340 million. "Realistic" and "best"
are the plan's two cases from section 4. Addresses are for 4.6.0 (`6b23d65a…`), from the maps cited in each row.

| Row | The question (where, and what the plan expects) | If lower | If higher |
|---|---|---|---|
| **Ships and fleets remainder** | What is the main thread's inclusive time per day under the micro update `0x2ee400` (tick call site `0x2eed6d` for fleet movement `0xf4cec0`, `0x2eed72` for `0xeaaa60`), the per-fleet daily loop `0x2fb270..0x2fb327` (`0xd76150`), the ship monthly work `0xd76bb0`/`0xd76470` and the modifier flush `0x2a6460`, together? Realistic 0.52 to 0.8 s (1.8 to 2.7 billion cycles); best case up to 1.06 s. | Below 0.4 s: the day is elsewhere (GUI, script or the AI). Items 2 to 5 drop in rank; read the top exclusive functions for the real owner. | Above 0.9 s: items 2 to 5 rise, and item 3's recovery comes before item 2. |
| **GUI pass: count and cost** | How many GUI passes run per game day, and what does one cost: the per-frame slot `0xa321e0` (call site `0x3ced5f`), the GUI updates `0x1dbecc0` (`0x3ce9c0`) and `0x1bffe20` (`0x3ceeed`), and the draw slot `+0xa8` (`0x3cf4a5`) under the idler frame `0x3ce320`? Expected 6 to 10 passes at 28 to 45 ms: 0.17 to 0.45 s (0.6 to 1.5 billion cycles). | Under 4 passes or under 0.15 s: item 1 saves under 0.1 s and moves below item 2. | Over 0.45 s: item 1's best case holds, and its budget should be two passes a day or fewer. |
| **1. GUI budget** | The same rows: GUI cycles per day divided by passes per day. Realistic saving 0.20 s (6 of 8 passes); best 0.36 s. | If a pass is cheaper than 25 ms, keep the 100 ms budget and make it only a setting. | Build it first, as planned. |
| **2. Ship-side modifier gating** | What is the main thread's time in the node rebuild `0x2d1270` and the cascade `0x2d18c0`, and how much of it is under fleet and ship nodes (callers of the per-child invalidation `0x2d2bd0`)? Realistic rebuild time 0.2 s, of which a quarter to a half skippable; best 0.4 s. | Under 0.1 s: drop item 2 to after item 5. | Over 0.3 s: add the fleet sites first, then review a per-ship site. |
| **3. Micro update serial work** | How much of `0x2ee400`'s main-thread time is outside its parallel-for (the main thread's own exclusive cycles in the micro update and the combat routines, against the workers' cycles in the same functions)? Realistic 0.1 to 0.2 s serial; best 0.4 s. | Under 0.05 s: drop item 3. | Over 0.2 s: recover it before item 4. |
| **4. Per-fleet daily pre-pass** | What is the inclusive time of `0xd76150` under the loop `0x2fb270`? Realistic 0.06 s; best 0.12 s. | Under 0.03 s: drop item 4. | Over 0.1 s: recover it next. |
| **5. `ships_monthly`** | What is `CGameState::MonthlyUpdate` `0x2fcfc0`'s time under `0xd76bb0` and `0xd76470`, averaged per day? Realistic 0.03 s; best 0.06 s. A month-boundary spike of about 30 times that should show in the per-day timing (`result.json`). | Under 0.01 s per day: leave it off. | Validate and turn it on. |
| **6. Content-keyed memo** | What is the main thread's inclusive time under the scripted-trigger evaluation `0x1af2f60` (manifest `scripted_trigger_cache`)? The plan expects the whole script share at 0.09 to 0.20 s and item 6 at 12% of it. | Under 0.08 s of script: drop items 6 to 9 below every engine item. | Over 0.25 s: items 6 to 9 rise; build item 6 before item 4. |
| **7. Country-static memo** | The same evaluation row. Expected about half of item 6. | Same as item 6. | Same as item 6. |
| **8. Duplicate casus belli** | Not visible by address until the casus belli loop is recovered. Use the script profiler's casus belli category instead: 1,564 ms profiled for Guilli's in the 2260 capture. | | |
| **9. AI weights** | The AI dispatch `0xc91d10`'s main-thread share. Expected 0.02 to 0.05 s with the country serial update `0x7bdd90`. | Under 0.02 s: drop item 9. | Over 0.1 s: widen the AI window to whole `ai_weight` blocks. |

**How to take it.**

- **The sitting:** one run of the kit, `tools\owner_sitting.ps1 -Save <modded_2260.sav> -Steps B,A -WarmupDays 5
  -ProfileDays 220 -SampleSeconds 300 -SampleIntervalMs 20`, on the 61-mod playset.
  - Step B is this project with the release defaults; step A is vanilla. The same save, at the fastest speed.
  - At about 1.46 s per day, 300 s covers about 205 game days and about 15,000 main-thread samples. A 2% share is then
    within about ±0.3 percentage points. Shorter windows leave items 5 and 7 to 9 inside the noise.
- **One small addition before it:** a counter in `frame_day_batch` (rounds and GUI passes per game day, written to the
  DLL's log). It answers the GUI pass count directly; the sampler gives cycles, not counts.
- **The comparison:** `python tools\hotspot_compare.py --modded <step_B> --vanilla <step_A> --output <report.json>
  --sites 0x3ce320,0x2ecf40,0x2ee400,0xa321e0,0x2f8660,0x2fcfc0,0x2fb270,0x2a6460,0x1af2f60 --top 60`.
  - The sites split the frame, the tick, the micro update, the per-frame slot, the daily update, the monthly update,
    the fleet loop, the modifier flush and the scripted-trigger evaluation into their call sites.
  - Each row above is one line of that report, or a sum of a few.
- **For the third column of section 1:** run the same comparison against the vanilla 2352 save's steps from
  `owner_sitting_2026-11-28_1942/` (its `step_A` and `step_B` hold sampler captures). That checks the ships-against-day scaling on two vanilla
  sizes instead of one.

### 6.1 Measured (sitting of 2026-11-30)

The source: `research/private/4_6_0_6b23d65a/owner_sitting_2026-11-30_2222/` (not in git).
- Step P is this project's player install of `build-merged`; step A is vanilla. 220 game days from 2260.02.03, at the
  fastest speed.
- The comparison is `hotspots_P_vs_A.json`, with the section's command and sites. `hotspots_P_vs_A_country.json` splits
  the country update's path.
- The main thread: 4,730 million cycles per day (P) against 5,265 (A).

| Row | Measured (P; vanilla A in brackets) | Expected | Verdict | Done |
|---|---|---|---|---|
| **Ships and fleets remainder** | Micro update `0x2ee400` 608 (955), of which fleet movement `0xf4cec0` 232 (229) and `0xeaaa60` 41. Per-fleet daily `0xd76150` 29 (27). Monthly update 95 (122). Modifier flush not on the main thread. About 760 million in total, **0.23 s** | 0.52 to 1.06 s | **Failed** (lower) | Below 0.4 s: the day is elsewhere. It is the ethics repair loop (section 4). Items 2 to 5 drop. |
| **GUI pass: count and cost** | 1.77 to 1.93 passes per day (the counter), at most 2. GUI and draw under the idler frame: about 305 million (per-frame slot 128, draw 121, the two GUI updates 50), **0.09 s**, about 49 ms a pass | 6 to 10 passes, 0.17 to 0.45 s | **Failed** (lower; the count is far below, the cost per pass is above) | Under 0.15 s: item 1 moves below the others. |
| **1. GUI budget** | Passes already about 1.85 a day: one pass a day saves at most about 0.04 s | 0.20 s | **Failed** | Keep the 100 ms budget; a setting at most. |
| **2. Ship-side modifier gating** | Rebuild `0x2d1270` 6.0, cascade `0x2d18c0` 3.5 | Rebuild about 0.2 s | **Failed** | Under 0.1 s: dropped. |
| **3. Micro update serial work** | The micro update's main-thread time is 608 million, 0.18 s, of which 62 is its own and 232 fleet movement | 0.1 to 0.2 s serial | **Partly held** (at the low end) | Kept, behind the ethics loop and the memo. |
| **4. Per-fleet daily pre-pass** | `0xd76150` 29 million, 0.009 s | 0.06 s | **Failed** | Under 0.03 s: dropped. |
| **5. `ships_monthly`** | The whole monthly update is 95 million (0.03 s); `0xd76bb0` and `0xd76470` are not in the top 2,000 functions | 0.03 s | **Failed** (lower) | Under 0.01 s a day: left off. |
| **6. Content-keyed memo** | The scripted-trigger evaluation `0x1af2f60` is 639 million (588), **0.19 s**. But the trigger evaluator `0x3db240` is 2,594 million, 55%, almost all inside the ethics loop | Script 0.09 to 0.20 s | **Held** for scripted triggers. **Failed** for script as a whole, which is 55% of the day through one engine loop | Kept as item B. The loop comes first. |
| **7. Country-static memo** | Same row as 6 | About half of 6 | Held, small | Kept behind B. |
| **8. Duplicate casus belli** | Not visible by address (the loop is not recovered) | Via the script profiler | Not read | Unchanged: 1,564 profiled ms. |
| **9. AI weights** | AI dispatch `0xc91d10` 192 million (275), 0.06 s | 0.02 to 0.05 s | **Held** (slightly above) | Under 0.1 s: the window is not widened. Kept as item E. |
| **New: the ethics repair loop** | Call site `0x7bec8b` in `CCountry::DailyUpdate`: **3,040 million (2,884), 64%**. Under it, the ethic weight `0x490230` (`0x48bbd5`: 2,510; `0x48ba66`: 521) and the trigger evaluator | Not in the plan | **New** | First in section 5. |

Every figure in the table is [E] from the comparison report, except where it says otherwise.
- **The row the samples cannot read:** how many countries enter the loop each day, and how many passes each runs. The
  sampler gives time, not counts. The observer in section 5, step 1, reads it.
- **The ethics routine shows under other addresses.** The sampler's unwinder lists its body as `0x48b94e` and the
  weight's as `0x4902d6`: the code past each routine's first unwind range. The routine itself starts at `0x48b8f0`.
  The project's static call map counted only its first 94 bytes, which is why it called the routine a pure leaf.
