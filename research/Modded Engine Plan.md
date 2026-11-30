# Engine-only estimate and plan for modded games

2026-11-30. The question: how much faster can the 61-mod game get from engine changes alone, with every mod left as
it is, and which improvements should be built to get there? Reasoning only: no new samples were taken, Stellaris was
not started, and the saves were only read. It builds on `research/Modded Mods Study.md`, which covers the script side.

**[E]** marks evidence: a measurement, a count from a save or a file, or a file and line. **[I]** marks inference.

## Result

**Realistic: about 1.06 s per modded game day, against today's 1.456 s, so 1.37× faster than today and 1.44× faster
than vanilla Stellaris (1.529 s).** The best case is about 0.62 s (2.3× faster than today). Two levers carry most of it:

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

## 4. The estimate

Today's modded day is 1.456 s ([E]). The savings in the plan:

| Improvement | Realistic | Best case |
|---|---|---|
| 1. GUI passes per slow day | 0.20 | 0.36 |
| 2. Ship-side modifier gating | 0.06 | 0.15 |
| 3. Micro update serial work | 0.05 | 0.20 |
| 4. Per-fleet daily pre-pass | 0.04 | 0.08 |
| 5. `ships_monthly` on | 0.02 | 0.04 |
| 6 to 9. Script-side ideas | 0.03 | 0.07 |
| **Total saved** | **0.40** | **0.90** |
| **Modded day after the plan** | **1.456 − 0.40 = 1.06 s** | **about 0.62 s** (the plain sum would give 0.56 s; see below) |
| Faster than today | 1.37× | 2.3× |
| Faster than vanilla (1.529 s) | 1.44× | 2.5× |

**Why the best case is 0.62 s, not 0.56 s.**
- The best-case sum assumes every part's high end at once. That cannot all hold: the ships remainder and the GUI
  range share the same 1.43 s, so a large GUI saving means a smaller ships part to save from.
- Taking the GUI high end (0.36 s) leaves at most about 0.6 s of ships work, from which items 2 to 5 save at most
  about 0.4 s. With the script ideas that is about 0.83 s saved, about **0.62 s per day**.

**The pessimistic floor.** Only item 1's low end (0.11 s) and the script ideas' low end (0.03 s): about **1.31 s per
day, 1.11× faster than today**.

**Where the uncertainty sits.**
- The realistic figure stands mostly on items 1 and 2, which are cheap and low-risk.
- Item 1's share depends on what one GUI pass costs on this save (28 to 45 ms). That is the widest input after the
  ships remainder.
- Items 3 and 4 depend on how much of the ship work is serial, which no measurement here gives.

## 5. Order of work

1. **Item 1**, the GUI budget as a setting. It is the largest, cheapest and safest saving, and it changes only how
   often the screen refreshes at the fastest speed.
2. **Item 2**, the fleet-level gate sites from `--candidates`, reviewed one by one.
3. **Item 5**, after its validation run.
4. **Item 6**, the content-keyed memo, on the existing scripted-trigger hook.
5. **Items 3 and 4**, the recoveries, ranked by what items 1 and 2 leave.
6. **Items 7 to 9**.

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
