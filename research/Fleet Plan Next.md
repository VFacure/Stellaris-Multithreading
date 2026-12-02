# Plan for 1.4: lower the order of the engine's fleet operations

2026-12-02. Research only: nothing was built, and the game was not started for this note. The evidence is sampler
captures already on disk, entity counts read from the sampled saves, and static reading of the 4.6.0 and 4.6.1
executables.

Marks: **[E]** evidence (a measured number, a file and line, or decoded instructions); **[I]** inference.
**SIM** marks a change to what the game simulates.

## The direction

The fleet ceiling stays as a safety net, but big fleets should be cheap, not forbidden. So this plan looks for the
engine operations whose cost grows faster than the number of things they work on, or that redo per-ship work that
could be shared, and for each one asks:

- the cheaper order that gives exactly the same result (an index, an incremental update, a cache with exact
  invalidation);
- what it removes, in seconds per game month on the owner's modded game.

## Method: how each routine's cost grows with ship count

**Two sampled saves isolate ship count** [E, the project's sampler at the fastest speed, this project on, same 61
mods, same build 4.6.0; counts read from the saves]:

| Save | Ships | Fleets | Countries | Pop groups | s per day | Main-thread M cycles/day |
|---|---:|---:|---:|---:|---:|---:|
| U8: a fresh game at 2275 | 4,963 | 3,005 | 62 | 848 | 0.304 | 1,014 |
| U7: the owner's game at 2260 | **16,841** | 2,515 | 59 | 770 | 0.441 | 1,488 |

- Everything except ships is about equal; ships are 3.39 times as many.
- For each routine, the scaling exponent is log(cost ratio) / log(3.39), on all threads together:
  - 1 means linear in ships;
  - about 2 means quadratic.
- The unit is the 1.3 plan's: on U7, **1 million main-thread cycles a day is about 9.0 ms of a 13.4 s game month**.

**Results** [E], in M cycles a day (all threads; main thread in brackets):

| Routine (4.6.0 / 4.6.1) | U8 | U7 | Exponent | What it is |
|---|---:|---:|---:|---|
| Micro update `0x2ee400` / `0x2eea90` | 186 | 655 | 1.03 | ships, fleets, combat, every tick |
| Per-ship movement `0xdb7e80` / `0xdb9930` | 42 | 223 (98) | **1.38** | the ship movement parallel-for's body |
| ...its normal movement `0xdb7690` / `0xdb9140` | 34 | 172 (75) | **1.31** | ships out of combat |
| **Modifier value lookup `0xe40d40` / `0xe427f0`** | 10 | 109 (53) | **1.92** | see M1 |
| Resource table evaluation, two passes (`0x17ede00` / `0x17f1bc0`, `0x1810540` / `0x1813c60`) | 18 | 127 (22) | **1.5 to 1.8** | per-ship upkeep and cost tables, see M4 |
| Combat targeting (`0xbb2270`, `0xbb1590`) | 0 | 170 | (battles) | only U7 was at war during its window |
| The daily update `0x2f8660` | 327 | 420 | 0.20 | barely grows with ships |

**Three operations grow faster than ships:** the modifier lookup, the resource tables and per-ship movement. Combat
cost follows the battles, which follow the wars, so its exponent is not meaningful here.

## M1. Modifier value lookup: from a linear scan to an index (exact; the largest order cut)

**What runs** [E, 4.6.0 `0xe40d40`].
- The routine is called with a modifier container (from the object's virtual getter) and a modifier id.
- It walks the container's id array (`+0x10`, count `+0x1c`) one by one until it finds the id. If it is absent, it
  maps the id through a hash table held by its first argument (`0xe43130`) and scans again for the mapped id.
- It is called per ship, by:
  - the ship's regeneration modifiers (`0xdcadb0` / `0xdcc860`);
  - combat (`0xbb7310` / `0xbb8c50`);
  - the ship update (`0xdbb5f0` / `0xdbd0a0`);
  - more callers beyond these three.

**Its order.**
- Each call is O(m), m being the modifiers on the object; the total is O(ships × lookups per ship × m).
- The two scan loops hold 61 of its 108 M cycles on U7 (`0xe40d84`–`0xe40d91` and `0xe40db1`–`0xe40dbe`) [E].
- m is long on this game: the 61 mods add hundreds of static modifiers, and the owner's AIs carry a difficulty modifier
  with several entries (`Fleet Blowup 2026-12-01.md`). That is why it grows faster than ships: more ships each
  carrying longer lists.

**The cheaper order.** O(1) per lookup.
- A per-container index from modifier id to slot, built when the container's array changes and checked against the
  array's address and count on every use. A stale index is never used.
- The lookup returns the same slot the scan would: the first match, the order the scan walks.

**Gain** [E/I]: the scans' 61 M cycles a day fall to near zero. About half of that is on the main thread, **about 0.3
s a month**, and it shortens the parallel passes the main thread waits on. It grows with fleet size: twice the ships,
about four times the saving.

**Test.**
- The engine's routine at its RVA (the relocated harness), against the indexed path, over random containers (sizes 0
  to 2,000, duplicate ids, absent ids, ids only found through the hash map).
- Then mutated containers (an entry appended, removed or replaced between calls): every answer must be equal.

**Risk.** Medium. The index must hook every writer of the container's array, or it must check the array's identity on
every use. The tool lists the writers (the container's add, remove and clear routines).

## M2. Exact integer square root (exact; a constant-factor cut in 58 places)

**What runs** [E].
- Per-ship normal movement's three hottest instructions are inside inlined integer square roots: Newton's method
  started at n/2, with a 64-bit `idiv` per iteration; for 64-bit squared distances that is about 20 iterations [I].
- The executable holds **58** such loops in **43** routines, the same count on 4.6.1. They are found by their exact
  instruction shape:

  `cqo ; idiv X ; add rax, X ; cqo ; sub rax, rdx ; sar rax, 1 ; mov X, rax ; cmp rax, P ; jl`
- On U7 they cost **110 M cycles a day (47 main)**:

  | Loop (4.6.0) | Routine | M cycles/day |
  |---|---|---:|
  | `0xdb7a22` | per-ship normal movement | 43 |
  | `0xdb7d82` | per-ship normal movement | 28 |
  | `0xdb7ae0` | per-ship normal movement | 27 |
  | the rest, in 7 routines | | 12 |

**The cheaper order.** Each loop computes floor(√n) for n ≥ 2 (and passes n ≤ 1 through).
- That is because Newton's method from n/2 stops at the first non-decrease. A hardware square root with an integer
  correction gives the same value in a few cycles.
- Replaying the loop's last iteration once leaves every register and flag exactly as the loop leaves them.
- Mechanism: a generated thunk per site, entered by the project's code patches, each with its own register map read
  from the instructions.

**Gain** [E]: about 95% of 110 M cycles. **About 0.4 s a month** on the main thread's own share, plus shorter
parallel passes. It grows linearly with moving ships.

**Test.** Exhaustive over n < 2^24, then 10^8 random 64-bit n and the edges (0, 1, 2, 3, perfect squares and their
neighbours, 2^62, 2^63 − 1). Each site's own bytes against its thunk; the result, every register and the flags must be
equal.

## M3. Per-ship movement inside large fleets (exact if proven; order O(k²) per fleet → O(k))

**Evidence** [E].
- Per-ship movement grows with exponent 1.3 to 1.4, faster than ships. Over the same saves, ships per fleet went from
  1.65 to 6.7.
- A per-ship step that looks at its fleet (its formation slot, its neighbours, the fleet's centre) costs O(k) for a
  fleet of k ships, so O(k²) per fleet. That fits.
- The routine: per tick, every ship copies its transform (`+0xab0`…`+0xaf0` → `+0x12d0`…). Unless flag bits 5 or 8 of
  `+0x510` are set, a ship in combat goes to combat movement (`0xdb4dc0`, 34 M) and any other ship to normal movement
  (`0xdb7690`, 172 M). Normal movement computes distances (M2's square roots), calls the fixed-point helpers
  `0x1cfca40` and `0x1cfc990` and normalises through `0x3e0d30`.

**What to prove first.** Which part of normal movement reads the fleet's other ships. The capture below splits it by
call site; static reading continues from `0xdb7800` (its first chained chunk).

**The cheaper order.** Per-fleet values computed once per fleet per tick, before the ship pass, and read by each ship:
for example the formation centre and the slot table. That is O(k) per fleet, with the same values.

**Gain** [I]: the super-linear part of 172 M, which is 50 to 100 M at this fleet size: **0.2 to 0.5 s a month**,
growing with fleet size.

**Test.** The fleet kernels' fixture method (`fleet_kernels.py`): the engine's per-ship routine on a fixture fleet of
1 to 200 ships. Positions and orientations must be equal tick by tick, with and without the per-fleet precompute.

## M4. Resource tables evaluated per ship (exact only with a proven key)

**What runs** [E].
- Every economy update evaluates each ship's upkeep and cost resource tables: per-ship upkeep `0x17ccb70` /
  `0x17cfd00` → `0x17ede00` / `0x17f1bc0`, and a second pass on the workers through `0x1810540` / `0x1813c60`.
- Each table is the ship size's `resource_table` script; mods add their own (Gigastructures' `giga_kilostructures`
  cost is one).
- On U7 this is **127 M cycles a day, 22 on the main thread**, exponent 1.5 to 1.8. Part of the excess is M1's lookups
  made inside it.

**The cheaper order.** O(ships) → O(distinct inputs): one evaluation per (table, ship size, design, owner,
owner-modifier epoch) per economy update.

**Exactness.** Exact only if a table's script reads nothing per ship.
- Some do: triggers on the ship's own modifiers, its fleet or its location. A static pass over each loaded table at
  start-up decides it, using the profiler's mod index to read the scripts.
- Tables that read per-ship state stay per ship.
- That is a contract per table, proven at start-up, not assumed.

**Gain** [I]: most of 127 M on the workers, which shortens the economy's parallel pass; **0.1 to 0.3 s a month** on the
main thread, more with more ships of one design.

**Risk.** High: script analysis. Rank it after M1 to M3.

## M5. Combat targeting: ships × targets (reopened, through a runtime trace)

**Its order** [E].
- In a battle each weapon chooses among the enemy ships, so a battle costs O(a × b) per tick for sides of a and b
  ships.
- On U7, target selection is 170 M a day: `0xbb2270` / `0xbb3bb0` under the per-fleet step, and `0xbb1590` /
  `0xbb2ed0` from the weapon loop.

**Why the 1.3 attempt stopped** (`Combat Threads.md`):
- about 220 virtual calls a static walk cannot resolve;
- a flag (`0x2a29660`) and a log setting saved and restored around the step.

**The trace that reopens it.** A diagnostic setting, off by default, for one sitting:

1. For every indirect call site in the call tree of the per-fleet combat step (`0xbb01b0`) and of target selection
   (`0xbb3bb0`, `0xbb2ed0`), the project's mid-routine hooks record (site, target) into a per-thread table. The
   discovery tool lists the sites: about 220.
2. The tables are written to a private `.jsonl` every 30 game days and at exit.
3. The run: the U7 save, at war, 60 game days at the fastest speed, plus one fresh war save so the list does not
   depend on one game's ships and mods.

The observed targets become a reviewed list. Each is then mapped like any routine: writes, random numbers, script. In
the parallel build, a site that calls a target outside the list sends that battle back to the serial path. An unseen
target costs speed, never correctness.

**The cheaper order** once the targets are known. A spatial index per battle, built once per tick: enemy ships
bucketed by position cell. Each weapon reads only the cells within its range: O(a × b) → O(a × (b in range)). Exact if
the engine's own range test is applied to the bucketed candidates in the engine's order.

**Gain** [I]: combat is 2.0 s a month on this save at war (the 1.3 plan's measurement). Targeting is the larger half,
so up to **0.5 to 1.0 s a month** while wars run; nothing at peace.

## M6. Order problems outside fleets (for the same release)

- **Country pairs.** The AI's work for every pair of countries (opinion, threat, rules): the project already caches it
  per day (`opinion_cache`, `ai_threat_day_cache`, `rule_cache`, `ai_weight_cache`).
  - These saves have 41 to 62 countries, too narrow a range to measure an exponent.
  - The capture below (a save with 100+ countries) settles which pair loops remain.
- **Pops × jobs and modifier cascades.**
  - Covered so far by `pop_jobs_single_pass`, `pop_jobs_node_batch`, `modifier_cascade_gate`, `modifier_coalesce` and
    `colony_monthly_batch`.
  - The daily update grows with exponent 0.20 against ships here.
  - A pop-heavy save (two to three times U8's pop groups) is needed to rank what is left.
- **M1 applies far beyond ships.** The same lookup pattern serves the modifiers of planets, pops and countries. Its
  index, once built, serves every caller in the engine.

## Smaller exact items

- **More worker threads.** The engine runs the main thread and 3 workers on this 4-core, 8-thread CPU. The workers are
  about 49% busy [E]. More workers would sit on hyper-threads, so it gains little here: under 0.1 s a month. On a 6- or
  8-core CPU it would be more, so it is worth a setting.
- **Per-ship daily work and auras** (1.3's areas). Nothing exact is left beyond M1 to M3: the per-ship parallel update
  is mostly the weapon loop (M5), and the auras are already parallel (`Fleet Plan 1.3.md`, B5).

## Ranked

| # | Candidate | Order now → after | s per month on U7 | Exact | Risk |
|---|---|---|---|---|---|
| 1 | M2 exact integer square root, 58 sites | O(log n) divisions → O(1), constant cut | about 0.4 | yes | low (mechanical, exhaustively testable) |
| 2 | M1 modifier lookup index | O(m) → O(1) per lookup | about 0.3, growing with fleet size | yes | medium (every writer of the array) |
| 3 | M3 per-fleet precompute in ship movement | O(k²) → O(k) per fleet | 0.2 to 0.5 | if proven | medium |
| 4 | M5 combat targeting index, after the trace | O(a×b) → O(a×local b) | 0.5 to 1.0 at war | if proven | high |
| 5 | M4 resource table memo | O(ships) → O(distinct inputs) | 0.1 to 0.3 | per table, proven at start-up | high |
| — | Worker count setting | — | under 0.1 here | yes | low |

**Total** [I]: about **1.0 to 1.5 s of the 13.4 s month at peace** (M1 to M4). With M5, during wars, up to 2.5 s. Each
item's gain grows with fleet size, unlike a ceiling's.

## Captures that would settle what is inferred

All read-only, at the fastest speed, nothing changed in the game:

1. **The sampler with split sites** on U7 (4.6.1): per-ship normal movement `0xdb9140`, the modifier lookup `0xe427f0`
   and its callers, the resource table pass `0x17f1bc0`. It confirms M3's per-fleet part and M1's callers.
2. **The combat trace** (M5), one sitting at war.
3. **Two saves for M6**: one with 100+ countries, one pop-heavy, 120 s of sampler each. The same exponent method then
   ranks country-pair and pop work.
