# Serial stretches of the 4.6.0 tick, ranked

C-91 (Caspar), 2026-11-25. Build `4_6_0_6b23d65a`. Static analysis only: Stellaris was not launched, injected into or
profiled. Addresses are RVAs of that exact executable.

## How this was found

1. **The tick routines.** The RTTI names of the engine's parallel-for lambdas name the functions that build them
   (`DailyUpdate@CGameState`, `MonthlyUpdate@CGameState`, `MonthlyUpdateSerial@CCountry`). Following each lambda's
   `std::function` constructor up the direct-call chain ends in one large routine:
   `CGameState::DailyUpdate` = `0x2f8660` (15,322 bytes, 377 direct calls),
   `CGameState::MonthlyUpdate` = `0x2fcfc0` (6,014 bytes, 122 calls), and the caller of
   `CCountry::MonthlyUpdateSerial`'s relations parallel-for, `0x7c1f50` (3,880 bytes).
2. **The engine's own phase names.** The executable carries a 43-entry tick-timing table (pointer table `0x250bc50`,
   written as CSV by `0x1c4db0` under the header `DATE,FULL_TICK,`). Its serial buckets are `COUNTRY_SERIAL`,
   `PLANET_SERIAL`, `SYSTEMS_SERIAL`, `FACTIONS_SERIAL`, `POPS_SERIAL`, `POP_GROUPS_SERIAL`, `POP_JOBS_SERIAL`,
   `FLEET_SERIAL`, `MICRO_FLEET_SERIAL`, `MICRO_FLEET_COMBAT_SERIAL`, `SHIPS_SERIAL`, `ARMIES_SERIAL`, `TRADE_SERIAL`,
   next to their `_THREADED` twins and `ECONOMY`, `MODIFIERS`, `MARKET`, `CALC_BORDERS`, `AI_*`. The developers split the
   tick the same way; the stretches below fall into those buckets.
3. **The map.** `tools/map_serial_stretches.py` lists every direct call of the three roots and, per callee, the bounded
   static subtree (depth 4): functions reached through direct calls, their code bytes, and whether the subtree builds
   any `SPdxParallelFor` callable (that work is already on the engine's workers). Output:
   `research/private/4_6_0_6b23d65a/serial_stretches.json`. Each top callee was then labelled by the engine's own
   source-file and message strings, and each call site checked for the loop that drives it.

Code bytes are a proxy, not time. The owner's profile (feature 16 plus `smt_sample.exe`, task C1) is what turns this
ranking into a measured one; it should be re-sorted then.

## What makes a stretch serial

Every large serial subtree below does at least one of these, which is why the engine keeps it on the main thread:

- fires script: `on_action`s, events, `CGameRules::` script hooks (`CanScavengeDebris`, `CanAddClaim`,
  `CanGenerateArmyFromSpecies`, `.Evaluate`), scripted triggers and effects;
- posts player messages (`Failed to post message type %s`, `MESSAGE_*`);
- draws random numbers. The engine asserts `Calling random outside of the main thread!` and
  `Calling random inside forbidden area!`; `CGameState::MonthlyUpdate generated %i random numbers` logs the draw count;
- creates or destroys objects (`Killing Country %u`, fleets going MIA, ships upgraded to new designs).

Single-player removes cross-machine determinism, but not these: two threads firing scripts or drawing from the one RNG
would race and corrupt state. So no stretch can be wrapped in a parallel-for as it is. Each needs to be **split**: the
pure calculation part runs in parallel, then the script, message, RNG and create/destroy part replays serially in the
original order. Recovering that split is the work of each A3/A6 task.

## Ranking

Gain is the expected share of serial tick time removed, from loop size times subtree weight (high, medium, low).
Risk is how much hidden shared state the split must prove absent.

| # | Stretch (bucket) | Where | Static weight | Gain | Risk | Split that could work |
|---|---|---|---|---|---|---|
| 1 | **Per-country daily update** (`COUNTRY_SERIAL`) | Loop `0x2fa590..0x2fa708` over all countries; per country `0x7bdd90` (`CCountry::DailyUpdate`), then `0xa75e30(country+0x3b08)`; dead countries are killed in the same loop | 662 KB, 753 functions | High: runs for every empire every day | High: edicts expiring and becoming invalid, government, messages, on_actions, bypass updates | Recover `0x7bdd90` into its sub-calls; run the read-only evaluations (edict `potential`/`allowed`, timers due) for all countries in parallel into a per-country result array, then apply the effects serially in country order. Combines with A4 (one AI empire per thread) and C3 (AI weekly) |
| 2 | **Per-fleet daily update** (`FLEET_SERIAL`) | Loop `0x2fb270..0x2fb327`; per fleet `0xd76150` (`fleet.cpp`: MIA return, evade hostile, arrival effects) | 467 KB, 481 functions | High in the late game (fleet count) | Medium: messages and MIA state changes, but most fleets take no branch on a given day | Parallel pre-pass deciding which fleets need any action today (MIA timers, hostile presence), serial pass only over those. Hand to Balthazar's line B where it overlaps B1 |
| 3 | **Galactic community** | Once per day, `0x6cbec0` (`galactic_community.cpp`) | 387 KB, 338 functions | Low to medium: one object, but heavy when the senate is in session | High: resolutions are script | Cache resolution `potential` evaluations within a day (C7 overlap). Not a parallel target |
| 4 | **Ships monthly** (`SHIPS_SERIAL`) | Monthly loop `0x2fde70..0x2fdf63` over countries; `0xd76bb0` (navy size, ship upgrades to the latest design) and `0xd76470` (bioship growth) | 145 KB + 93 KB | Medium: monthly, but every ship | Medium: upgrades replace designs; naval capacity reads only the country | Naval-capacity sums are pure per country, so parallel per country. Design upgrades stay serial |
| 5 | **Market and fluctuations** (`MARKET`) | Monthly, once: `0xa065f0` (per-country market loop with virtual callbacks) and `0xa06e70` (`market.cpp`, price fluctuations) | 284 KB + 278 KB | Low to medium: monthly | Medium | Per-country market contribution looks like a reduction. Recover `0xa06720` loop body first |
| 6 | **Wars and peace offers** | Daily loop `0x2f8c14..0x2f8daa`: `0x9e62a0` (`peaceoffer.cpp`), `0x9e6a00` (`war.cpp`, war end, outcomes) | 94 KB + 53 KB | Low: few wars | High: on_actions, status quo | Not a parallel target; skip work for wars with no change today |
| 7 | **Per-army daily** (`ARMIES_SERIAL`) | Loop `0x2fb5e0..0x2fb663`, `0x8ecc90` (`army.cpp`, `CanGenerateArmyFromSpecies` game rule) | 273 KB | Low to medium | Medium: game-rule script | Cache the game-rule result per species and day (C7) |
| 8 | **Debris, megastructures, delayed events, federations, trade deals, starbases** | Debris `0x2fbc20` (`CanScavengeDebris`), megastructures `0x2fb950`, delayed events `0x2fbb40`, federations `0x2f8f42` / monthly `0x2fdb70`, trade deals `0x2fd140`, starbases `0x2fdaf2` | 15-278 KB each | Low each | Mostly script or effects | Coalesce or cache (line C); not parallel targets |
| 9 | **`CCountry::MonthlyUpdateSerial` body** | `0x7c1f50`: `0x7c2e80`, `0x6f1f90` (council agendas), `0x8ceff0` (subject integration), `0x7c35f0`, `0x7e8930` | 85 KB, 81 KB, 73 KB | Medium: monthly, every country | High: government and subject effects | Same split as #1, monthly |

Not on the list because the engine already parallelises them: the modifier recalculation (`RecalculateModifierTrees`,
`PostClearPreCalcModifiers` lambdas), the colony and pop-group demography passes (`NColonyUpdate::DailyParallelUpdate`
/ `MonthlyParallelUpdate`), the planet manager's job passes, the per-ship/leader/army `DailyUpdateSelfDontReadOthers`
functors, the AI parallel update, borders and sectors. Their gains are in line C (less often) and in the existing
features 4, 8, 32.

## What A3 needs next

Target #1 first. The order of work:

1. Recover `0x7bdd90` call by call: which sub-calls only read the country and the game state, and which post messages,
   fire on_actions, draw random numbers or change other countries.
2. Find the read-only head: the checks that decide whether anything happens today (edict expiry dates, validity
   checks). These are the parallel pre-pass.
3. Hook the loop's call (`0x2fa6d9`), not the loop: run the pre-pass for every country through `parallel_for`
   (`src/parallel_pool.hpp`, guarded by the multiplayer check), then call the original `0x7bdd90` serially, in the
   original order, with the pre-computed answers. Differential test: the serial original against the split on recorded
   country fixtures, plus mutations.

The pool and the guard this needs are built and tested (C-91). Step 1 is done, and so are the per-country random
streams and the split machinery (deferred calls replayed serially in country order). No engine subtree runs on a
worker yet. The state of each wall and the next step are in [Country Daily Split](Country%20Daily%20Split.md).

## C-100: targets 3, 4, 5 and 7 against the safety net (Caspar, 2026-11-26)

The question for each was whether the C-99 safety net, a process-wide read-only fence over every country object and
the watched globals, can carry a parallel run of the target. It cannot for any of the four, for a different reason
each. All addresses were read from the installed 4.6.0 executable; nothing was launched.

| # | Target | What the code does | Why the net does not carry it | What would |
|---|---|---|---|---|
| 7 | Per-army daily `0x8ecc90` | The game rule (`CanGenerateArmyFromSpecies`, evaluated at `0x6282c0`, called from `0x8ecde9`) runs only when `(year * 360 + day of year + army id) % 30 == 0` (`0x8ecd61..0x8ecd8d`), for an owner whose type flags allow it (`[country+0x2ee8]+0x80` bit 1) | Nothing to split: the engine already spreads the rule over the month, one army in 30 a day. A per-day cache would serve only armies of the same owner and species that share a day of the month | Nothing worth building; the C7 trigger cache covers what the rule's script asks. Closed |
| 4 | Ships monthly, loop `0x2fde70..0x2fdf63` | Per fleet, not per country: the loop walks an id array of the game state (`[state+0x2f0]`, count `[state+0x2fc]`) through the registry at `0x333e920`, the one the threat sum `0xcb0e90` uses for a system's fleets. For every live one whose owner's type has `[country+0x2ee8]+0x86` bit 0 it calls `0xd76bb0` (2,913 bytes; allocator traffic, `0x80d4c0`, `0xdc6890`, block copies through `0x21dcc30`) and `0xd76470` (1,850 bytes), with a global "in this pass" byte saved and set around the pair. Neither routine references a string, so C-91's labels (navy size, design upgrades, bioship growth) are unconfirmed | The work writes its own fleet and what hangs off it, which the net does not fence. The object is over 1.1 KB (owner id at `+0x448`), so several share a 4 KB page, and the net leaves a run's own pages open: neighbours on them would be unwatched | A fence per object kind with sub-page ownership, or a recovered split of `0xd76bb0` into a pure head and a serial apply |
| 5 | Market, `0xa065f0` | Clears the market object's accumulator arrays (`[rdi+0xa8]`, `[rdi+0xc0]`), then walks the market's 48-byte participant entries (`[rdi+0x60]`), looks each country up and adds its contribution into those arrays through virtual callbacks | A reduction into one shared object: every country's run writes the market, so the net would discard every run | Per-country private accumulators merged in order after the join, which means recovering the callbacks' write set first |
| 3 | Galactic community `0x6cbec0` | One object, once a day; resolutions are script | Not a parallel target (C-91) | A within-day cache of resolution `potential` evaluations, which is C7's scripted trigger cache (M-61) outside the AI update |

None of the four was built, because each needs one of those larger pieces first. The next parallel targets on the
net are the getters of `0x8e3250`, `0x7c0d30` and `0x7bedb0` that the combined A3 run shows touching only their own
country.

**C-102: target #4 built, off by default** (`ships_monthly`, second word bit 6; `research/Country Daily Split.md`, *A7*).
The net gained the sub-page fence, so each fleet is its run's own range. Two corrections to the row above: the loop
calls three routines per fleet, not two (the update `0xd77720` always, then the pair for a flagged owner), and a CFleet is
`0x13a8` bytes (its deleting destructor `0xd71f70`), not about 1.1 KB. Each of the three has exactly one caller, this
loop, and a CFleet's validity virtual answers true. `tools/ships_monthly.py` checks the loop. It waits for evidence on a
fleet's ships, which the fence does not cover, and for the profile, because every own write is stepped.

## M-63: targets 5 and 7 measured against the net's own cost (Melchior, 2026-11-27)

The detail is in [Market and Armies](Market%20and%20Armies.md). A measured pass of the safety net costs 60 µs with 64
countries fenced, 105 µs with 128 and 210-300 µs with 256, and breaks even at about 1 µs of work per item
(`tests/safety_net_overhead_benchmark.cpp`). Both targets fall below that:

| # | Target | What the recovery adds | Decision |
|---|---|---|---|
| 5 | Market, `0xa065f0` and `0xa06e70` | Once a month, the monthly trade orders, not price fluctuation: each order is priced (`0xa04f20`, a pure getter, order-independent), added to the market's tables and volume ledger, then `0xa06e70` settles each country's net into its stock | Not built. About 0.2-1 ms of work a month, below the net's cost of a pass plus two hooks on a price routine the GUI and the AI also call |
| 7 | Armies, `0x8ecc90` | Every army, every day: the kill checks (1 day in 30), then health and morale regeneration, writing only the army. The one pure getter, maximum morale `0x466df0`, is a few dozen instructions | The getter split would be slower than serial, so not built. A parallel re-implementation of the regeneration (0.2-0.8 ms a day at most) waits for the profile to show `ARMIES_SERIAL` at 0.3 % of the tick or more |
