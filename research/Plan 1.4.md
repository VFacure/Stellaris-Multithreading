# Plan of 2026-12-02

2026-12-02. The merged plan for the next development builds, from four research lanes:

- the complexity work: lowering the order of game operations (a development note, not in the repository);
- combat on threads, reopened;
- the per-ship fast path (F1);
- the on-screen stutter;
- fleet upkeep per ship (`research/private/Plan 1.4 - lane logistics.md`);
- the galaxy level of detail.

Marks: **[E]** evidence, **[I]** inference. **SIM** marks a change to what the game simulates: every SIM item ships off
by default, as its own setting.

**The direction** (the owner): big fleets should be cheap, not forbidden, and the way there is to "reduce the O()
coefficient of many game operations". The fleet ceiling stays as a safety net.

**The unit.** Every figure is for the owner's 61-mod game at 2260: 16,841 ships, about 13.4 s per game month with the 2026-12-02 build.
One million main-thread cycles a day is about 9.0 ms a month.

## Ranked

| # | Item | Order now → after | s per month | Exact or SIM | Risk | State |
|---|---|---|---|---|---|---|
| 1 | Exact integer square root, 58 sites | O(log n) divisions → O(1) | about 0.4 | exact | low | ready to build |
| 2 | Modifier lookup index (both lookups) | O(m) per lookup → O(1) | **0.6 to 0.8**, more with bigger fleets | exact | medium | ready to build |
| 3 | Per-ship fast path (F1) for full, idle warships | skips the serial per-ship update for 34.5% of warships | up to about 0.15 | exact once two routines are proven write-free | medium | proof incomplete; the split capture decides |
| — | On-screen stutter (S0 to S4) | — | not game speed: selection and view-switch hitches | exact | medium | **S0 capture first**, then S1 to S4 by its ranking |
| 4 | Per-fleet precompute in ship movement | O(k²) per fleet → O(k) | about 0.05 with the ceiling | exact if proven | medium | **dropped**: the split shows no fleet-wide part |
| 5 | Cold-region hibernation (`lod_cold_regions`) | — | 0.1 to 0.25 | **SIM**, off by default | low | **built** (A/B pending) |
| 6 | Battles on threads, per system, then a targeting index | O(a×b) → O(a×local b), on threads | 0.5 to 1.0 at war | exact if the capture's data proves it | high | **the capture is built** |
| 7 | Resource table memo | O(ships) → O(distinct inputs) | 0.1 to 0.3 | exact: every input compared, script rules excluded | high | **built**, on by default for categories without triggered rules; 40% hit-rate floor |
| — | A worker-count setting | — | under 0.1 on a 4-core CPU | exact | low | optional |

**Total** [I]: about 1.5 to 2.4 s of the 13.4 s month at peace from items 1, 2, 4 and 5, plus up to 0.15 from F1. During wars, item 6
adds up to 1 s. Every exact item's gain grows with fleet size, unlike a ceiling's.

## Build order

1. **The square root (1).**
   - Mechanical: one generated thunk per site, entered through the project's code patches.
   - Proven exhaustively against the engine's own loop bytes, registers and flags included.
   - The quickest exact win.
2. **The modifier lookup index (2).**
   - The discovery tool lists every writer of the container's array; the index checks the array's identity on every use.
   - It serves planets, pops and countries too, not only ships.
3. **F1** waits for the split capture in step 4, which serves both. If the capture shows the gain: the proof of the two routines, then the build.
   - **The stutter capture S0** can run beside any of these; it needs only a test game and a click script.
4. **The split capture**, then the per-fleet movement precompute (4):
   - the capture says which part of per-ship movement reads the fleet's other ships;
   - the precompute moves that part to once per fleet per tick.
5. **The combat capture runs (6)**: two or three runs until no new routine appears. Then the
   random-number and write-set proofs. Then battles per system on threads under the write-protection net. Then the
   targeting index.
6. **The `lod_cold_regions` A/B (5)**: 220 days on the 61-mod save, on and off. War score and ships lost per empire must
   not differ beyond noise.
7. **The resource table memo (7)**, last: it needs a start-up analysis of each table's script.

## 1. Exact integer square root

From the complexity lane (M2).
- 58 inlined Newton loops (`idiv` per step) in 43 routines, the same on 4.6.1 and 4.6.0.
- On U7 they cost 110 M cycles a day across threads, 47 on the main thread. 97 of the 110 are in per-ship normal
  movement (4.6.1 `0xdb9140`).
- Each loop returns floor(√n) for n ≥ 2; a hardware square root with an integer correction, plus a replay of the last
  iteration, leaves every register and flag as the loop does.
- **Test:** exhaustive below 2^24, 10^8 random values and the edges, each site's bytes against its thunk.

## 2. Modifier lookup index

From the complexity lane (M1) and the fleet upkeep lane (`research/private/Plan 1.4 - lane logistics.md`).
- **Two lookups scan linearly.** The general modifier value lookup (4.6.1 `0x2d3f00`, 4.6.0 `0x2d3750`: 116 M cycles a day, 33 main) and its ship-size sibling below (109 M a day, 53 main).
- **The upkeep link.** The fleet upkeep passes (energy, alloys, trade) spend most of their time in the general lookup, which is why upkeep grows faster than ships.
- **Gain:** together about 225 M cycles a day, 86 on the main thread: **0.6 to 0.8 s a month**.
- **Built first: `modifier_scan` (exact, on by default).** Both lookups find the id four at a time with SSE2 and then
  read, cap and add exactly as the engine does; the paired one still calls the engine's map routine once.
  `tools/modifier_scan.py` requires both listings to equal the reviewed ones on each build. It needs no writer
  analysis and cannot go stale, because it reads the array afresh on every call.
- **The O(1) index is the second step, and is held back until its writer census is done.** An index checked only
  against the array's address and count cannot see an id replaced in place, and an index miss can only be confirmed
  by a full scan. So the index is exact only once every writer of these arrays is listed and hooked. The census is
  the next piece of this item; `modifier_scan` takes most of the gain meanwhile.
- `0xe427f0` (4.6.0 `0xe40d40`) finds a modifier by id with a linear scan of the container's id array.
- Its cost grew with exponent 1.92 against ships between two saves of the same mods (10 → 109 M cycles a day).
- An id → slot index, built when the array changes and checked against the array's address and count, returns the same
  first match in O(1).
- **Test:** the engine's routine against the indexed path over random and mutated containers.

## 3. The per-ship fast path (F1)

From the F1 lane (`research/private/Plan 1.4 - lane F1.md`).
- **How many ships it could serve** [E]: on the 61-mod 2260 save, 4,726 of 13,690 warships (34.5%) are full (hull,
  armour, shields), in an idle fleet with no order, and not in combat.
- **The serial per-ship update** (4.6.1 `0xdb1310`) mostly gates itself already. Its repair core, the upgrade, `0xdc1e80`,
  the low-hull branch and the flag tails each return through the engine's own test for such a ship. Skipping them saves
  little.
- **Two routines are not proven:**
  - the repair and reparations routine (4.6.0 `0xdb1bf0`; 707 functions below it, with random draws and messages);
  - the component loop (4.6.0 `0xdafe00`).
  An exact skip needs both shown to write nothing for a full, idle ship.
- **Nothing is built this round.** The split capture (item 4's capture, sites at `0xdb1310` and its callees) decides:
  - if most of the update's 68 M cycles a day sit in those two routines for full, idle ships, finish the proof and build
    F1, for up to about 0.15 s a month;
  - if most of it sits behind the engine's gates or in damaged ships, drop F1.
- **Note for the proof:** the call-tree walker scans only a routine's first unwind range. Its "no callees" for these
  routines is not evidence; the proof needs the chained ranges.

## 3b. The on-screen stutter

From the stutter lane (`research/private/Plan 1.4 - lane stutter.md`; the full study is a development note, not in the repository). This is about the
hitches when the owner selects a fleet or switches views, not about game speed. Every item is exact: the same assets
and the same layout, only loaded earlier, off the main thread, or spread over frames.

| # | Item | What it changes | Effort | When |
|---|---|---|---|---|
| S0 | **Scripted stutter capture** (a test game) | Nothing. 1 ms main-thread samples during a fixed click script: fleets selected twice each, camera pans, view switches, planets opened two ways | none | **first**: it ranks S1 to S4 |
| S1 | Preload the entities of every ship design and planet class in use, at load and when a design is created, through the engine's own find-or-load getter (4.6.1 `0x1d7c5c0`) | First sight and first selection find meshes, particles and textures loaded | medium | if S0 puts the first clicks under the loaders |
| S2 | Off-thread file read and DDS decode for S1's textures; device creation stays on the main thread | The disk and decode time leaves the main thread | medium | with S1 |
| S3 | Keep the galaxy map's objects and the last few systems' entities resident across view switches | No release and reload on a switch (costs memory) | medium | if S0 shows release and reload |
| S4 | Build the fleet view's per-ship entries a slice per frame, to the same final layout | The selection frame's widget build is spread | high | only if S0 shows the entries dominate |

## 4. Per-fleet precompute in ship movement

From the complexity lane (M3).
- Per-ship movement grew with exponent 1.3 to 1.4 while ships per fleet went from 1.65 to 6.7. That fits a per-ship step
  that reads its fleet: O(k²) per fleet.
- The split capture (4.6.1 `0xdb9140` by call site) names the fleet-wide part. Computing it once per fleet per tick
  gives the same values in O(k).
- **Test:** the fleet kernels' fixture method, fleets of 1 to 200 ships, positions equal tick by tick.
- **The split capture's verdict (2026-12-02): not built.** On a game with the fleet ceiling (the 2026-12-02 build), per-ship movement is
  about 2% of a game day, spread over 4 threads. Its work is constant per ship: straight-line fixed-point arithmetic
  and two small math routines, with no call that walks the fleet's other ships. So there is no O(k²) part to move to
  once per fleet, and the gain would be about 0.05 s a month. The exponent behind this item came from the uncapped
  16,841-ship save. Revisit it only if the ceiling is removed, with the same split on an uncapped save.

## 5. The galaxy level of detail: cold-region hibernation

From the level-of-detail lane. Slice 1 is **built**: `lod_cold_regions`, second word, bit 31, **SIM**, off by default until its
A/B.
- On this engine most work that can take a coarser cadence already has one, per empire (`weekly_ai`, `weekly_jobs`,
  `fleet_hibernate`...). What keeps it daily is "the empire is at war". The level of detail's lever is to narrow that.
- An idle AI ship of an empire at war may sleep, as `fleet_hibernate` lets ships of empires at peace sleep, when its
  fleet sits in a system its own empire owns.
- Enemies arriving start combat, which wakes the ship that tick.
- The player's ships and systems are never touched.
- **Gain:** 0.1 to 0.25 s a month, depending on how many idle ships of empires at war sit at home.
- **Not in this plan:** planet-side level of detail (MTTH events, pop work), AI planning by distance, movement. The
  zero-fleet experiment decides whether planet-side work is worth doing later.

## 6. Battles on threads, reopened

From the combat lane. The blocker was the combat step's unresolved calls and its process-wide state.
**The capture that resolves them is built**:
- `combat_capture`, a logging-only diagnostic, off by default;
- 262 indirect call sites in the 405 routines the step reaches, on both builds;
- `int3` on each, armed only while the step runs; a handler records the target and performs the call;
- writes to the executable's data recorded during the step.

From its data:
- **random numbers:** reachability over the closed set of routines;
- **the write set:** classified per battle, commutative or ordered, the ordered part replayed in the engine's order;
- **process-wide state:** set once around the fork-join.

The write-protection net sends any battle that steps outside the reviewed set back to the serial path. Then a targeting
index per battle cuts O(a×b) to the enemies in range.

## 7. Resource table memo

From the complexity lane (M4).
- Per-ship upkeep and cost tables, 127 M cycles a day across threads, exponent 1.5 to 1.8.
- One evaluation per distinct input set, exact only for tables whose script reads nothing per ship, decided per table at
  start-up.
- High risk; last.
- **Built** (`research/Resource Table Memo.md`): the sample put 85% of the passes in the category modifier step after the
  table and 3.8% in the table script, so the memo sits on the step. Every input the step reads is compared in full, and
  an input whose modifier list could run a category rule's trigger always runs the engine. Off by default until its
  hit rate is measured.

## What this plan does not do

- **The fleet ceiling** stays as it is, a safety net.
- **Movement of fleets that really move** stays daily and exact.
- **Planet-side level of detail** waits for the zero-fleet measurement.
- **Country-pair and pop work** wait for two wider saves (100+ countries, a pop-heavy save) to rank them by the same
  exponent method.
