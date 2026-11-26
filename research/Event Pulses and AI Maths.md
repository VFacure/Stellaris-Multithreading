# Event pulses and AI maths (C7, C8): what is mapped on 4.6.0

Backlog tasks C7 (spread the periodic event pulses across days, cache repeated trigger results within a day, engine
side only) and C8 (cheaper approximate maths for AI scoring, threat and fleet power). Started in M-59. Neither has a
feature built yet. This note holds what was recovered, so the next item starts from it.

## C7: the periodic pulses

- **Pulse names.** All eight pulse on_actions (`on_monthly_pulse`, `on_yearly_pulse`, `on_five_year_pulse`,
  `on_decade_pulse` and their `_country` forms) are matched by name in one routine, `0x543880`, the on_action database's
  loader. It stores each one's pointer in a slot of the database object: from the object pointer it is given,
  `on_monthly_pulse` at `-0x78`, `on_yearly_pulse` at `-0x70`, `on_monthly_pulse_country` at `-0x40`,
  `on_yearly_pulse_country` at `-0x38`, the decade and five-year slots around them.
- **How the loader is reached.** Only through a virtual-base adjustor thunk at `0x544490` (`movsxd rax,[rcx-4] ;
  sub rcx,rax ; jmp 0x543880`), so the database instance is not referenced directly. It has to be found through the
  class's RTTI (`tools/rtti_inventory.py`) or by catching a reader of the slots. That is the next step.
- **What the engine already spreads.** Each country's daily update (`0x7bdd90`) runs a monthly slot only when
  `id % 30` equals the day (`research/Country Daily Split.md`, row 5), so part of the country month is already spread.
  Whether `on_monthly_pulse_country` fires there or in `CGameState::MonthlyUpdate` (`0x2fcfc0`, which does not name it)
  is not settled.
- **Planet events.** The planet `mean_time_to_happen` events run daily per planet in `0xf23c00` and `0xf23fb0`
  (`research/Weekly AI.md`). A rate-preserving spread (an AI planet checked one day in seven, with seven days'
  probability) needs the MTTH evaluation `0xf23090` / `0xf22ea0` recovered.
- **Trigger caching.** Caspar's `rule_cache` and `opinion_cache` (`research/Rule and Opinion Caches.md`) are the
  precedent: an answer is kept only within a day and only where the evaluated trigger reads no state the day can
  change.

Ranked next steps:

| # | What | Expected gain | Risk |
|---|---|---|---|
| 1 | Find the pulse slots' reader for AI countries and move each AI country's monthly and yearly country pulse to its own day (index mod 30, the engine's own monthly slot); the player keeps day 1 | Medium: the first of the month is the slowest day | Medium: a mod's monthly pulse on an AI fires up to 29 days later in the month; still once a month |
| 2 | Planet MTTH events for AI planets one day in seven with seven days' probability | Medium | Medium: event timing on AI planets |
| 3 | A day cache for event `trigger` blocks that read only scope-local, day-stable state | Unknown until the trigger classes are mapped | High: deciding which triggers are pure needs `tools/map_script_classes.py` per trigger |

## C8: AI maths

- **Threat estimate.** `CalcMilitaryPowerOfHostileFleet` is `0xcb0bc0` (M-58 found its boss branch). It is called twice,
  from `0xcb0e90`, and calls `0xd88770`, `0x7d0180`, `0xd968b0`, `0x96d210`, `0xd948d0`, `0x96ada0`, `0x7e5a40` and
  `0x96d2e0`. What each computes, and how often per AI day, is not mapped.
- **War score distance.** `CalcGoingToWarScoreAgainst` (`0xd519f0`) asks for a path distance through `0xb6b120` and the
  engine's path cache `0x622ae0`; Balthazar's B-29 day cache of the general path request covers part of that cost.
- **Fleet power.** The fleet's cached military power (the getter M-58 pinned) already caches the per-ship sum; an
  approximate path would only help where a caller sums ships itself.

Ranked next steps: map `0xcb0e90`'s loop and the callees above to find a per-fleet sum that can be read from the cached
power instead (gain: medium if it runs per hostile fleet per AI per day; risk: low, inexact AI is no cost), then the
AI's economic scoring.
