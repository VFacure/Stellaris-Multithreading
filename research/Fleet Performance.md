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
| 4 | **AI ships on a weekly cadence** for task 101, through Melchior's `ai_cadence_skip(country)` (M-53): AI-owned ships run their daily self-update on their country's cadence day only, with the per-day amounts (repair, experience) multiplied by the days skipped | Up to six sevenths of task 101 for AI ships | Medium: the per-day amounts must be found and scaled, or AI fleets repair more slowly; needs the repair and experience routines in `0xdb3670` mapped | B-24: per-ship routine mapped to its ten calls (below); the repair and experience amounts are not yet identified, so nothing is built |
| 5 | **Ship auras without the quadratic dedupe**: replace `0xdd1470`'s linear-search insert with a seen-set; skip ships whose nearby lists hold no aura source | Removes the S² term per system; matters with large stacks in one system | Medium: a 1.4 KB rewrite with exact result order to keep | Open: the 1.4 KB rewrite needs its own task |
| 6 | **Defer forced pathfinding rebuilds to the daily gate**: the writers that call the builder directly (`0x985ed0`, `0xa9a970`, `RecalculateCachedData`) set bit 0 and leave the rebuild to `0xa0ea40`, so several hyperlane edits in one day rebuild once | One full all-pairs rebuild saved per extra edit in a day | Medium: anything that reads the table between the edit and the gate must tolerate the old table | B-24: the three direct sites and a 15-byte deferral patch are ready (below); not built, because two of the routines read on after the rebuild |
| 7 | **Merge single-ship fleets** of the player when the owner spawns them, or batch per-fleet work for fleets that share a system and an order | Per-fleet work (tasks 105, 107, 109, 110, 114, map icons) drops by up to the merge ratio | Gameplay-visible if automatic; better as a profile-driven engine batch | Open: needs a profile-driven batching design |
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
