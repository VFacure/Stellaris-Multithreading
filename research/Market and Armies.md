# A6 targets #5 (market) and #7 (armies) on the safety net

M-63 (Melchior), 2026-11-27. Build `4_6_0_6b23d65a`. Static recovery of the installed executable, plus one measured
benchmark of the safety net itself. Nothing was launched or injected into. Seam with Caspar (C-100/C-101): Feature2
bits 46 (market) and 47 (armies) are reserved for these two targets. Neither is used yet, because neither was built.

**Result: neither target was built, because on the net each would be no faster, or slower.** The measured cost of a
safety-net pass is larger than the market's whole monthly work, and larger than the one army part that is a pure getter.
Under the owner's bar, a change is rejected only when it makes the game slower, and the numbers below show that for
both splits. One option stays open for the armies: a full parallel re-implementation of their daily regeneration. It
is costed at the end, but its gain should be confirmed by the owner's profile first.

## What a pass of the net costs

`tests/safety_net_overhead_benchmark.cpp` (built into `build-melchior\`) runs real `run_guarded_country_split` passes.
The fence matches research_split's: N country objects of the 4.6.0 size (0x3c48 bytes), each its own heap block, plus
three globals. The work is a spin of a set length in the benchmark's `.engine` section. Each figure is the median of 200
passes, with 7 workers beside the caller, on the owner's machine. Two runs agreed to within a few per cent.

| Countries fenced | Empty pass | 1 µs per item: serial / net | 5 µs | 20 µs | 100 µs |
|---|---|---|---|---|---|
| 64 | 61 µs | 53 / 62-66 µs | 272 / 91-121 µs | 1,064 / 242 µs | 5,333 / 797 µs |
| 128 | 105 µs | 107 / 103-132 µs | 536 / 192 µs | 2,124 / 419 µs | 10,819 / 1,569 µs |
| 256 | 210-306 µs | 208 / 200-228 µs | 1,058 / 342 µs | 4,293 / 772 µs | 21,652 / 3,224 µs |

**The rule this gives for A6.** A pass costs about 0.8 µs per fenced country, mostly the fence's page protection going
up and coming down. It breaks even at about **1 µs of work per item**, and it pays at about 5 µs per item and above,
where it is 3 to 7 times faster than serial. A target whose per-item work is below a microsecond, or whose whole serial
work per pass is below a few hundred microseconds, loses time on the net. (The first unwarmed run measured 8-28 ms per
pass at 64 countries: a cold pool. The benchmark now warms up first. The game's passes run warm.)

## #5, the market

### What the code does

The A2 label "market and fluctuations" (C-91) is half wrong. Both routines run once a month, from
`CGameState::MonthlyUpdate` (`0x2fd2da`, `0x2fd2e2`), and they are the **monthly trade orders**, not price fluctuation.

**`0xa065f0` (flag 1), the orders.** `rcx` is the market (`[[0x3340908]+0x950]`). The routine clears two per-country,
per-resource tables (`+0xa8`/`+0xb0` and `+0xc0`/`+0xc8`) and resizes them through `0x45f820`. Then it walks the market's
48-byte order entries (`+0x60`, count `+0x6c`): `+0x08` the deal, `+0x10` the resource, `+0x18` buy (0) or sell (1),
`+0x1c` the country id, `+0x20` the amount. For each order it:

1. looks the country up in the registry (`0x3340f38`), and skips it unless `0x7b7c00` (the country's flags, `+0x2ef0`
   bit 9) and `0xa06480` (affordability: the market's own enabled virtual, then the price, then
   `0xa05e90`/`0xa05a20` against the country's stock) allow it;
2. prices it with `0xa04f20(market, out, amount*100000, deal, 1)`, rounded up to whole units;
3. adds the amount and the energy price into the two tables at the country's index, and into the market's
   per-country net map (`+0x38`, FNV-1a on the country id, 48-byte buckets at `+0x40`, new rows inserted by `0xa08b20`);
4. because the flag is 1, records the volume through `0xa04790`: `add dword [table + resource*4], amount` into the
   market's per-country buy or sell volume table (`+0xe0` or `+0xf8`, grown by `0xa04610`/`0xa04700`).

The same routine runs with flag 0 from `0x2f3250` ("Recalc cached data") on load and recalculation. It records no volume.

**`0xa06e70`, the settlement.** It collects the country ids of the net map, sorts them (`0xa07ff0`), and for each live
country and each resource with a nonzero net calls `0xa07b20(market, record, |net|)` with a record of vtable `0x250e5f0`
(resource, sign, country). Then it zeroes the row. This writes the countries' stocks, so it is serial by nature.

### The split would be correct

The pricing is a pure getter, and no order's price depends on an earlier order:

- `0xa04f20` writes only its output and its stack. Its callees are `0xa055d0`, which reads the galactic price array
  (`+0x28`) or the internal-market map (`+0x128`) and writes its output; `0xc18eb0`, which reads the market-fee defines
  (`0x337e860`, `0x337e930`, `0x337e938`) and writes its output; and `0x626f70`, a game-rule evaluation (rule `0x50`,
  script).
- The loop writes only the order tables, the net map and the volume tables (`+0xa8..+0xc8`, `+0x38..+0x50`,
  `+0xd8..+0x100`). It never writes `+0x28` or `+0x128`, which the price reads, and no country stock changes before
  `0xa06e70`. So every order's checks and price could be computed ahead, in parallel, and the loop replayed in order.

### Why it was not built

- **Work.** Once a month, one pass over the active monthly orders. Each order is two price evaluations (each a few
  hundred instructions, one script game-rule check, and one step of `0xc18eb0` per market batch of the resource), one
  affordability check and three hash probes. At an estimated 2 to 10 µs per order and about 100 orders, that is
  0.2 to 1 ms a month, or roughly 10 to 35 µs per game day. The order count is an estimate, because no order list was
  read from a save.
- **What the net returns.** In the late game, with 128 to 256 countries fenced, a pass costs 105 to 300 µs before any
  work. The best case saves about 0.15 to 0.8 ms a month: at most 0.01 to 0.03 % of a late-game tick.
- **What it costs.** Two hooks, one on `0xa065f0` and one on the price routine `0xa04f20`, which the GUI's market window,
  the AI's trade planner (`0xceac90`) and script effects also call, so every one of those calls would pay a check. A
  script game rule would also run on workers outside the AI update window, where no other feature runs script yet.
  The expected gain is too small to measure, and the risk is not zero, so this does not meet the bar.

## #7, the armies

### What the code does

`CGameState::DailyUpdate` copies every army id from the army manager (`[mgr+0x400]`, count `[mgr+0x40c]`). It runs the
engine's own parallel army pass over that list (`0x34a1e0`, the `DailyUpdate` span), then this serial loop
(`0x2fb5e0..0x2fb663`) over **every army**: registry `0x3340f60`, the army's validity virtual, `0x8ecc90(army, date)`,
then `0x8eb110(army)` and, for a dead army, `0x33d0d0` queues its removal.

`0x8ecc90` is the army's regeneration. Its unwind data splits it at `0x8ece66`; it continues to `0x8ed40e`. Step by step:

1. Health 0 or not deployed (`+0x140 <= 0`, `+0x2c1 == 0`): nothing.
2. The kill checks. An army whose type has `+0x33c` (and an owner that allows it) checks the
   `CanGenerateArmyFromSpecies` rule (`0x6282c0`) one day in 30 (`(year*360 + day + army id) % 30`, as C-100 found). An
   army whose type has `+0x338` checks its planet's validity virtual. A failed check tail-calls `0x8eb8c0`, which logs
   `A%u TBK` and sets health to 0.
3. If the army's refresh byte `+0xd8` is set, it clears it and calls `0x706ad0`, which invalidates the army's modifier
   node through the cascade routine `0x2d18c0` (modifier_cascade_gate's hook).
4. It looks up the planet (`+0x170`), its combat object (`0xde29c0([planet+0x10f8])`), the owner (`+0x184`) and the
   fleet (`+0x174`), and skips the rest when the owner's virtual says so.
5. **Health.** If health is below the maximum (`+0x148`), and the army is not in combat on its planet (two virtual
   calls) or on a ship, health grows by `max × define[0x337ebf0] / 30` (the fixed-point divide by 3,000,000), clamped to
   [0, max]. An army that reaches 0 here is logged `A%u killed by regeneration`.
6. **Morale.** `0x466df0(type, out, army+0x380)` gives the maximum morale: a 43-byte head and fixed-point arithmetic on
   the type (`+0x350`) and the define `0x337ebc0`. If the type has `+0x33d`, morale (`+0x158`) grows by
   `max × define[0x337ebc8] / 30` toward the maximum. Otherwise it is set to the maximum. Either way it is clamped to the
   maximum.

The routine writes only its own army (`+0x140`, `+0x158`, `+0xd8`), apart from the cascade call and the kill log.

### Why the getter split was not built

The Star's shape for this kind of routine is a pure getter on the net, with the routine's own writes kept serial. The
only pure getter here is the maximum morale, `0x466df0`. It is a few dozen instructions, so about 20 to 50 ns per army:
some 60 to 150 µs a day for 3,000 armies. A pass over 128 to 256 fenced countries costs 105 to 300 µs, which is more
than the getter's whole daily work. **The game would be slower.** The rest of the routine cannot go on the net as it is.
It writes its army, and an army object can share a 4 KB page with a country. A run abandoned there would already have
written part of its army, and the serial rerun would regenerate it a second time.

### The one open option: a parallel re-implementation of the regeneration

The whole routine costs an estimated 0.1 to 0.3 µs per army (four registry lookups, four to six virtual calls, two
fixed-point divides), so about 0.3 to 1 ms a day at 3,000 armies. A split could be built that is safe:

1. A DLL pre-pass on the pool (no fence needed, since it writes only its own arrays) computes, for every army, the
   engine's new health and morale with the same fixed-point arithmetic. It also flags an army for the engine's own
   serial call when any of these hold: its rule or planet check is due today, its refresh byte is set, it is in combat,
   its owner or fleet virtual returns anything but the common answer, or its health reaches 0.
2. The serial loop writes the two values for every army that was not flagged, and calls `0x8ecc90` for the rest.
3. A differential test against the relocated engine routine, over recorded army fixtures, plus mutations.

Expected gain: at most 0.2 to 0.8 ms a day, which is 0.1 to 0.5 % of a 150 ms late-game day. The cost is about 150
instructions of engine arithmetic re-implemented, and the virtual calls proven read-only. **Before building it**, the
owner's profile (C1, feature 16 with `smt_sample.exe`) should show the `ARMIES_SERIAL` bucket of the engine's tick
table at 0.3 % of the tick or more. If it is smaller than that, the change has no gain worth the risk. This is the next
step for #7, and it fits the one test sitting.

## Files

- `tests/safety_net_overhead_benchmark.cpp`: the benchmark above. Its line in `tools/build.ps1` builds it into the
  output folder. It is not a pass/fail test, so `test.ps1` does not run it.
- This note, and the #5/#7 rows of `research/Serial Targets.md`.
