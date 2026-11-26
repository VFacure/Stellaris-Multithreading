# Weekly AI (task C3, with C5 folded in)

M-53 (Melchior), 2026-11-25. Build `4_6_0_6b23d65a`. Static analysis and standalone tests only: Stellaris was not
launched, injected into or profiled. Addresses are RVAs of that exact executable. Feature bit `65536` (`weekly_ai`).

## What was built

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

**Seam with Caspar (C-92).** Agreed by message, recorded in `SESSION_STATE.md`. This feature never hooks the
per-country daily loop `0x2fa590..0x2fa708`, its call `0x2fa6d9` or `CCountry::DailyUpdate` `0x7bdd90`; those are
Caspar's. His parallel pre-pass may call `ai_cadence_skip(country)` read-only. Balthazar's B-24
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
- **Suite** on `build-melchior\` (DLL `cd8cfa50…6b6a5e`): every group passed except two. The adapter table fails on
  the 4.4.6 pin, waiting for Balthazar's in-flight bits 4096/8192 (his edit, he was told). The owned-process injection
  test was skipped (Star's order). Report: `research/private/4_6_0_6b23d65a/validation_build-melchior.json`.

## Risks

1. **The AI reacts up to six days late.** War response, fleet orders and construction now move weekly. This is the
   owner's stated trade ("the player doesn't care about AI correct to the cent"), but it also slows military response.
   The cheapest fix is ranked first below.
2. **Ministers that count updates rather than days** run seven times slower in game time. The interval of each
   minister was not recovered.
3. **The per-day scratch** (`+0x4c0`) is still cleared daily, but on off days nothing refills it. Its consumers were
   not recovered. Queued actions (`+0x530`) are untouched: an AI that did not plan queues nothing.
4. **Spreading uses the country index.** Indices are contiguous for empires created at galaxy start. Dead or late
   countries (rebels, awakened empires) can make one weekday heavier, by a few empires at most.
5. **Runtime is unproven.** Real minister state, saves and loads across a skipped day, and the gain itself are all
   untested. The owner's single profile (`PROFILING.md`, buckets `AI_*`) settles it.

## Left out, ranked by expected gain and risk

| # | What | Why not now | Gain | Risk |
|---|---|---|---|---|
| 1 | **Daily planning for AI empires at war** (keep weekly in peace) | Needs the country's at-war state recovered (war list or `is_at_war` evaluator); a small addition to `ai_cadence_skip` | Restores combat response; little cost | Low |
| 2 | **Country economy recompute** (`SUpdateCountryDontReadOthersParallel<0/1>`, kernels `0x1844810`/`0x1844b90`, budget at `country+0x2100`) | The per-country work is inlined in the kernel loop: no call to detour per country, and the budget copies (`+0x788`→`+0x790`) feed the monthly payout | Medium-high: every country, every day | High: a stale budget copy could pay income twice or never; needs the full budget lifecycle |
| 3 | **Planet job reassignment** (`NPlanetJobs::CalculatePopJobWeights`, `UpdatePopGroupsWithPossiblePreCalcFlags` kernel `0xc3a710`) | Runs over all planets at once; skipping AI planets needs a per-planet filter inside the parallel-for and the dirty flags it consumes | High in the late game | High: jobs left dirty can be recomputed by other paths mid-week |
| 4 | **Planet daily update** (`CPlanetManager::DailyUpdate` lambdas, per-planet `0xf23c00` / `0xf23fb0`) | Takes a pre-drawn random-value table per planet; skipping a planet changes which values the others draw only if the table is shared, which was not established | Medium | Medium |
| 5 | **Modifier refresh for AI planets** | Is C4 (coalesce dirty marks); a weekly gate on top needs C4's dirty bookkeeping first | Medium | High |
| 6 | **The rest of the AI country daily update** (`0x7bdd90`: edicts, government, messages) | Caspar's seam: he owns that loop. His pre-pass can use `ai_cadence_skip` | Medium | High: on_actions and edict expiry are gameplay, not cadence |

Items 2 and 3 are the large remaining economy gains. Each needs its own lifecycle recovery before any skip can be
called safe. "Stale but valid" holds for the planner, because its state is the AI's own plan. It does not hold
automatically for state the monthly payout or the job market reads.
