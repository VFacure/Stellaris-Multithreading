# Fleet performance on 4.6.0

B-23 (Balthazar), 2026-11-25. Static analysis of the installed Corona Borealis v4.6.0 executable (`6b23d65a…`). Stellaris
was not launched, injected into or benchmarked. Private evidence (disassembly, reference scans, the defines map) is in
`research/private/4_6_0_6b23d65a/` (`fleet_asm/`, `fleet_kernels.json`, `defines_map.json`).

## The question

The owner spawned about 100 ships in an empty galaxy and saw heavy lag, even with the fleets stationary and under
player control, where a few updates ago the game coped. The owner suspected logistics upkeep and the pathfinding
"galaxy changed" flag. This note maps what the engine runs for ships and fleets, what each part costs, and what can
be done about it.

## Short answers

- **Logistics upkeep is linear and cheap.** Per fleet, the engine classifies the fleet's location (docked, friendly,
  neutral, hostile space) with a few owner and relation checks and stores a pointer to the matching
  `LOGISTIC_FLEET_UPKEEP_*_MULT` define. Per ship, it multiplies the upkeep by that factor and adds it atomically to
  the owner's total. No search, no pathfinding and nothing that grows with the number of other ships. It runs as nodes
  of the economy's task graph. It is not the 100-ship lag.
- **The galaxy-changed flag is not set by fleets.** On 4.6.0 the flag is the dword at `0x2a1ca44`. Its daily gate
  (`0xa0ea40`) rebuilds the all-pairs table only when bit 0 is set. All 24 instructions that touch the flag were
  decoded. 17 set bit 0: most sit right after calls to `0x1066410` or `0x1066520` (neighbour insert and remove,
  that is hyperlane changes) and before `0x972e10`; one is in `RecalculateCachedData`, which then calls the gate at
  once; two are in `0x2f02a7`, not yet named. The builder `0xb49640` is also called directly from a command
  handler (`0x2e3850`), `0x985ed0` and `0xa9a970`. None of these is a fleet, ship, movement or order routine.
  Stationary fleets do not trigger rebuilds.
- **Nothing decoded so far is quadratic in ships or fleets except ship auras**, and that part is cheap for ships
  without auras. The lag the owner saw is not explained by static reading alone, so the first fix delivered is
  measurement: feature `2048` (below) times every fleet and ship kernel in a live profile.

Before reading further into a regression, three things should be ruled out at the owner's next session, because
each of them alone could explain it:

1. **Does it lag while paused?** If yes, the cost is in rendering or the UI (map icons and the outliner update
   per frame, not per day), not in the simulation this note covers.
2. **Is any DLL feature loaded?** The owner is live-testing `build\` (features 1, 2, 4, 8, 64). A vanilla session
   without injection is the baseline for "the game handled it fine".
3. **One fleet or one hundred?** Console spawns usually give one fleet per ship. Per-fleet work (fleet modifiers,
   order handling, map icons) is then 100 times what one 100-ship fleet costs.

## What the engine runs for ships and fleets

Found through the RTTI names of the engine's parallel-for callables (`research/private/4_6_0_6b23d65a/parallel_tasks.json`)
and followed into their per-item routines. The kernel addresses are the ones feature 2048 hooks.

| Task id | Kernel | Engine callable | Cadence | Per-item work and cost model |
| --- | --- | --- | --- | --- |
| 101 | `0x3a1a60` | `TFunctorWithRandomValues<CShip, DailyUpdateSelfDontReadOthers>` | daily | Per ship, `0xdaf6e0`, which tail-calls `0xdb3670`. The routines around it in `ship.cpp` hold the repair, upgrade-to-latest-design and repair-message strings; which of them this update reaches is not yet mapped. Linear |
| 102 | `0x3a1cb0` | `CGameState::DailyUpdate` lambda 44 over ships | daily | Per ship, staggered: runs the triggered-modifier check `0xdb0620` only when `(ship id + day) % TRIGGERED_MODIFIER_UPDATE_DELAY == 0` (vanilla 5). The check evaluates `triggered_ship_modifiers` and design modifiers (scripted triggers). Linear, one ship in five per day |
| 103 | `0x39e490` | `CShipUpdateParallelFunc` | daily | Ranges of ships to `0x2edab0`. Linear |
| 104 | `0x3a0170` | `TParalellForFunctor<CShip, MonthlyUpdateSelfDontReadOthers>` | monthly | Per ship (`0xdb80e0`, 344 bytes). Linear |
| 105 | `0x3a17e0` | `TFunctorWithRandomValues<CFleet, DailyUpdateHandleOrderPathfinding>` | daily | Per fleet, virtual order handling; path requests only for fleets with orders. Linear |
| 106 | `0x3a3fb0` | `CGameState::PostClearPreCalcModifiers` lambda 6 over ships | on modifier recalculation | Per ship, the same `0xdb0620`. Linear |
| 107 | `0x3a6a80` | `PostClearPreCalculateModifiers<CFleet>` | on modifier recalculation | Per fleet, `triggered_fleet_modifiers` (`0xd8e740`) and the fleet's ship list. Linear in ships per fleet |
| 108 | `0xf5bd00` | `SShipMoveUpdateFunc` | daily | Per ship movement (`0xdb7e80`). Linear |
| 109 | `0xf5b7e0` | `CFleetMoveUpdateFunc` | daily | Per fleet movement. Linear |
| 110 | `0xf5bf80` | `CFleetOnlyUpdateOnlyChangeSelfPrivateFunc` | daily | Per fleet (`0xf4f830`, 3.7 KB). Linear |
| 111 | `0xf5ba40` | `SShipMoveFinalizeFunc` | daily | Per ship. Linear |
| 112 | `0xeae670` | `SShipAuraUpdater` | daily | Per ship (`0xdd1470`): walks three lists of nearby ships, each of their three aura arrays, evaluates each aura's trigger and dedupes the result with a linear search. About S² per system for S ships, cheap when no ship has auras |
| 113 | `0x1843c20` | `SCalcShipsUpkeepParallel` | economy graph | Per ship (`0x17ccb70`): upkeep times the fleet's logistics factor, atomically added to the owner. Linear |
| 114 | `0x1843ec0` | economy graph lambda over fleets | economy graph | Per fleet: the logistics classification (`0xd9a470`). Linear |
| — | `0xeae8b0` | `SFleetAuraUpdater` | daily | Per fleet (`0xeabbc0`, 2.3 KB). Not traced: its switch keeps a jump table inside the routine, which the fixture harness cannot decode |

Other fleet work found, not on the daily per-ship path:

- **Combat targeting** (`CTargeting::BuildPotentialTargetsData`, parallel over potential targets): only for ships in
  combat.
- **Repair and upgrade search** (`NFleetRepairUpgrade::FindNearestShipyardQueue`, `CollectShipAndUpgradePairs`, both
  parallel): reached from AI minister code (`0xd1…`–`0xd2…`) and from UI code (`0x16cc930`, `0x1600950`), not from the
  ship daily update. If the UI path runs per frame for every fleet in the outliner, it would cost per frame with fleet
  count. That needs the profile.
- **Automated fleets** search the galaxy for work, then wait `AUTOMATE_FLEET_SEARCH_COOLDOWN_DAYS` (vanilla 30) after
  a failed search.
- **Map icons** (`UpdateIcons<CFleetMapIcon>`, parallel): per frame, per fleet.

### The economy's upkeep graph

`0x17cbac0` builds part of the economy's task graph with named nodes: `UpdatePerCountryShipUpkeepData`,
`UpdatePerFleetShipUpkeepData`, `UpdateShipResources`, `CalcShipUpkeep` and `CalcShipProduces`, then a chain of
`CalcUpkeep` nodes for other unit types. The per-fleet node resizes and clears a 16-byte-per-fleet array (indexed by
fleet id) and fills it in parallel with task 114. The per-ship node (task 113) reads it.

Two details matter for any change here:

- Per-ship upkeep is **accumulated** into per-country totals with `lock xadd` on each run, after the totals are
  cleared. Skipping a ship on some runs would drop its upkeep from its owner's budget. So upkeep cannot be throttled
  per ship; a cadence change has to apply to the whole graph or keep each ship's last contribution.
- The per-ship routine builds a string `"ship_size.<key>.upkeep"` and allocates a 72-byte scope object for each ship
  **only while the engine's script profiler is on** (flag `0x3382023`, toggled by the `script_profiler` console
  command at `0xff434a`). In normal play it costs nothing.

### Triggered modifiers

`TRIGGERED_MODIFIER_UPDATE_DELAY` lives at `0x3341a58` (registration thunk `0x40f0d0`). The engine divides by it in 20
places, ships among them, to spread the scripted-trigger checks of every object type over that many days. Melchior's
feature `32768` (define tuning) already raises it from 5 to 10 in memory, which halves those checks for ships and
fleets too.

### The defines map

Every engine define is registered by a 29-byte thunk that names its section, key, global and typed reader. All 2,491
were enumerated (`defines_map.json`, private): section, name, global address and reader. That is the address book for
setting any define in memory instead of shipping `common/defines`. Melchior's define tuning uses the same thunk form.

## Fixes, ranked by expected gain and risk

Gains are estimates from cost models; nothing has been timed in the game.

| # | Fix | Expected gain | Risk | State |
| --- | --- | --- | --- | --- |
| 1 | **Fleet trace** (bit `2048`): time all 14 fleet and ship kernels in the live profile | None by itself; it tells which of the rows below matters, and by how much | Very low: observe-only, hashes checked, one call per original | Done, standalone passed |
| 2 | `TRIGGERED_MODIFIER_UPDATE_DELAY` 5 → 10 | Halves the scripted-trigger checks per ship, fleet and every other object | Triggered modifiers apply up to 10 days late | Done by Melchior (bit `32768`) |
| 3 | `AUTOMATE_FLEET_SEARCH_COOLDOWN_DAYS` 30 → 60 | Halves failed galaxy-wide searches of idle automated fleets | Idle automated fleets pick up work later | Done by Melchior (bit `32768`) |
| 4 | **AI ships on a weekly cadence** for task 101 | The ship's experience routine and its regen-rate recompute, for most ships on most days | Exact for experience; for regen, a new drain on a full-strength AI ship at peace starts up to six days late | Done (B-27): bits `2^41` `ship_exp_idle` and `2^42` `ai_ship_regen_weekly`, standalone passed. No amount needed scaling (below) |
| 5 | **Ship auras without the quadratic dedupe** | None measurable: the engine already does both parts (below) | — | Settled (B-27): not built. The lists hold only aura carriers, and the dedupe scans aura types, not ships |
| 6 | **Defer forced pathfinding rebuilds to the daily gate**: the writers that call the builder directly (`0x985ed0`, `0xa9a970`, `RecalculateCachedData`) set bit 0 and leave the rebuild to `0xa0ea40`, so several hyperlane edits in one day rebuild once | One full all-pairs rebuild saved per extra edit in a day | Medium: anything that reads the table between the edit and the gate must tolerate the old table | B-24: the three direct sites and a 15-byte deferral patch are ready (below); not built, because two of the routines read on after the rebuild |
| 7 | **Batch per-fleet work** for fleets that share a system and an order | Small per fleet (below) | Each task reads fleet-own state, except 114 | Done (B-28): bit `2^43` `logistics_class_cache` caches task 114's logistics class per (system owner, fleet owner) per run, standalone passed; the other tasks read fleet-own state |
| 8 | **Stationary early-out** for tasks 108–111 when a fleet has no order and did not move | Movement work for idle fleets | Low once the movement state field is identified | B-24: 108, 109 and 111 already exit early for idle ships and fleets (below); only 110 lacks a gate |
| 9 | Fleet aura kernel `0xeae8b0` in the trace | Completes the picture | Needs a jump-table-aware fixture harness | Open |

Line P adds prior art on top of these. Three stellaris-perf ports landed in B-24: one fleet per work chunk
(bit `4096`), combat participants shared instead of copied (bit `8192`) and the render cap (bit `16384`). Details are
in `research/Prior Art - stellaris-perf.md`.

## B-24 findings for the rows above

**Row 8, stationary early-out.** The engine already has it where it matters:

- Task 108, ship movement (`0xdb7e80`), returns at once when the ship's virtual check at `[ship+20h]` slot `+0x70` reads
  false (`0xdb7e94`).
- Task 111, finalization, makes the same check and also tests the byte at `+0x1320` (`0xf5bb05`, `0xf5bb10`).
- Task 109, fleet movement (`0xf50720`), returns early on `0xd8eff0`, on bit 9 of `+0x1268` and on two order-state
  tests, all before any work (`0xf50736` to `0xf50785`).

Only task 110 (`0xf4f830`, 3.7 KB) runs unconditionally. It clears a 256-byte buffer and calls `0xf4c150`, `0xf4f690`
and `0xf4aa60` for every fleet. A gate there is safe only once that body is mapped, so no gate was added.

**Row 6, deferred pathfinding rebuilds.** The builder `0xb49640` has four callers. The gate `0xa0ea40` is one of them,
and the micro update calls it at the start of every tick (`0x2ee44b`), not once a day. The other three call it
directly, and each follows the call with `mov dword [0x2a1ca44], 2`:

| Site | Routine |
| --- | --- |
| `0x2e3edf` | the command handler `0x2e3850` |
| `0x986cb5` | `0x985ed0` |
| `0xa9abc0` | `0xa9a970` |

Deferring is a 15-byte code patch per site: a 5-byte NOP over the call, and the immediate 2 changed to 3, which marks
the table dirty. The rebuild then happens at the next tick's gate, and edits within one tick coalesce. The patch is
not built for two reasons:

- `0x985ed0` and `0xa9a970` keep running after the rebuild (`0xa9a970` calls `0xa8d250` straight away), so they may
  read the table they just rebuilt.
- After rebuilding, the gate also runs a per-entry pass (`0x6bb1d0`) that the direct sites skip.

Both readers must be mapped first. The gain is small either way, because these are rare galaxy edits.

**Row 4, AI ships on the weekly cadence.** The per-ship daily self-update `0xdaf6e0` (382 bytes) makes these calls:

- a virtual call at `+0x318`;
- `0xdcffc0`, `0x883050` and `0xdb2df0`;
- two pairs of `0xa621c0` / `0xa62140`;
- `0xdb33c0`;
- a tail call to `0xdb3670`, which calls `0xdbb1b0` twice, `0xe40d40`, `0x2d3750` and one virtual.

The gate itself is ready. A hook on the task 101 kernel's per-item routine can call Melchior's
`smt::ai_cadence_skip(owner)`, which is pure, lock-free and fixed for the whole day. What is missing is which of these
calls carry the per-day repair and experience amounts that must be multiplied on the cadence day. Without that
scaling, AI fleets would repair and train at a seventh of the rate, a visible weakening of the AI. So no gate was
built.

## B-25 findings for the rows above

**Row 8, settled: no new gate.** Task 110 (`0xf4f830`) already exits early. After its preamble it walks the fleet's
order chain and returns at `0xf4f950` or `0xf4f964` (both jump to `0xf50692`) when the current order reports no work.

The preamble runs for every fleet and writes state the rest of the day depends on:

- a 256-byte memset;
- the default state `0xf4c150`, assigned to `+0x188` by `0xf4f690`;
- the check `0xf4aa60`;
- a snapshot of the position fields `+0x58..+0x75` into `+0x260..+0x27d`.

A gate placed before the preamble would skip those writes, to save a memset and three short calls.

**Row 6, settled: not shipped.** The three direct rebuild sites are:

| Site | Routine | What it is |
| --- | --- | --- |
| `0xa9abc0` | `0xa9a970` | Galaxy generation ("Generating World!"), once per new game. It reads the fresh table at once through `0x309510` (`lea rcx, [rbx+0x378]`) |
| `0x986cb5` | `0x985ed0` | Galaxy generation, called from the generator; after the rebuild it only frees memory |
| `0x2e3edf` | `0x2e3850` | One case of the player command dispatcher. It updates the table's source (`0x3506f0`), rebuilds, and leaves the case |

Deferring the two generator sites saves nothing during play. The command case rebuilds once and the tick's gate would
rebuild anyway, so a deferral only merges several such commands in one tick. In normal play the gain is zero, and
deferring adds a window in which GUI path queries read the old table.

**Row 4, open.** In the closure of the per-ship daily update (`0xdaf6e0`, 124 routines), no instruction reads a
repair or experience define. The amounts come from modifiers or ship data, not defines, and are still unidentified.
The weekly gate stays unbuilt: without the scaling, AI fleets would repair and train at a seventh of the rate.

## B-27 findings: row 4 built

**Nothing in task 101 is a per-day amount.** The per-ship daily update `0xdaf6e0` (382 bytes) does, in order:

- returns at once when the ship's virtual check at `[ship+0x40]` slot `+0x318` is true;
- folds its dirty flags (`+0x1328`, `+0x1329`);
- `0xdcffc0`: recomputes the three regen rates, hull `+0x1028`, armor `+0x1030` and shield `+0x1038`, each from a
  modifier evaluation (`0xdcadb0`) with the `OUT_OF_COMBAT_*_REGEN_MULT` defines;
- `0x883050`, then the jump-drive, astral-jump and phase cooldown flags (`0xdb2df0`, inline, `0xdb33c0`; bits 12 to 14
  of `+0x510`) from date comparisons;
- drops expired entries from the timed list at `+0x1068`;
- tail-jumps to `0xdb3670`, the experience routine.

The experience routine adds `SHIP_EXP_GAIN_COMBAT` (`0x337d4a0`) times `1 + ` two modifiers to the fixed-point
experience at `+0xea8`, then sets the dirty bit if the veterancy level changed. The gain is selected by `cmovne` only
when the ship's fleet has combat participants (`[[fleet+0x810]+0x32c]`) and its combat flag (`[fleet+0x7b4]`). On every
other day it adds zero, after the owner chain twice, a design virtual and one or two modifier lookups.

Repair is not in task 101. The serial per-ship update `0xdaf860` (called from `0x2f8660`) calls `0xdb1bf0`, which adds
each rate to hull `+0xb00` up to `+0xfb8`, shields `+0xb08` up to `+0xfc0` times `+0xfd0`, and armor `+0xb10` up to
`+0xfc8` times `+0xfd8`; a negative rate drains while above one point. No other routine reads the rates.

So the weekly cadence needs no scaling. Two features take what can be taken:

- **`2^41` `ship_exp_idle`** hooks `0xdb3670` and returns at once when the engine's own combat test gives a zero gain.
  This is exact and applies to every ship.
- **`2^42` `ai_ship_regen_weekly`** hooks `0xdcffc0`, acting only on the update's own call (return `0xdaf72f`; the second
  caller, `0xdd0409`, always computes). It keeps the rates of a ship whose owner `ai_cadence_skip` holds (an AI at
  peace, on an off day), whose fleet is not in combat, that is at all three caps (a cap ratio above one never counts)
  and whose kept rates are all non-negative. Repair cannot read them on such a ship. Two things can differ:
  - A new drain on a full ship starts on the empire's weekday.
  - A ship damaged outside combat on an off day repairs that one day at its kept rate.

  AI fleets after a battle repair exactly as before, because damaged ships recompute every day.

`tools/ship_daily.py` finds all of it from task 101's kernel: the tail jump, the gain's `cmovne` and the two tests
before it, the call that stores three results into the ship, and the repair routine (the one routine that loads every
rate and maximum), whose maximum getters give the cap ratios. It also checks the owner chain (`0xdbb1b0`) against the
weekly AI country registry. `tests/ship_daily_test.cpp` runs the engine's four routines at their own RVAs in a fake
image, unhooked and hooked, over two worlds of 640 ships for 42 days. Every ship-day was equal.

## B-27 findings: rows 5 and 7

**Row 5, auras: the premise does not hold on 4.6.0.** The B-23 cost model assumed that each ship walks every nearby
ship. The code shows otherwise:

- The fleet aura updater `0xeabbc0` (task "SFleetAuraUpdater") builds one 0x98-byte record per fleet with three id
  lists (`+0x00`, `+0x30`, `+0x60`) and a total at `+0x90`. A ship goes into a list only when its matching aura array is
  non-empty (`cmp [ship+0x9dc], 0` and `cmp [ship+0x9f4], 0` before each insert), and the total sums the aura entries.
  So the lists hold aura carriers only. That is the "skip ships with no aura source" part, already in the engine.
- The ship updater `0xdd1470` (task 112, per ship, called by `0xeae670` with its fleet's record) returns at once when
  the total is zero (`0xdd14aa`), after clearing auras the ship still holds (`+0xde4`).
- Otherwise it walks each carrier's aura entries, evaluates an aura's trigger only when it has one (`[aura+0x24c]`), and
  keeps one result per aura type (`[aura+0x38]`), the stronger one by `[aura+0x3c]`. The linear search runs over that
  result array: one entry per distinct aura type that reaches the ship, a handful in practice, not per ship. A hash
  set over so few entries would be no faster than this 32-byte-stride scan, and it would have to keep the engine's
  insertion order.

The cost is ships times aura entries from the carriers in range. What remains is sharing one fleet's result among
its ships when none of the auras has a trigger. That means re-implementing the gather and the wrapping array it builds
(`0x25af9d0`, grown by `0xdd89a0`) and handing the result to `0xdd1a00` per ship. The saving is a few lookups per ship,
so it was not built.

**Row 7, per-fleet batching.**

- Tasks 105, 109 and 110 already return early for fleets without an order (row 8, B-24 and B-25). For fleets with
  one, each run moves its own fleet; two fleets with the same order still have their own position, speed and path
  state.
- Task 107 evaluates each fleet's own triggered modifiers.
- Task 114 (`0xd9a470`, 413 bytes) is the one per-fleet answer that fleets share. The logistics class depends only on:
  - whether the fleet is docked: `0xf4aa60` on its movement manager, byte `+0x67c` equal to 2, and modifier `0x56`;
  - the system's owner (`[system+0x1598]` through the system registry `0x3341100`);
  - the fleet's owner (`+0x448`).

  Then come up to three relation calls (`0x7e5a40`, `0x7cfbf0`, `0x7fb540`), and the result is one of four
  `LOGISTIC_FLEET_UPKEEP_*` define addresses. A per-thread cache keyed by (fleet owner, system owner) for one run of
  the economy graph would save the lookups and relation calls of every fleet after the first in each pair. That is a
  few hundred nanoseconds per fleet, so it was not built this round. It is the only exact batch row 7 has.

## B-28 findings: row 7 built

**The class routine.** `0xd9a470` (413 bytes) takes the fleet and an out pointer and stores one of four define values:

- Docked: `0xf4aa60` on the movement manager (`+0x510`) is true, the dock state byte `+0x67c` is 2, and modifier `0x56` of
  the container `+0x10f8` (through `0x2d3750`) is not zero. The answer is `[0x337e8a8]`.
- Otherwise the location virtual (`[fleet+0x38]`, slot 1) names a system id (`+0x20`), which the system registry
  `0x3341100` resolves (full id `+0x8`, null system `0x33408f0`). The system's owner id `+0x1598` and the fleet's owner
  `+0x448` resolve through the country registry (weekly AI layout; null country `0x333ee98`).
- A failed virtual test on the system owner (`[owner+0x18]`, slot 1) gives `[0x337e8b0]`. The same owner, or a true first
  relation call `0x7e5a40`, gives `[0x337e8a0]`. A true `0x7cfbf0` or `0x7fb540` gives `[0x337e888]`. Otherwise the
  answer is `[0x337e8b0]`.

So after the docked test the answer is a function of the two countries. The pass only reads the world, so the answer is
fixed for each pair within one run.

**The run.** Task 114's kernel `0x1843ec0` is reached through its invoke thunk `0x18404f0` in the job vtable
`0x2659b28`. Two launchers load that vtable (`0x1812b90`, `0x1812e60`). Their one common caller is the dispatcher
`0x17f5d80`, and its one caller is the driver `0x17de540`, which the graph node `0x17cc1f0` calls once per run. For a
small count the driver takes its serial path, `0x17e3f10`, instead. That path reaches the class routine through the
record routine `0xdabf70` (site `0xdac01d`), not through the kernel's site `0x184409f`.

**Bit `2^43` `logistics_class_cache`, standalone passed.**

- The driver is hooked by a naked entry that increments a generation and jumps on, with every register and the stack
  untouched.
- The class routine is hooked. For calls returning to the kernel's site, the hook makes the engine's docked test and
  the two owner lookups. It then answers from a per-thread, direct-mapped 256-slot cache keyed by (system owner, fleet
  owner, generation).
- A miss, the docked answer and every other caller (the serial path, `0xdcfcba`) go to the engine's routine.
- The hook reads no other thread's state, and its counters are per thread, so the hot path touches no shared cache line.

`tools/logistics_cache.py` finds everything from task 114's kernel and the weekly AI layout, and checks the reviewed
manifest against itself. The generator refused 11 of 11 wrong manifest values.

`tests/logistics_cache_test.cpp` runs the engine's class routine at its RVA in a fake image. Stubs sit at the docked
test, the modifier value and the three relation calls, and the location and owner virtuals are fake objects. The
kernel's own call and the serial path's call get a frame, so each returns to its real site. The driver's stand-in runs
the pass on four persistent worker threads, so each thread's cache lives across runs, as in the game.

- Over 40 runs of 400 fleets, with the world redrawn between runs and the second half crowded over every system and
  empire, every answer equalled the engine's.
- Relation calls and owner tests dropped (in one run, 25,827 to 17,574 and 14,438 to 9,761; in a clustered-only run,
  about half).
- Targeted cases pass: two pairs that share a slot with different answers, once with different fleet owners and once
  with different system owners. Inside one generation a changed world is not seen (the witness that the cache is used);
  after the next run it is.
- The arguments of the driver, five of them including a stack argument, arrive untouched.
- 12 of 12 source mutations were caught, each by its own check. Two survived a first version of the test, which had no
  pairs sharing a slot; the targeted case was added for them.

The gain is the owner test and up to three relation calls per fleet after the first of each pair on each thread, a few
hundred nanoseconds a fleet. It is not measured in the game.

## B5: pathfinding off the main thread (B-28)

**Fleet order pathfinding is already off the main thread.** Task 105 (`TFunctorWithRandomValues<CFleet,
DailyUpdateHandleOrderPathfinding>`, kernel `0x3a17e0`) is an engine parallel-for over fleets on the worker threads.
For each fleet, it calls the current order's virtuals (`[fleet+0x2c8]`, slots `+0x38`, `+0x88` and `+0x98`), and the
last of them does the path work. Fleets without an order skip it.

What B5 asked for beyond that is to let the daily tick go on while the paths are computed, and hand the path to the
fleet a tick later. That was not built, for these reasons:

- **The path is consumed in the same tick.** Movement (tasks 108 to 111) runs right after task 105 and reads the
  order's path state. A pending path would need the order state machine to accept "no path yet" for a tick. Its states
  live in the unnamed order classes (no RTTI; only their lambdas carry type names), and they are not mapped.
- **The search reads mutable state.** The context `0xb6b120` builds a 0x30-byte context from the fleet: the fleet
  pointer, its owner, its flags (`+0x1268`, bit 13), its type byte `+0x1280` and its home system `+0x5d8`. The search
  `0xb6af10` then reads the galaxy and access rules: borders, war state, and cosmic storm weights
  (`FLEET_PATHFINDING_COSMIC_STORM_WEIGHT`). A background search runs while the main thread changes these, so it needs a
  snapshot of all of it. Without one it races, and the project's rule is no races.

**Identical path queries are already cached by the engine where the engine allows it.**

- `0x622ae0` is the engine's own path query cache. It takes the cache object, a context, two endpoints and an int, and
  keys on the context's type byte `+0x24`, both system ids and the int. It looks up with `0x622c10`, inserts with
  `0x625000` (0x38-byte entries), and computes with `0xb6af10` only on a miss.
- Ten routines call it, most of them AI routines (`0xd1`... to `0xd5`...) and `CalcCanMoveTo`.
- The memory tags `PathFindCache` (`0x2a1cab8`) and `FleetPathFindCache` (`0x2a1db38`) name it. The serial per-country
  update `0x7c1f50` raises the fleet tag around its pass (`0x7c1f8f`).

The general request `0xf49110` (1,336 bytes, 12 callers: movement, AI, the UI) computes straight through `0xb6af10`,
without that cache. Caching its answer within a day is not safe without an invalidation epoch for borders, wars and
storms. Its result is also an engine-owned path container (`0xf4bee0`) that the callers keep.

**What remains for B5.** The owner-run diagnostic session (A3) would show whether task 105, or the serial callers of
`0xf49110`, are on the critical path of the daily tick at all. If they are, the next step is a day-scoped cache of
`0xf49110` keyed on the full context. It needs an epoch that the war, border and storm writers move. Those writers are
what must be mapped first.

## C9 GUI targets found in B-28

- **The cursor ETA.** `0xa284f0` takes no arguments. It reads the in-game idler's selection (`0x3341140`, `+0xb10`,
  count `+0xb1c`) and the hovered system index (`0x2a1ca70`). It computes the selected fleet's path to that system
  through `0xf49110` (site `0xa28739`) and draws "ETA %.1f days" at once through the idler's draw virtuals. Its caller
  `0xa359a0` is reached from the idler's vtable slot `+0x130` (`0xa34a60`, vtable `0x2588648`), not from the tooltip
  provider that the tooltip cache throttles. So this is a full fleet path search every frame while a fleet is selected
  and the mouse is on a system. Skipping the call would make the text flicker. A throttle has to keep the computed path
  and draw it again, so the path container's copy and lifetime have to be mapped first. Not built.
- **The outliner.** In its window's vtable `0x2610410`, the slots that point into the window's own code (`0x13f8...`)
  are 18 (`0x13f8620`), 49 (`0x13f8730`), 51 (`0x13f8900`), 53 (the set-up `0x13f8a20`), 55 (the thunk `0x13f8d20`),
  78 (`0x13f89e0`) and 79 (`0x13f8d30`, 1,634 bytes, the layout routine B-27 found). Neither these routines nor
  their direct callees call a clock import (`QueryPerformanceCounter`, `GetTickCount*`, `timeGetTime`,
  `GetSystemTimeAsFileTime`), so none of them is the timed refresh. They measured −0.1 % for an interval change and did not ship it. Not built.

## B-29: the path request cached (B5) and the cursor ETA throttled (C9)

**The request.** `0xf49110` (1,336 bytes) takes the out path, the start and goal positions, a fourth object, the fleet
(stack) and a mode (stack, 2 or 3 from `0xd9c150` at every site):

- It sets the out path's waypoint count (`+0x1c`) to zero, looks up both endpoints' systems (position `+0x20`) and,
  when they are one system, appends the goal as the only waypoint (`0xf48540`) and returns.
- Otherwise it builds the search context from the fleet (`0xb6b120`, 0x30 bytes), puts the fourth object in it when
  that object is valid (slot `+8`), and searches (`0xb6af10`). Each node becomes a 0x30-byte waypoint: a position
  (`+8` to `+0x26`, from `0xf479e0` and `0xf47e80`) and two dwords. It is appended with `0xf58060` to the vector at out
  `+8` (buffer `+8`, capacity `+0x10`, count `+0x14`).
- It writes nothing else and returns nothing a caller reads: the instructions after each of its 12 calls write rax
  before reading it. Every caller passes a fresh path object, and the waypoints own no memory, so a path can be kept as
  bytes and written back with the engine's own append.

**Its key.** The context builder reads the fleet's owner (`+0x448`), flags (`+0x1268`), type byte (`+0x1280`), home
system (`+0x5d8`) and the results of five fleet routines. The hook calls the same builder into a zeroed buffer and keys
on its bytes, so whatever the search sees of the fleet is in the key. The rest of the key is both positions' fields,
the fourth object and its validity, the fleet's id (`+0x30`, written into each waypoint), the mode, the game day and
the path epoch.

**The epoch writers.**

| What changes | Writer | Hooked |
| --- | --- | --- |
| Hyperlanes | The all-pairs table builder `0xb49640`: the tick's gate and the three direct sites of row 6 (`0x2e3edf`, `0x986cb5`, `0xa9abc0`), each followed by `mov dword ptr [0x2a1ca44], 2` | Yes: a naked entry moves the epoch |
| Borders | A system's owner is written by the owner update `0x970f50`, which also sets the dirty bytes of the old and new owners (`+0x38e0`). Its one caller `0x971080` reads the owner before and after and, only when it changed, calls `0x96afd0`. The other setter `0x97aeb0` calls `0x96afd0` too | Yes: `0x96afd0`'s naked entry moves the epoch |
| Wars | The war count (`+0x303c`, what `is_at_war` reads) is written by no instruction that names it, and no displacement reaches the war list beside it | No: the day in the key |
| Cosmic storms | `FLEET_PATHFINDING_COSMIC_STORM_WEIGHT` is read inside the search; the storms' moves were not mapped | No: the day in the key |

So an AI fleet's path can be up to one game day behind a war declared or a storm moved that day. Paths across a
changed border or hyperlane are recomputed at once.

**The callers.** The 12 call sites, found from the request's references and checked one by one:

| Site | Routine | Kind | Cached |
| --- | --- | --- | --- |
| `0xa28739` | `0xa284f0`, the cursor ETA (the one routine that loads `ETA %.1f days`) | GUI, every frame | By the ETA throttle |
| `0xf48518`, `0xf490e9`, `0xf4d578`, `0xf4f154` | `0xf484a0`, `0xf490a0`, `0xf4d392`, `0xf4f100`: movement manager routines | Movement and orders | AI fleets only |
| `0xd7f916`, `0xd8f750` | `0xd7f6e0`, `0xd8f620` (11 callers of its own: AI, movement, UI) | Fleet routines | AI fleets only |
| `0xc0d29f`, `0xc0d3c6`, `0xe22993` | `0xc0cba0`, `0xe228d0` | AI and other callers | AI fleets only |
| `0x14eec77`, `0x14efbe3` | `0x14eebf0`, `0x14eeff0` | Fleet views | AI fleets only |

A human's fleets are never served by the day cache, at any site, so the player's movement stays exact. The owner is
the context builder's own answer (`+0x10`), tested with the engine's `is_ai` rule (human players at `+0x35dc`).

**2^44 `path_day_cache`.**

- One detour on the request serves both bits, by return address.
- For a fleet site and a fleet no human plays, the answer comes from a per-thread, direct-mapped table of 128 paths.
  The table is allocated on the thread's first request; each path is kept on the process heap and reused while it fits.
- A hit writes the kept waypoints back exactly as the request does: the count reset, then one engine append each.
- A miss calls the engine and keeps its result. The epoch is read before the engine computes, so a change during the
  search leaves the entry under the old epoch, never asked for again.
- Paths longer than 256 waypoints are not kept.
- The table builder's and the owner-change handler's entries are naked: one locked increment, then the engine's
  routine with every register and the stack untouched.

**2^45 `cursor_eta_throttle`.**

- The ETA site on the GUI thread is answered from 8 kept paths, keyed by fleet, fleet id, target system, mode and fourth
  object, each for at most 250 ms.
- Another fleet, another target or another mode computes at once.
- The kept path is written into the routine's own path object, so the routine draws it as if it had just been
  computed: no frame goes without a path, and nothing flickers.
- The fleet's own movement is not in the key, so the text can lag it by up to 250 ms.

**Evidence.** `tools/path_cache.py` finds every routine, site and field from the instructions: the ETA text, the context
builder and search from CalcCanMoveTo, the request, its append and fields, the table builder from its flag stores and
the owner-change handler from the owner writes. It checks the reviewed manifest against itself. The generator checks the
layout.

`tests/path_cache_test.cpp` runs the engine's request, its waypoint append and its same-system routine at their own
RVAs in a fake image. The context builder, the search, the gateway step, the two position routines and the allocator
are stubs, and the search draws its path from everything it reads, the world included. A call with a frame for the two
stack arguments sits at each of the 12 reviewed sites, plus an unreviewed reference call. The production hooks are
installed with MinHook.

- Unhooked, every site gave the reference's path, over empty, one-waypoint, long and gateway-cut paths.
- 24 rounds × 4 threads × 600 requests from the 11 fleet sites were all equal to the engine's paths, waypoint by
  waypoint. The world changed between rounds, and one of the three epoch sources moved. About 39,000 paths were kept,
  10,000 computed, and 8,437 were for a human's fleets (never served).
- Each epoch source has a witness. With the world changed and nothing moved, 36 to 47 of 120 paths were stale. After a
  table rebuild, an owner change, or the next day, none was.
- Eight key cases kept requests apart: start, start's last byte, goal, fourth object, mode (each a pair that shares a
  slot), fleet id at one address, the fleet's context, and the fourth object's validity.
- A used path object gets the engine's path. A path longer than 256 waypoints is computed every time.
- The ETA: kept within 250 ms through a world change and the fleet's own movement, computed again at 250 ms, and at once
  for another target, fleet or mode. Off the GUI thread it computes while the GUI thread still draws its kept path.
- Each feature alone serves only its own sites. The naked entries pass four registers and a stack argument through,
  and each entry moves the epoch once.
- 24 layout and byte refusals. 23 of 23 source mutations were caught, each by the check written for it.

Two test lessons:

- The engine's append keeps `r11` across its element move `0x288bf0`, which MSVC's whole-program build allows, so that
  stand-in is naked.
- The first slot hash spread the last key bytes badly. A mode-only pair almost never shared a slot, and one mutation
  was caught only by accident. A 64-bit finalizer now mixes the hash.

Full run: `research/private/4_6_0_6b23d65a/validation_build-balthazar.json` reads `passed`, 59 groups with the
owned-process injection test, DLL `f8a0f32c…0f646cc` from the unmodified `tools\build.ps1` into `build-balthazar\`.

**Not done.** Nothing ran in the game, so the gain is unmeasured: it is one search saved per repeated AI request in a
day, and the ETA's search on all but about four frames a second. War and storm writers were not found. B5's
asynchronous path (a fleet waits a tick) is still not built, for the reasons in the B-28 section.

## B-30: the rest of C9 (GUI and rendering)

**The views that refresh by the clock are already throttled below 250 ms while the game runs.** Six GUI routines
read the GUI clock (`[[0x3341138]+0x110]`, virtual `+0x28`, seconds) and do their expensive work only when the
hundredths of a second fall on a multiple of N:

| Routine | What | N | Flag |
| --- | --- | --- | --- |
| `0x125b660` | Fleet manager view update | 8 | `+0x32f0` (throttled further by 2^25) |
| `0x1311f70` | Planet view update | 10 | `+0xe244` |
| `0x13ea1d0` | A list row's update | 10 | `+0x1989` |
| `0x14778c0` | A list row's update, staggered per item | 9 to 11 | `+0x6e0` |
| `0x12bd6f0` | A window near `planet_window` | 5 | none (a branch) |
| `0x114a730` | A helper `(n)`, called by `0x13a44c0` | n | none |

Each test is true for one 10 ms window per period. The planet view's flag is also set by its event handlers (at least
nine stores of 1), so a click refreshes it at once. GUI work runs inside `RenderFrame`, on the simulation thread, and
`render_cap` lets 10 frames a second through while the game runs. At 100 ms per frame a 10 ms window is met by about
one frame in ten, so these views already refresh about once a second while the game runs, below the 250 ms target. A
throttle on them would gain nothing, so none was built. Paused, they refresh up to ten times a second, but then the
simulation is not waiting on them.

**The galaxy map's systems: built, second word bit 21 `galaxy_offscreen_skip`.**

- **The entries.** In the galaxy view, the map icon manager (`0x1770ce0`) keeps one entry per known system (vtable
  `0x2657b80`, created by `0x1773da0`, 0x940 bytes). Every frame it moves each entry to its system's position (slot 13),
  then runs two parallel-fors over the shown entries (`+0x8c`): the prepare (slot 2, `0x178dc40`, called from 12
  templated bodies such as `0x177796a`) and the update (slot 3, `0x178dcc0`, from 11 bodies such as `0x17752b4`).
- **The work.** The prepare builds the system's icon state at `+0x800`: the state builder `0x178d7c0` (owner, intel,
  fleets, names; the one reader of `GALAXY_SHOW_STARNAME_ZOOM`), then `0x17aa820` and `0x178b4c0`. The update applies
  it through about fifteen routines. Each works only when the entry is due: its refresh byte `+0x93b` is set (the
  creator sets it when it gives an entry to another system; the update clears it), or the system id plus the GUI frame
  counter `[[[0x3341138]+0x140]+0x420]` is a multiple of four.
- **What was missing.** The manager's own on-screen routine (`0x17970f0`) tests only that a system is in front of the
  camera, and it runs after the prepare. No routine compares an entry with the viewport, so every known system is
  prepared and updated every fourth frame, on or off the screen.
- **The feature.** The prepare is hooked. A due entry whose system projects outside the viewport plus 256 px is not
  prepared, and it is marked stale. The projection is the engine's own: the view object `[0x3341140]`'s camera virtual
  (`+0xe8`), the direction `0xfca9a0`, the camera position `+0x180`, and `0x1c2ae10`, the routine `0x17970f0` itself
  calls, which writes pixels against the viewport `[[[0x3381c40]+0x58]+0x30]`. While an entry is stale, its update is
  skipped at its stagger run `add rax,[rcx+0x420] ; test al,3 ; jne` (`0x178dd61`, 15 bytes, a mid-routine hook with
  two continuations), so the update never applies a state the prepare did not build. When a stale entry comes back on
  screen, the hook sets the refresh byte and prepares it at once; the update takes its full path on its next call. An
  entry whose refresh byte is set is always prepared. Anything the test cannot read (no view, no renderer, a zero
  viewport) counts as on screen.
- **Threads.** Both phases run on the worker threads. The stale set is an open-addressed table of entry addresses with
  tombstones: the engine hands each entry to one thread per phase, so only different entries race, for free slots, and
  a compare-exchange settles that. An insert that finds no slot within 64 probes leaves the entry to the engine.
- **The gain.** One state build and one icon update saved per off-screen system every fourth frame. Zoomed in on a
  large galaxy, most systems are off the screen; zoomed out, none are, and the cost is one projection per due entry.
  Unmeasured in the game.

`tools/galaxy_offscreen.py` finds every routine, field and site from the instructions, starting from the define's
global, and checks the reviewed manifest. `tests/galaxy_offscreen_test.cpp` runs the engine's prepare, update,
direction and projection at their RVAs in a fake image, with stubs at their callees:

- The engine alone prepared 5,896 off-screen due entries in 40 frames.
- With the feature, over 400 panning frames on one thread and 400 on four, every prepare and update matched the rule:
  on-screen entries worked exactly when the engine's would, off-screen ones never unless refreshed, and a returning entry
  was prepared and updated on the frame it returned. 116,383 prepares and as many updates were skipped and 1,118 stale
  entries refreshed. No update applied a state not built on its frame.
- Also checked: entries given to another system off screen, a zero viewport (behind the camera stays off), no view
  object, the prepare unhooked with the run still written, and the run restored to its bytes.
- 18 of 18 source mutations were caught. Two survived the first round: the camera sat at the origin (moved to z = 2),
  and one mutant was equivalent (re-inserting a stale entry already succeeds); it was replaced.

**The outliner** stays settled: not found on the way.

## B-31: the empire and economy panels (C9)

Mapped in [Work Ahead](Work%20Ahead.md), *C9: the empire and economy panels*. The empire window's per-frame update and
its budget tab recompute nothing heavy. The empire view's sector list rebuilds every entry each time it runs, and the
C1 profile says whether that is every frame.

## B-32: paths kept across days (second word, bit 22, `path_keep_days`)

B-29's day cache threw every path away at the start of each day, because the day stood in for wars and cosmic storms,
whose writers were not found. B-32 mapped everything the galaxy search reads and who writes it. With
`path_keep_days` on (it needs 2^44), the day leaves the key, so a kept AI path lasts until something the search
actually reads changes. `tools/path_keep.py` derives every value below from the instructions, and `tools/path_cache.py`
checks the reviewed manifest against it.

**What the search reads.** The search `0xb6af10` builds its parameters, then runs its core `0xb6ad90`. The core picks
one of three A* variants (`0xf7a4d0`, `0xf7b000`, `0xf7bac0`), each with an expansion (`0xf80890`, `0xf80b00`,
`0xf80cc0`) and the shared cost routine `0xf81530`. Their direct callees, walked until a table lookup or live state:

| Input | Where the search reads it | How the key stays true to it |
| --- | --- | --- |
| The parameters: fleet, owner, home system, cloak, flags (the owner's war count at `+0x303c`, the fleet's order state, a global byte) | The builder `0xf78e20`, for a fleet whose object at `+0x18` answers slot `+0x20` | The hook calls the same builder and keys its `0x20` bytes |
| Lane passability, per lane (bytes) | Owner `+0x1d0`, count `+0x1dc`; reader `0x81e830`, in every expansion | Written only by `0x81e8a0` |
| Hostile presence, per system (two bytes) | Owner `+0x200`, count `+0x20c`; readers `0x81f080`, `0x81f0f0`, `0x81f180`, `0x81f2c0` | Written only by `0x81ea40` |
| Relations, per country (bytes) | `+0x218`, count `+0x224`, of the owner and of each system's owner; readers `0x81f4c0`, `0x81f550` | Written only by `0x81f360` |
| Intel, per system (bytes) | Owner `+0x60`, count `+0x6c`; reader `0x7e2c10` | No writer found: hashed at every request |
| Remembered systems (0x28-byte entries) | Owner `+0xf8`, count `+0x104`; walk `0x7e3190` | No writer found: hashed at every request |
| Country flags | `[owner + 0x2ee8] + 0x80`: bit 22 full intel, bit 21 the intel override, bit 49 in the gateway check | Keyed. An owner with bit 21 keeps the day |
| Intel debug byte, a systems-rule global | `0x2a2a19c` (opens `0x7e2c10`); `0x3341a48` (in `0x81f180`'s out-of-range branch) | Keyed |
| A system's cosmic storm | `system + 0x12f8`, looked up in the storm table `0x33410a8`, in the cost routine | Written by the storm's add and remove virtuals `0x19420b0` and `0x1942b70` and the load fixup `0x2e7910`; the system constructor `0x95bad0` sets it to -1 for a new system. The storm table (storms made and removed) is hashed at every request |
| Hyperlanes, borders | The lane lists and each system's owner `+0x1598` | B-29's epoch: the table builder and the owner-change handler |

**The writers.** The three tables are engine vectors. For each, exactly one routine in the executable takes the
vector's address and resets its count (`lea R, [rcx + vector]`, then `mov [R + 0x14], 0`): `0x81e8a0` (lanes, with a
second lane table the search does not read), `0x81ea40` (systems) and `0x81f360` (relations). DailyUpdate runs the
first two for every country in a parallel-for at `0x2fa40c` (lambdas 25 to 33, after the wars at `0x2f8c86`), and
`0x81f360` daily too. They also run at once from `set_hostile`, relation creation, country creation, rebel creation,
the first contact with a primitive and the game state's recalculation. Each has a naked entry that moves a table
sequence (one locked increment, then the engine's routine). The storm writers and the load fixup have naked entries
that move the path epoch. The tables are rebuilt in a parallel-for that no path request runs beside; a rebuild that
does overlap the hashing is caught (the sequence is read before and after) and that request keeps the day.

**What no writer bounds.** Some of the search's callees read live state: the hostile-fleet scans of a system's fleet
list (`0x96f730`, `0x96fad0`, and `0xcb1080`, which calls the scan `0xcb11b0` before anything else and covers two more,
one of which `ai_threat_day_cache` already detours), the gateway check `0xf78c70` (it reads `owner + 0x1fa8`), and each
table's out-of-range fallback (`0x6ee030`, `0x81e500`, `0x7ea920`, `0x7d0180`, `0x7e5a40`). The mixed check `0x972900`
is read through: its reads are the intel table, the remembered systems, the relations, the system owner and the scans.
Each of the nine live routines has a naked entry that writes 1 to the calling thread's marker (its TLS slot holds the
marker's address; rax is saved and restored, the stack is untouched). A computation that reached one keeps the day in
its key, exactly as under B-29.

**The key.** B-29's key without the day, plus the parameters and one world stamp: the owner's three tables (hashed again
only when the table sequence moved since that thread last hashed them), every country's relations table (the same
rule), the intel table, the remembered systems and the storm table (hashed at each request), the war count, the flags,
the intel debug byte and the rule global. An entry stores its day, or "lasting" when its computation read no live
state. A lasting entry is served on any day while the key matches; a day entry only on its day. A human's fleets are
never served, as in B-29.

**Wars, borders, access, storms.** A war or peace changes the relations table at the engine's next rebuild (daily, or at
once for `set_hostile`), and the lane and systems tables at the next daily rebuild. Until then the engine's own search
reads the old tables too, so a kept path is exactly what the engine would compute. The war count is in the parameters.
A border change moves the epoch (B-29). Access rights live in the lane table. A storm moving onto or off a system moves
the epoch; a storm made or removed changes the storm table's hash.

**Evidence.** `tests/path_cache_test.cpp` runs B-29's checks unchanged, then a second phase with `path_keep_days`. The
search stand-in reads every input above the way the engine's search reads it, and one search in three calls one of the
nine live routines at its RVA, behind the production marker entries, with an answer drawn from live state. The
rebuilders, storm writers and load fixup are stand-ins behind the production naked entries; a rebuilder rewrites its
table.

- 36 game days × 4 threads × 600 requests, a new day before each round and one source changed (through its writer when
  it has one), were all equal to the engine's paths. 55,199 were served, 28,334 of them from a path kept on an earlier
  day; 13,179 were computed, 3,538 of which read live state and kept the day.
- With only the day moved, 35 of 120 warm paths were served from the day before and none was stale.
- Each writer has a witness. A table changed without its rebuilder, or a storm, load, hyperlane or border change
  without its writer, left 35 to 45 of 120 paths stale; after the writer's entry, none.
- What has no writer is seen at once: the intel table, the remembered systems, the storm table, the war count, the
  flags, the intel debug byte, the rule global and the fleet's order state each changed 96 to 108 of 120 paths, and
  none was stale.
- Live state changed inside a day left 11 paths stale (the day rule, as under B-29); none the next day.
- The intel-override owner's paths are kept within a day and never carried over it. A human's fleets are exact.
- Each rebuilder's entry moves the table sequence once and not the epoch; each storm writer's and the load fixup's moves
  the epoch once and not the sequence; requests, the live routines, the parameter builder and the day move neither.
  Every naked entry passes four registers and a stack argument through, and the live entry hands rax on untouched.
- Without the day cache the bit does nothing; without the bit no path outlasts its day.
- 7 more layout refusals (47 in all).
- 21 of 21 source mutations were caught, each by the check written for it: a rebuilder, storm or load entry that moves the
  wrong counter or none; each table, the intel, the remembered systems, the storm table, the war count, the flags, the two
  globals and the parameters left out of the key; the override owner lasting; a computation that read live state
  lasting; a live entry that does not mark; the marker not reset; either hash memo ignoring the sequence; a day entry
  served on another day. A first round missed two (the relations of a country that owns no tested query), and the
  relations witness now changes only such countries.

Full run: `research/private/4_6_0_6b23d65a/validation_build-balthazar.json` reads `passed`, 68 groups with the owned-process injection test, DLL `8c073818…1c0e03` from the unmodified `tools\build.ps1` into `build-balthazar\`, with Caspar's and Melchior's work of that moment in it. The figures above are that run's.

**Not done.** Nothing ran in the game, so the gain is unmeasured: it is one search saved for each AI path asked again
on a later day with nothing it reads changed. Paths that cross systems where the owner has full intel go through the
live hostile-fleet scan and still keep the day. The rebuild-during-hash guard is not exercised by a test (no request
runs beside the rebuild parallel-for). B5's one-tick asynchronous path is still not built (B-28's reasons stand).

## Feature 2048: fleet trace

`src/fleet_trace.cpp` hooks each kernel in the manifest's `fleet_trace` table and records every worker span into the
same exported buffer as feature 16 (`SMT_TraceData`), under task ids 101 to 114. It calls each original once with its
one argument and changes no calculation. `tools/analyze_task_trace.py` and the profiling report name the ids. Feature
2048 can run alone or with 16. The buffer holds 16,384 spans; with both features on, a fleet-heavy save fills it in
fewer in-game days, so capture early.

How the kernels were pinned: `tools/fleet_kernels.py` measures each kernel by its run of unwind entries, hashes it,
lists its external references, checks that rdx, r8 and r9 are written before they are read (one-argument ABI) and
that the first five bytes relocate. Its `--fixture` mode writes `fleet_kernels.bin` from the reviewed manifest only.

Evidence (`research/private/4_6_0_6b23d65a/validation_build-balthazar.json`, DLL `13c21197…a91525` in
`build-balthazar\`): every applicable group passed, with the owned-process injection test skipped by the owner's
order. `fleet_trace_test` runs each of the 14 extracted kernels on five empty worksets, with the work state at
the end of a readable page and a no-access page after it. Unhooked, observed, through the trampoline and after
restoration, each one adds exactly one chunk to its claim counter and touches nothing else. Deliberate mutations,
each caught: one changed byte in the fixture (fingerprint), the fixture under the 4.4.6 build name (feature not
offered), an observer that publishes the wrong task id (record check), a wrong ABI in the manifest (access violation
on the guard page), a modified kernel in memory, a table above capacity, an empty table, kernels in non-executable
memory, and in the generator shuffled ids, a duplicate kernel, a forwarding kernel, a two-argument kernel, an unknown
ABI and an oversized table.

Not done: anything at runtime, the hook overhead in the game, and kernels whose workset is not empty (they run game
callbacks).
