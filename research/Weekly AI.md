# Weekly AI (task C3, with C5 folded in)

2026-11-25. Build `4_6_0_6b23d65a`. Static analysis and standalone tests only: Stellaris
was not launched, injected into or profiled. Addresses are RVAs of that exact executable. Feature bits `65536`
(`weekly_ai`, the planner) and `131072` (`weekly_jobs`, colony job reassignment). Both ask one predicate,
`ai_cadence_skip(country)`, which also keeps an AI empire at war on a daily cadence.

## Summary of the C3 layers

| Layer | Result | Bit |
|---|---|---|
| AI planner weekly, on the empire's own weekday (C5) | Built | `65536` |
| 1. AI at war plans daily | Built: the engine's `is_at_war` test is part of the predicate, so it covers every weekly gate | — |
| 2. Country economy recompute | Nothing to gate: the budget kernel runs **monthly** (and once at load), not daily | — |
| 3. Planet job reassignment | Built: AI colonies reassign jobs on the owner's weekday | `131072` |
| 4. Planet daily update | Not gated: it is planet `mean_time_to_happen` events; a weekly gate cuts AI event rates about sevenfold, which changes what mods' events do | — |
| 5. Modifier refresh (with C4) | Not done this item: the triggered planet modifiers ride an engine-built per-day planet list whose selection is not yet recovered; C4 is a task of its own | — |

The details, evidence and the proof of each built layer follow. The earlier planner section comes first.

## What was built (the planner)

Every AI empire's **planner** runs on one day of each week, on that empire's own weekday. Any empire a human controls
runs every day, as before. The weekday is the country index (low 24 bits of the id) mod 7. Indices are mostly
contiguous, so each weekday carries about a seventh of the empires, which is task C5 ("each AI empire evaluates on its
own day"). On its off days an AI empire keeps its last plans and the cached values its ministers computed.

| Part | Where |
|---|---|
| Gate and the shared predicate | `src/weekly_ai.hpp`, `src/weekly_ai.cpp` |
| Hook | `SMT_Initialize` (`src/extension.cpp`) hooks the base planner when bit `65536` is requested |
| Manifest | `weekly_ai` section and feature entry in `research/builds/4_6_0_6b23d65a/manifest.json` |
| Checks and fixture | `tools/extract_weekly_ai_fixtures.py` writes `research/private/4_6_0_6b23d65a/weekly_ai_dates.bin` |
| Test | `tests/weekly_ai_test.cpp` (group "weekly AI" in `tools/test.ps1`) |

## The routines (recovered on 4.6.0)

**How the engine tells AI from player.** The script trigger `is_ai` (id `0x47b6`, registered by name at `0x1befc7`)
is built by factory `0x12b650` with vtable `0x27491c8`. Its evaluator `0x1af4af0` answers "AI" when the country's
human-player count at `+0x35dc` is zero. (The array of controlling players is at `+0x35d0`; the kill loop
`0x2fa677` walks the same array.) The gate uses exactly that test.

**When the AI runs.** The game loop `0x623150` calls the tick `0x2ecf40` with the `CGameState*` global `0x3340908`.
A day has ten sub-ticks (`[state+8] mod 10`). At sub-tick 0 the tick adds 24 hours to the `CDate` at
`state+0xc0` (`0x2ed225`), then runs the daily update. At sub-tick 4 it calls the AI update `0x300080`. That
routine walks the country list (`state+0x350`) and makes sure each country has a `CCountryAI` (constructor
`0xc78da0`, country id stored at `+0x328`). It collects the active ones (`[ai+0x378]`) and runs them through
`0xc91d10` → `0xc91f70` → `0xc92530`. That last routine either runs them serially or through the `CUpdateAIFunctor`
parallel-for (kernel `0xc93860`). Each runner calls the AI's vtable slot 8 (`+0x40`), and every caller ignores the
result. Afterwards, on the main thread, `0x300080` applies each AI's queued actions (`+0x530`, count `+0x53c`).

**The country AI update** `0xc79860` (slot 8 of `0x25a9b78`):
1. resolves its country (id at `+0x3a0`) through the country registry `0x3340f38`;
2. clears its per-day scratch (`+0x4c0`, `+0x4d8`);
3. returns unless the AI is active (`+0x378`, `+0x379`), the country is valid (`0x7b7c00`), and the country is AI, or
   human under the AI debug flags `0x2a2a192`/`0x2a2a193`;
4. tail-calls the **base planner** `0x1cb0f70`. That routine walks the AI's ministers (`+0x348`, count `+0x354`) and
   runs each one through its virtuals.

The planner is reached only through that tail call (one branch reference, no other caller found).

**Why the planner is the hook.** Gating it leaves steps 1-3 running every day: the scratch reset and the engine's own
AI/human test. Only the ministers' work is held back. It is per country, already separated from the human player by the
engine, and it is a plain function call with one argument, so a MinHook detour on its entry is enough. Every other AI
class that might share the base planner passes through, because the hook gates only objects whose vtable is the
country-AI vtable.

## The gate

`ai_planner_entry(ai)`:
1. checks that the object's vtable is the country-AI vtable, then
2. looks the country up exactly as the update does (index = id low 24 bits, bound-checked against the registry
   count; the entry's object must carry the full id), then
3. asks `ai_cadence_skip(country)`. On true it returns 1 without planning (the value the update returns when it does
   not plan); otherwise it calls the original.

`ai_cadence_skip(country)` is true only when all of these hold:
- the feature is armed;
- the multiplayer guard reads single-player (`parallel_work_allowed()`);
- the country is AI (`+0x35dc == 0`);
- today is not its weekday.

"Today" is `(date - 0x29c55c0) / 24` from the live `CDate`. The engine moves that value once per day, before the daily
tick, so the answer is the same all day, from any thread. The predicate takes no lock, allocates nothing and writes
nothing.

**Seam with the project.** Agreed by message, recorded in the project's history. This feature never hooks the
per-country daily loop `0x2fa590..0x2fa708`, its call `0x2fa6d9` or `CCountry::DailyUpdate` `0x7bdd90`; those are
The project's. His parallel pre-pass may call `ai_cadence_skip(country)` read-only. An earlier change
row 4 will call it the same way.

## Proof

- **Bytes.** The DLL checks the planner (1,105 bytes) and the country update (267 bytes) against their reviewed
  SHA-256 before hooking. It refuses (status 3) if either differs, and it refuses on a build without the multiplayer
  guard.
- **Fields from the instructions.** `tools/extract_weekly_ai_fixtures.py` checks the manifest against the bytes:
  - the update's only jump out is the tail call to the planner;
  - it tests `[rsi+0x35dc]` and reads its id at `+0x3a0`;
  - its lookup loads `0x3340f38`, with count `+0x20`, entries `+0x18`, 16-byte entries and the object at `+8`, matched on `+0x20`;
  - the `is_ai` evaluator tests the same `+0x35dc`;
  - the date helpers subtract `0x29c55c0` and use 24-hour days and 360-day years;
  - the AI constructor stores the vtable, whose slot 8 is the update;
  - the game loop passes `0x3340908` to the tick;
  - the tick takes `state+0xc0` and adds `0x18` to it.

  Thirteen wrong manifest values were each refused: human-player offset, AI-country offset, country-id offset,
  registry count, registry entries, entry stride, vtable, epoch, hours per day, registry global, game-state global,
  date offset and a misaligned date entry. A moved planner address was refused as well.
- **Engine date helpers, unmodified.** `weekly_ai_test` runs the engine's absolute-day (`0xa62230`) and day-of-week
  (`0xa62080`) helpers from the extracted bytes. It checks them against `engine_day()` for 578,743 dates: 400 years of
  days at four hours each, plus the far end of the `int32` range.
- **Behaviour.** A fake image puts the game-state, registry and multiplayer globals at their RVAs. The galaxy has 23
  countries (3 human), with ids carrying a generation byte. Every day for 70 days, the real `ai_planner_entry` runs
  for every AI object, with a recording planner behind it. The results:
  - human countries planned 70 times;
  - each AI country planned 10 times, only on its weekday;
  - no weekday ran more than `ceil(23/7)` empires;
  - the decision was the same at hour 0 and hour 23;
  - eight threads asking concurrently agreed with the serial answer;
  - 1,200 runs were held back.

  Nine refusal paths plan normally: unarmed, multiplayer, another AI class, a stale id, an id past the registry count
  (with a live AI country placed there), no registry, no game state, a pre-epoch date, and a null country.
- **Mutations, each caught by the test** (12 of 12):
  - inverted weekday test;
  - inverted `is_ai`;
  - no multiplayer check;
  - no vtable check;
  - registry ignores the full id;
  - epoch not subtracted;
  - 23-hour days;
  - pre-epoch date accepted;
  - skip returns 0;
  - registry bound unchecked (first missed, then caught after the test placed a live country past the bound);
  - id read from the wrong field;
  - cadence 6.
- **Suite** on `build-lane3\` (DLL `cd8cfa50…6b6a5e`): every group passed except two. The adapter table fails on
  the 4.4.6 pin, waiting for the in-flight bits 4096/8192 (his edit, he was told). The owned-process injection
  test was skipped (the project's testing policy). Report: `research/private/4_6_0_6b23d65a/validation_build-lane3.json`.

## Risks

1. **The AI reacts up to six days late in peace.** Fleet orders and construction move weekly. This is the project's
   stated trade ("the player doesn't care about AI correct to the cent"). An AI empire at war plans every
   day, so military response in a war is unchanged; the first week of a war still starts from a plan up to six days old.
2. **Ministers that count updates rather than days** run seven times slower in game time. The interval of each
   minister was not recovered.
3. **The per-day scratch** (`+0x4c0`) is still cleared daily, but on off days nothing refills it. Its consumers were
   not recovered. Queued actions (`+0x530`) are untouched: an AI that did not plan queues nothing.
4. **Spreading uses the country index.** Indices are contiguous for empires created at galaxy start. Dead or late
   countries (rebels, awakened empires) can make one weekday heavier, by a few empires at most.
5. **Runtime is unproven.** Real minister state, saves and loads across a skipped day, and the gain itself are all
   untested. The single profile (`docs/dev/PROFILING.md`, buckets `AI_*`) settles it.

## Layer 1: an AI empire at war plans daily

The script trigger `is_at_war` (id `0x4817`, registered by name at `0x1bf940`) is built by factory `0x12d3f0`: creator
vtable `0x274d478`, whose slot 1 `0x1b7bce0` builds the trigger with vtable `0x27456d0`. Its evaluator (slot 3)
`0x1b03010` (40 bytes) makes the same scope-to-country call `0x425db0` as `is_ai`, then answers "at war" when the
country's war count at `+0x303c` is not zero.

`ai_cadence_skip()` now returns false for an AI country at war, so every weekly gate (the planner, the job pass, and any
later one) treats it as daily. The date part of the decision is still fixed all day; the war part changes the day a
war starts or ends. A caller that needs one decision for a whole day takes it once and keeps it (the project was told).

**Narrowed to a live front (feature `war_front_cadence`).** The war part now goes through `war_keeps_daily()`. With
the feature on, an AI empire at war keeps the daily rhythm only while it has a front: one of its fleets in combat, or
a fleet across a border with another empire at war (its fleet in that empire's system, or that empire's fleet in
its system), within the last `war_front_hold_days`, or a war joined within them. One pass over the fleet registry a
day decides it for every gate (`src/war_front.hpp`), so the answer is still fixed for the day, apart from a war
joined during the day, which makes the empire daily at once.

## Layer 2: the country economy recompute is not daily

`SUpdateCountryDontReadOthersParallel<0>` (kernel `0x1844810`) is reached through the parallel-for poster `0x1831540`,
`0x1811e00`, `0x180b050` and `0x17de010` from `0x17cd4b0`, whose only caller is `CGameState::MonthlyUpdate` (`0x2fcfc0`,
call at `0x2fd310`). `<1>` (`0x1844b90`) is reached from `0x30e010`, called by `0xa3ab20`, a data-referenced routine (the
load path). Per country, the kernel copies the current budget (`country+0x2100+0x18..`) to the previous one, clears it,
adds the contributions the monthly pass prepared, and finalizes. It already runs once a month for every empire, which is
coarser than the weekly target, and gating it would change the monthly payout itself. Nothing is gained by a gate.

## Layer 3: AI colonies reassign jobs on the owner's weekday (bit `131072`)

**The routines.** `CGameState::DailyUpdate` calls the daily job pass `0xf66ae0` (123 bytes) once a day, at `0x2faa34`,
with the colony manager (`state+0x398`), run flag 1 and the date. The pass reads only two manager fields, the colony-id
list (`+0x8`) and its count (`+0x14`). When the flag equals the byte at `0x2a2a1be`, it passes the list as a
`[begin, end)` range to the job driver `0xc2f8a0` (883 bytes). The driver prepares each live colony in the range, then
collects them (`0xc382a0`), runs the job-assignment passes (`UpdatePopGroupsWithPossiblePreCalcFlags` `0xc38950`, then
`0xc37aa0`, `0xc3c6e0`, `0xc40a90` and the rest), and ends by clearing each colony's jobs-dirty bit (`0x10` at
`+0x1210`). It processes **every** colony in the range, every day. About twenty engine sites set the dirty bit
(buildings, districts, pop changes), and the engine also calls the driver with single-colony ranges (`0xefb450` and its
callers), so a short range is an input it already handles.

**The owner of a colony.** Colonies are in the registry `0x33410f0` (id at `+0x10`, the shared registry layout). A
colony's host handle is at `+0x10f8`. The host resolver `0xde29c0` reads the handle's type from the signed low byte of
its high half: -1 is fatal (`0x60f900`), type 0 looks in registry `0x33410d0` and returns the object `+0x20`, every other
type looks in `0x3340f50` and returns the object `+0x40`. The job collector reads the owner at `0xc38557`: handle,
resolver, then the interface's virtual at `+0x58`, which takes a scratch id and returns a pointer to the owner's country
id, looked up in the country registry.

**The gate.** `daily_jobs_entry(manager, flag, date)` (`src/weekly_jobs.*`) builds a filtered copy of the colony list,
leaving out every colony whose owner `ai_cadence_skip()` holds today, and calls the pass with a 64-byte stand-in manager
that holds only that list and its count. The engine's own objects are not written. A held colony keeps its jobs and its
dirty bit, and the driver reassigns it on its owner's weekday. A colony whose owner cannot be resolved at any step (stale
id, invalid handle, unknown host, getter returning nothing, unknown country) is kept. If nothing is held, the pass gets
the engine's own manager. The run flag is forwarded whole, and an allocation failure falls back to the engine's list.
The DLL checks the pass, the driver, the resolver, the country update and the `is_at_war` evaluator before hooking.

**Why this is safe.** Jobs are per colony, and an empire's colonies share one owner, so one empire's colonies are held or
run together and never split within a day. The engine already reassigns a short range of colonies, and already leaves a
colony's dirty bit set until a pass reaches it. Pops on a held AI colony keep last week's jobs: "stale but valid", the
project's stated trade. One more routine reads the dirty bit and writes it back (`0xec5d90`); it looks like save/load,
which would carry a held colony's bit across a save, but that was not confirmed.

**Proof.**
- **Facts from the instructions.** `tools/extract_weekly_ai_fixtures.py` checks the pass, the driver and the resolver
  against their hashes and external references. It checks that the pass reads the manager only at the two list fields
  and calls only the driver, and that the daily root calls it with the colony manager and flag 1. It checks that the
  driver uses the colony registry layout and clears the dirty bit, that each host's registry, id and interface offset
  sits in its own branch of the resolver, and that the collector's owner read goes handle, resolver, slot `+0x58`,
  country registry. It also checks the `is_at_war` evaluator's field and its scope call. 17 wrong manifest values were
  each refused: the war offset, both list offsets, the colony registry, colony id and host offsets, the owner slot,
  swapped hosts, each host's id and interface offsets, the dirty bit, the daily call site and root, the owner call
  site, and a moved pass.
- **The engine's code, unmodified.** `weekly_jobs_test` places the engine's daily pass and host resolver at their own
  RVAs in a fake image, so their RIP-relative globals land on fake globals. The job driver is a recording stub at its
  RVA. Results:
  - 231 host handles: wherever `colony_host()` resolves, the engine's resolver returns the same interface; wherever it
    declines, the engine falls back to its placeholder;
  - three weeks of 38 colonies (12 countries, 2 human, 1 AI at war, 5 handle types, 2 getter styles, 7 unresolvable
    colonies): every day the engine's pass handed the driver exactly the human, at-war, on-weekday and unresolvable
    colonies, in the manager's order; each AI colony was reassigned once a week; 396 colony-days were held;
  - unarmed, multiplayer, a rejected run flag, a whole flag register and an empty list all reach the pass as the engine
    had them.
  `weekly_ai_test` runs the engine's `is_at_war` evaluator unmodified (its scope call bound to an identity stub) and
  agrees with `country_at_war()` for 7 war counts and both trigger values. An AI at war plans 14 days in a row, and is
  held again off its weekday once at peace.
- **Mutations, each caught** (14 of 14): at-war ignored, at-war inverted, host dispatch inverted, type -1 resolved,
  interface offset dropped, registry bound unchecked, registry id unchecked, stand-in count misplaced, filtered list not
  handed over, run flag replaced, owner read from the scratch id only, getter given the host object, kept colonies
  reordered, cadence day inverted.
- **Suite** on `build-lane3\` (DLL `690d91b6…2ddba1`, built by `tools\build.ps1`): every group passed; the
  owned-process injection test was skipped . Report:
  `research/private/4_6_0_6b23d65a/validation_build-lane3.json`.

**Risks.** A newly built AI building's jobs fill on the owner's weekday, up to six days later. Unemployment and
migration on AI colonies follow weekly job lists. The engine's on-demand single-colony path (`0xedd690`, which reassigns
a colony whose dirty bit is set when certain events fire) is not gated, so some AI colonies are reassigned mid-week
anyway; that costs gain, not correctness. The gain itself is unmeasured: the profile (bucket `POP_JOBS`)
settles it.

## Layers 4 and 5: the planet daily update and modifier refresh

`CPlanetManager::DailyUpdate` (`0xf60f80`, called at `0x2fa9ca`) runs four per-planet parallel-for lambdas over planet
lists the engine prepares for the day:
- lambdas 3 and 4 (kernels `0xf65ff0`, `0xf65df0`) call `0xf23c00` and `0xf23fb0` per planet. These evaluate planet
  events with `mean_time_to_happen` (`event.trigger`, `event.mean_time_to_happen`, the events database `0x333e878`), and
  for owned planets a second event list;
- lambdas 1 and 2 (`0xf659f0`, `0xf65bf0`) call `0xf23470` and `0xf237c0` per planet. These evaluate triggered planet,
  deposit and colony modifiers (`.planet_modifiers`, `.triggered_planet_modifiers`, `.triggered_colony_modifiers`).

Each per-planet routine seeds its own random stream from a shared 1,000-entry table at `(planet id + constant) mod
1000`, so skipping one planet would not change another's draws. That question is settled.

They were still not gated:
- **Events (layer 4).** A planet `mean_time_to_happen` event fires with a daily probability. Evaluating AI planets one
  day in seven cuts their event rate about sevenfold. That changes what event mods do on AI planets: gameplay, not a
  stale economy. A rate-preserving variant (on the planet's day, check with seven days' probability) belongs to C7.
- **Triggered modifiers (layer 5).** The per-day planet lists come from `0xf61c30` and the planet manager's `+0x38` and
  `+0x50` arrays, and their selection was not recovered. If the engine already staggers these planets over days (the
  define `TRIGGERED_MODIFIER_UPDATE_DELAY` suggests it), a weekly gate stacked on that stagger could leave a planet
  unrefreshed for weeks. This needs the selection recovered, which is C4's dirty bookkeeping. C4 (coalescing dirty
  marks) is its own task and was not started in this item.

## Left out, ranked by expected gain and risk

| # | What | Why not now | Gain | Risk |
|---|---|---|---|---|
| 1 | **Triggered planet modifiers weekly for AI planets** (`0xf23470` / `0xf237c0`) | Needs the per-day planet-list selection (`0xf61c30`) recovered, to avoid stacking on an engine stagger (C4) | Medium | Medium |
| 2 | **The on-demand job path for AI colonies** (`0xedd690` and the `0xefb450` callers) | Reassigns single dirty colonies on events; gating it needs each caller's purpose | Low to medium | Medium |
| 3 | **Planet `mean_time_to_happen` events at a preserved rate** (`0xf23c00` / `0xf23fb0`) | Needs the MTTH evaluation (`0xf23090`, `0xf22ea0`) scaled to seven days on the planet's day; C7 territory | Medium | Medium: event timing on AI planets |
| 4 | **The rest of the AI country daily update** (`0x7bdd90`: edicts, government, messages) | the seam: he owns that loop. His pre-pass can use `ai_cadence_skip` | Medium | High: on_actions and edict expiry are gameplay, not cadence |

"Stale but valid" holds for the planner (the AI's own plan) and for job lists (pops keep last week's jobs). It does not
hold automatically for event rates or for modifiers other systems read.
