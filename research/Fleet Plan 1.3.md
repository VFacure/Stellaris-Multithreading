# Fleet plan (2026-12-01)

2026-12-01. Research only: nothing was built, and the game was not started for this note. The evidence is
sampler captures already on disk, static reading of the 4.6.0 and 4.6.1 executables, and read-only counts from saves.

Marks: **[E]** evidence (a measured number, a file and line, or decoded instructions), **[I]** inference.
**SIM** marks a candidate that changes what the game simulates. Every SIM candidate ships off by default, as its own
setting; the player decides.

## Scope

- **In this plan:**
  - idle fleet hibernation (2);
  - the same-design ship stat cache (3);
  - battles on worker threads (4);
  - per-fleet AI cost and merging idle AI fleets (5).
- **Out:** a level of detail for ships on screen. What the player looks at keeps its full cost; only work the player
  cannot see is a candidate.
- **Held for later:** a galaxy level of detail for the simulation (systems far from the player and from any war ticking
  more coarsely). Not researched here.

## The measurement everything below rests on

**The save.** A 61-mod late-game save at 2260 with 14,659 military ships in 494 fleets: the AIs run a mod's hardest AI
difficulty setting, which grants every AI +7,500 naval capacity. A fresh game with the same mods and the setting off
had 1,752 ships in 138 fleets at the same date [E, save counts].

**The sitting.** 220 game days at the fastest speed, this project on (P) and off (A). The main thread's cycles per game
day come from the project's sampler, compared with `tools/hotspot_compare.py` [E].

- P: 0.441 s per day, 1,488 million main-thread cycles per day.
- A: 0.667 s per day, 2,254 million.

**Unit.** At P's pace, **1 million cycles per day costs about 9.0 ms per game month** (0.441 s ÷ 1,488 × 30.44
days). A game month on this save is about 13.4 s.

### The micro update, by routine

The micro update `0x2ee400` (4.6.1 `0x2eea90`) is **655 million cycles per day with the project (44% of the main
thread), 1,007 without**. That is about 5.9 s of the month [E].

| Part | Routine 4.6.0 / 4.6.1 | P | A | s per month (P) | What it is | Hypotheses |
|---|---|---|---|---|---|---|
| Fleet and ship movement | `0xf4cec0` / `0xf4ea20` (call site `0x2eed6d` / `0x2ef3fd`) | 202 | 223 | 1.82 | `fleet_movement.cpp`. Of it: the ship-movement parallel-for's main-thread share `0xf56270` / `0xf57dd0` 132, MIA handling `0xf4f4a0` / `0xf51000` 27, the rest serial per fleet | 2, 5 |
| Combat | `0xbae870` / `0xbb01b0` (site `0x2ee928` / `0x2eefb8`) and `0xdb3c50` / `0xdb5700` (site `0x2eee11` / `0x2ef4a1`) | 96 + 61 = 157 | 58 + 57 | 1.41 | The first runs once per fleet with combat participants (`[fleet+0x810]+0x32c` and `[fleet+0x7b4]`, decoded at `0x2ee8f8..0x2ee928`); the second per active ship, reading the same combat state | 4 |
| Per-ship daily work, main-thread share | `0x2ee100` / `0x2ee790` | 88 | 297 | 0.79 | `gamestate.cpp`: the parallel-for over ships (tasks 101 to 103 of `Fleet Performance.md`), mostly the weapon loop. The project already cut it by 70% | 4, 2 |
| Per-fleet micro step | `0xd75af0` / `0xd774e0` (site `0x2ee9e8` / `0x2ef078`) | 54 | 54 | 0.49 | Every fleet every day, into `fleet.cpp` and `fleet_combat.cpp` | 5, 4 |
| Aura dispatcher | `0xeaaa60` / `0xeac510` | 28 | 43 | 0.25 | Ship and fleet auras | 4 (B5), 2 |
| The micro update's own code | `0x2ee400` | 52 | 65 | 0.47 | Loops over fleets and ships | 2, 5 |
| Interface text and render interleave | `0x346f50`; `0x2e6fb0` | 17 + 19 | 22 + 135 | 0.32 | Frame work inside the tick, not simulation | (frame) |
| Other | | 38 | | 0.34 | | |

**Outside the micro update, per day** [E]:

- the serial per-ship update `0xdaf860` / `0xdb1310` (site `0x2faff8` / `0x2fb798`, repair and more), 68 million,
  0.61 s per month;
- the per-fleet daily routine `0xd76150` / `0xd77b40`, 22 million, 0.20 s;
- the whole AI dispatch `0xc91d10`, 166 million against 236 without the project, 1.5 s, all ministers together.

**Combat across every entry point** [E]. Combat code (`combat_rules.cpp`, `targeting.cpp` and `fleet_combat.cpp`,
each sample counted once) is **219 million cycles a day on the main thread and 119 on the workers, about 2.0 s a
month**. It enters through four paths:

- the per-fleet combat step `0xbae870`: 96;
- the per-fleet micro step into fleet combat (`0xd75af0` → `0xe8c5d0`): 40;
- the serial per-ship update into the combat rules (`0xdd0140` → `0xbad260`): 20;
- the weapon loop in the per-ship parallel work (`0xdb3b03` → `0x727dac` → target selection): 19 main and 25
  workers.

The per-active-ship step `0xdb3cdc` (52) is weapons too and partly overlaps target selection.

Design and component stats are 6 main and 5 workers, and triggered ship modifiers 2.5 and 2.4: **together about
0.07 s a month**.

**Who explains what** [E for the cycles, I for the shares]:

| Hypothesis | Cycles it can act on (main thread) | s per month at stake |
|---|---|---|
| 4. Battles | All combat: 219 main, plus 119 on the workers | about 2.0 |
| 2. Idle fleets | The non-combat share of the per-ship work (about 59), auras (28), the non-combat part of the per-fleet step (14), movement overhead (about 20) and the non-combat serial per-ship update (48), for the 45% of ships that are idle | 0.4 to 0.9 (F1 and F2 together) |
| 3. Same-design stats | Design, component and triggered-modifier work: about 8 main | about 0.07 |
| 5. Per-fleet AI cost | Serial per-fleet movement about 70, the non-combat per-fleet step 14, the per-fleet daily routine 22: about 106, plus part of the AI | 0.2 to 0.4 from merging |
| Not fleet-specific | The micro update's own loops, interface text and render interleave, the rest | about 1.1 |

**The fleets are large, not many** [E, save counts]. From the normal game to the blown-up one, ships grew 8.4× (1,752
→ 14,659) but fleets only 3.6× (138 → 494), 29.7 ships per fleet. The cost is per ship far more than per fleet. That is
why hypothesis 5 ranks low.

**Idle fleets** [E, save counts]. 328 of the 494 military fleets are `move_idle`. **224 fleets with 6,645 ships (45%
of all warships) are idle with no current order**. They sit in 87 systems, and 171 of them share a system with
another idle fleet (34 systems).

## Hypotheses 2 and 5: idle fleets and per-fleet cost

### F1. Exact fast path in the serial per-ship update: **not built, the proof is too large**

- **The plan.** Return at once from the serial per-ship update `0xdaf860` / `0xdb1310` for a ship whose update is a
  provable no-op: out of combat, at its caps, with non-negative regen.
- **What the build found** [E, 4.6.1].
  - The routine calls seven routines (`0xdb1590`, `0x3af400`, `0xde2c90`, `0xdc2600`, `0xdb4710`, `0xdb18b0` and
    `0xdc3930`), about 1,950 instructions. An owner check can tail-jump to `0xdca5e0`.
  - Its repair core `0xdb36a0` alone is 1,062 instructions and about 40 callees. It is not a small add-and-clamp:
    - it reads the repair amounts from nine modifier lookups every day;
    - it tests dates (days since combat);
    - it has a drain path that can destroy the ship.
  - Proving every path a no-op for a full ship, on both builds, is out of reach for this plan.
- **Decision.** Not built as an exact feature. The repair core's cost on idle AI ships is taken by F2, which is a
  setting and is allowed to change the simulation.

### F2. Idle AI fleets sleep (2; **SIM**): **built** (`fleet_hibernate`, second word, bit 29, on by default)

- **What it does.** A ship sleeps on a day when every one of these holds, each by the engine's own state:
  - its fleet is a live fleet (the engine's fleet lookup) and is not in combat (the engine's combat test);
  - its fleet has nothing to move: fleet movement's own early exit tests bit 9 of the fleet's flag word `+0x1268`
    before any work (`0xf50736` / `0xf522ad`), and that bit is clear;
  - the ship is at its hull, armor and shield caps;
  - its owner is an AI empire at peace, on an off day of its week, in single player (`ai_cadence_skip`, the weekly
    AI's predicate).
- **What a sleeping ship skips** (both results are unused by their callers, checked on the instructions):
  - task 101's daily self-update `0xdaf6e0` / `0xdb1190` (regen rates, drive cooldown flags, expired timed entries,
    then experience);
  - the repair core `0xdb1bf0` / `0xdb36a0`, only on the serial update's own call (return `0xdafa4a` / `0xdb14fa`).

  Both run on the owner's weekday, the day the weekly AI plans. So an order the AI gives a sleeping fleet meets ships
  updated that same day.
- **Wakes.** A move, combat, damage or a war breaks one of the conditions, so the ship runs that day. The player's ships
  never sleep: the cadence predicate is false for any country a human controls. The player selecting an AI fleet changes
  nothing visible, because a sleeping ship is at full strength.
- **What can differ, up to six days, on a sleeping AI ship:** a drive cooldown flag or a timed entry that ends on an
  off day ends on the weekday, and a new drain on a full ship starts on the weekday.
- **Gain** [I]. The repair core is serial main-thread work inside the serial update's 68 million. The self-update runs on
  the workers and shortens the per-ship pass the main thread waits on. Six days of seven, for the idle 45% of warships:
  **about 0.1 to 0.25 s per month** on the save above.
  - This is smaller than the plan's 0.4 s. The plan also counted the per-fleet step and auras, which the engine already
    handles (B4, B5) or which would need far larger proofs.
- **Proof.** `tools/fleet_hibernate.py` derives every address and field from both executables and checks that the
  callers ignore both results. `tests/fleet_hibernate_test.cpp` runs on the engine's own bytes:
  - it refuses a changed routine, a wrong return address, a different update and an impossible flag bit;
  - it runs 504 ships through 42 days with daily wake events (a move, a battle, damage and a war);
  - every ship-day must follow the policy exactly, the repair core may sleep only on the engine's call, and every AI
    ship must run at least once a week.
- **Measure in the game.** An A/B on the save above, 220 days with the setting on
  and off, compares military power per AI and ships lost.

### F3. Weekly AI fleet re-evaluation (5): already built

- **Already in the project.** The AI planner, with its fleet ministers, runs weekly for AI empires at peace (`weekly_ai`,
  planner `0x1cb0f70` / `0x1cb8670`). The AI dispatch fell from 236 to 166 million [E].
- **What remains** is AI at war, which plans daily by design. Making that weekly when no hostile is near is **SIM** and
  touches war behaviour. Not proposed here.

### F4. Merge idle AI fleets (5; **SIM**): **not built, the premise does not hold**

- **What the build found** [E]. The engine merges fleets through a player command (`merge_fleets_command`, order
  `FLEETORDER_MERGE`). The AI keeps its ships in fleet templates (`merge_fleet_template`).
- **Why not.**
  - A merge made from outside the AI breaks that mapping, and the AI rebuilds or splits its fleets again: churn, not
    savings.
  - Calling the command from outside the engine's command queue would need its structure and checks recovered, and
    would write a change the game's command log never saw.
  - The gain was at most 0.15 to 0.3 s a month, mostly frame work.
- **Decision.** Not built.

## Hypotheses 3 and 4: same-design stats and battles

**How combat was found.** Every sample of every thread was resolved through the executable's unwind table. The
engine's own assert strings name the source files, and through them the code regions [E]:

| File | 4.6.0 region |
|---|---|
| `combat_rules.cpp` (the per-fleet combat step and the rules) | `0xbab000`–`0xbb0300` |
| `targeting.cpp` (target selection) | `0xbb0300`–`0xbb4000` |
| `fleet_combat.cpp` (fleet-level combat state) | `0xe8b000`–`0xe94800` |
| `ship_design.cpp`, `ship_design_stats.cpp`, `component.cpp` | `0xf2f000`–`0xf33500`, `0xfa0000`–`0xfa3500`, `0x718000`–`0x71e000` |
| `ship_aura.cpp` | `0xea9800`–`0xeac000` |

A sample counts once per region, however deep the region recurses.

| Work, per game day (million cycles) | P main | P workers | A main | A workers | s per month (P, main) |
|---|---:|---:|---:|---:|---:|
| **All combat** | **219** | 119 | 183 | 76 | **1.97** |
| of it: the per-fleet combat step `0xbae870` | 96 | 0 | 58 | 0 | 0.87 |
| of that: target selection `0xbb2270` | 52 | 0 | | | 0.47 |
| the per-fleet micro step into fleet combat `0xd75af0` → `0xe8c5d0` | 40 | 0 | 41 | 0 | 0.36 |
| the serial per-ship update into the combat rules `0xdd0140` → `0xbad260` | 20 | 1 | 23 | 1 | 0.18 |
| the weapon loop into target selection `0x727dac` → `0xbb1590` | 19 | 25 | 14 | 28 | 0.17 |
| **Design and component stats** | 6 | 5 | 16 | 7 | **0.05** |
| **Triggered ship and design modifiers** `0xdb0620` | 2.5 | 2.4 | 3.6 | 2.8 | **0.02** |
| Ship auras `0xeaaa60` (main) and fleet auras `0xeabbc0` | 28 + 6 | 13 | 43 | 11 | 0.31 |

P and A differ in combat (219 against 183) because the two runs fought different battles: battle cost depends on
what happens, not on the project.

### B1. The same-design stat cache (3): **not built**

- **What it would change.** One computed stat block per (design, owner, modifier epoch), shared by every ship of the
  design.
- **What it can remove** [E]: at most the design and component work, about **0.05 s a month**. Per-ship thruster
  modifiers from mods are `triggered_ship_modifiers`, run in `0xdb0620` and already staggered over 10 days by
  `define_tuning`: **0.02 s a month**.
- **Why not.** The cache needs invalidation on every modifier change of the owner, the fleet (admiral, auras), the
  system (storms, terrain) and the ship (damage, experience). That is a lot of risk for 0.07 s.
- **Where same-design sharing is worth doing:** inside combat (B3).

### B2. Battles on worker threads, per system (4): **not built, the proof fails**

> **Not built** (a development note, not in the repository, has the detail). The step reaches about 220 virtual calls a static walk cannot resolve,
> and it saves, sets and restores process-wide state around its body (`0x2a29660` and the log settings' `+0x38`).
> Neither the write set nor the RNG order can be proven, and parallel tasks would race on that state.


- **What it changes.** The per-fleet combat step `0xbae870` / `0xbb01b0` runs from the micro update's loop over fleets
  with combat participants (site `0x2ee928` / `0x2eefb8`), one fleet at a time on the main thread. Fleets in different
  systems fight separate battles. B2 runs each system's group of combat fleets as one worker task, and the main thread
  waits: a fork-join, the pattern the engine already uses for the per-ship pass.
- **Gain** [I]. The step is 96 million, **0.87 s a month** at most. Battles on this save spread over many systems, so
  most of it can overlap: **0.4 to 0.7 s**. One giant battle in one system gains nothing, because a system's fleets
  stay one task.
- **Contracts the build item's discovery tool proves first:**
  1. **Random numbers.** The game's generator is one global stream whose position is saved.
     - If anything reachable from `0xbae870` draws from it, parallel battles would draw in a different order.
     - The engine avoids that for its own per-ship pass by drawing the values in serial order first ("created %d
       random values", `0x2ee100`).
     - Unreachable: B2 is exact. Reachable with a bounded number of draws per battle: B2 uses the same pre-draw
       pattern. Unbounded: B2 is **SIM** and off by default.
  2. **Write set.** Every write reachable from `0xbae870` must land in the fleet, its ships, its combat-participant
     entry, or fleets and ships of the same system.
     - Writes to the owner country (war score, losses, messages, kill counts) and to global containers are recorded
       per task and replayed in the engine's fleet order after the join.
     - `0xbae870` calls a synchronisation routine (`0x21da1b4`) and the combat-map routine `0x2ee000` that
       `combat_skip_empty` already reviewed. Both need a decision.
  3. **Order.** A task's fleets run in the engine's own order. Tasks touch disjoint systems, so their relative order
     cannot change a result once 1 and 2 hold.
- **Safety net.** Each system's task runs under the project's write-protection net (`country_safety_net`, as in
  `ships_monthly`). A task that touches anything outside its system is discarded and redone serially, so a missed
  write costs speed, not correctness.
- **Sites, 4.6.0 / 4.6.1:**
  - the step: `0xbae870` / `0xbb01b0`;
  - its call site: `0x2ee928` / `0x2eefb8`;
  - the micro update: `0x2ee400` / `0x2eea90`;
  - target selection under it: `0xbb2270` / `0xbb3bb0`.
- **Invalidation.** None: nothing is kept between ticks.
- **Test.**
  - A fixture world with battles in several systems runs the engine's step, serial against grouped, for 300 ticks.
    Every ship's hull, armour, shields and target, and every combat entry, must be equal byte for byte; with the RNG
    reachable, so must the generator's position after each tick.
  - Mutations: two tasks sharing a fleet, a write outside the system, a different draw order. Each must be caught.
  - In game: 220 days on and off. Ships lost per empire and war score must be equal when B2 is exact.

### B3. Target candidate lists shared per tick (4, and the useful form of 3): **not built, the contract fails**

> **Not built.** Candidacy is checked against the firing ship (`0x730ba0` takes the
> weapon, the shooter and the target), and a weapon keeps its current target while it is valid. So the key must hold the
> ship, and lists are rebuilt only on retargeting. Capture 1 below would show whether a per-ship form is worth building.


- **What it changes.** Target selection runs per weapon:
  - on the workers from the weapon loop (`0x727dac` → `0xbb1590` / `0xbb2ed0`);
  - on the main thread inside the per-fleet step (`0xbb2270` / `0xbb3bb0`).

  Ships of one design in one fleet, against the same enemies in the same tick, build the same candidate list. B3 keeps
  that list per (fleet, weapon class, enemy-set epoch) for the tick. Each weapon still picks its own target from it,
  with the engine's own pick and random value.
- **Gain** [I]. Target selection is 77 million on the main thread and 92 on the workers; the list-building share is not
  measured. If it is half, the main thread saves about 35 million, and the workers about as much, which shortens the
  per-ship pass the main thread waits on: **0.2 to 0.5 s a month**.
- **Contract.** The list must depend only on the weapon class data (range, targeting flags), the firing ship's place
  in the formation, and the enemy set. If it depends on the individual ship's position, the key adds the ship, and
  sharing shrinks to ships with many weapons of a class. The discovery tool decides which key the instructions allow.
- **Invalidation.** Per tick by construction: the key holds the tick, and the enemy-set epoch changes when a ship joins,
  leaves or dies.
- **Exact:** the pick and its random value are unchanged; only the list is reused.
- **Test.** A fixture battle with mixed designs and ranges, 300 ticks: every weapon's target equals the engine's every
  tick. Mutations: a key without the weapon class, a key without the epoch, a stale list across ticks.

### B4. Fleets out of combat skip the fleet combat state: **dropped, the proof failed**

- **The idea.** The per-fleet micro step `0xd75af0` / `0xd774e0` runs for every fleet every day and spends 40 million
  in fleet combat (`0xe8c5d0` / `0xe8e080`), with or without the project. The inference was that most of it is an
  engagement check for fleets out of combat, which a per-system "no hostiles" bit could answer.
- **What the code does** [E, 4.6.1]. The per-fleet step calls fleet combat with `this` = the fleet's combat component
  (`fleet+0x798`), unless flag bits 5 or 21 of `fleet+0x1268` are set, or the fleet is moving. Fleet combat then:
  - prunes its list of engaged fleets (`+0x10`, count `+0x1c`);
  - **returns at once** when the fleet has no combat participants (`fleet+0x32c`, the test at `0xe8e173`) or the list
    is empty, to the epilogue `0xe8e8f8`;
  - only a fleet in combat reaches the formation and positioning work below the gate.
- **What the samples say** [E]. Fleet combat's samples, split by the address inside it, on the save above (4.6.0, gate
  `0xe8c6c3`):

  | | P | A |
  |---|---:|---:|
  | Prune and early exit (fleets out of combat) | 0.7 | 0.4 |
  | Below the gate (fleets in combat) | 39.5 | 40.2 |

  The engine already skips fleets out of combat: they cost 0.7 million a day, about 0.006 s a month. The 40 million
  are battle work, mostly the call at `0xe8e1c8` (`0xe8e920`, 14.5 million) and the formation sums at `0xe8e31d`.
  That work belongs to B2 and is counted there.
- **Decision.** Not built: nothing to skip.

### B5. Ship auras per system on the workers: **dropped, the premise was wrong**

- **The idea.** The aura dispatcher `0xeaaa60` / `0xeac510` costs 28 million on the main thread with the project, 43
  without. The inference was that ship auras run there serially, and could run per system on the workers.
- **What the samples say** [E], under the dispatcher on the main thread (P; A in brackets):
  - 7.7 million [5.0] is the main thread doing its own share of the fleet aura parallel-for
    (`0x1cf2880` → `0xeabbc0`);
  - 5.4 million [12.1] is the main thread **waiting** for that parallel-for's workers in the engine's join, `0x171920`,
    a `pause` spin on the task's state;
  - about 15 million [25] is serial: the dispatcher itself (3.5), the per-fleet apply that writes the result into each
    fleet (`0xd9d9a0` and its neighbours, `fleet+0x131c`, 7.7), `0xeac4e0` (2.9) and `0xeac980` (0.9).
- **The ship auras themselves already run on the workers** (`SShipAuraUpdater`, `Fleet Performance.md` task 112): they
  do not appear on the main thread at all.
- **What is left to move** is the serial apply, at most 15 million, about 0.13 s a month before thread overhead. It
  writes fleet state one fleet at a time. A new hook and its proof for under 0.1 s is not worth the risk.
- **Decision.** Not built.

## Ranked plan

Ranked by exactness first, then by gain for the proof's size. Seconds are per game month on the save above, about
13.4 s a month with the project today [I unless measured].

| # | Candidate | s per month | SIM | Risk | Order of work |
|---|---|---|---|---|---|
| 1 | **F2** Idle AI fleets sleep (`fleet_hibernate`) | 0.1 to 0.25 | **SIM**, on by default (AI ships only) | medium | **Built on 2026-12-02** |
| 2 | **B2** Battles on worker threads, per system | 0.4 to 0.7 | — | — | **Not built:** the proof fails |
| 3 | **B3** Target candidate lists shared per tick | 0.2 to 0.5 | — | — | **Not built:** the key must hold the firing ship |
| — | **F1** Exact fast path in the serial per-ship update | 0.2 to 0.4 | | | **Not built:** about 3,000 instructions to prove |
| — | **F4** Merge idle AI fleets | 0.15 to 0.3 | | | **Not built:** the AI's fleet templates undo a merge |
| — | **F3** Weekly AI fleet re-evaluation | already built (`weekly_ai`) | | | Nothing new in this plan |
| — | **B1** Same-design stat cache | 0.07 | | | Not built: measured too small |
| — | **B4** Fleets out of combat skip the fleet combat state | 0.006 | | | Dropped: the engine already skips them |
| — | **B5** Ship auras per system on the workers | under 0.13 | | | Dropped: auras are already parallel |

**What the 2026-12-02 build ships** [I]: one new feature, F2, about 0.1 to 0.25 s of the 13.4 s month on the save above. Every exact candidate fell on its proof or its premise:

- B2 and B3: virtual calls, global state, and candidates that depend on the firing ship;
- B4 and B5: the engine already skips fleets out of combat, and already runs auras on the workers;
- F1: about 3,000 instructions to prove.

Combat stays the largest target (about 2 s a month); a development note (not in the repository) records what a
later attempt needs.

**What the plan does not touch** [E]. Movement is the largest single block (202 million, 1.8 s a month). The engine
already returns early for idle ships and fleets (`Fleet Performance.md`, row 8), so the remainder is ships that are
really moving. Making that cheaper changes movement itself, and is left for a separate study.

## Captures that would settle what is inferred

To be taken in the next run on the 61-mod save at the fastest speed. They read work only and change nothing in the
game:

1. **The sampler with split sites** (4.6.1):
   - `0xbb01b0` (the per-fleet combat step);
   - `0xe8e080` (fleet combat);
   - `0xbb3bb0` and `0xbb2ed0` (target selection);
   - `0xeac510` (the aura dispatcher: its serial apply and its join wait);
   - `0xdb1310` (the serial per-ship update);
   - `0xd774e0` (the per-fleet micro step);
   - `0x1cb8670` (the AI planner).

   It gives B3's list-building share, fleet combat's in-combat split for B2, F1's split between repair and the
   rest, and the AI's cost per minister.
2. **Battles and idle fleets over time.** At each autosave:
   - the fleets with combat participants and how many systems they are in, which is B2's real parallelism;
   - the idle fleets and their ships, which shows whether the 45% holds through wars.

   If most combat sits in one system at a time, B2's gain falls toward zero and B3 moves up.
