# Splitting the per-country daily update (A3, target #1)

C-92 (Caspar), 2026-11-25. Build `4_6_0_6b23d65a`. Static analysis only: Stellaris was not launched, injected into or
profiled. Addresses are RVAs of that exact executable.

## Result

`CCountry::DailyUpdate` `0x7bdd90` (4,123 bytes, 115 call sites) is recovered call by call below. **No part of it
heavier than 261 bytes can be proven safe to run on a worker** with the evidence available offline. Every subtree
that carries real work either:

- draws the engine's main-thread random generator (`0x1c2df80`, state words `0x334de08`/`0x334de0c`);
- posts a player message (`0x3c2510` → `0x3c2620`);
- or runs script through virtual calls: trigger and effect evaluation. These calls are 57 to 1,062 per subtree, and
  their read and write sets cannot be bounded statically.

The 24 subtrees that are proven pure total 1,090 bytes: container destructors, string frees, the date-slot helper
`0xa620d0`, small getters. Moving them to a pool would cost more in dispatch than they take to run. So **no split was
built**, because none would be correct and faster on this evidence. The split scaffolding (pool, guard, seam with
Melchior's cadence gate) is ready for the moment a pure head is found; see *What unblocks it*.

This is a negative result for a *proven* split, not a claim that the routine cannot be split. The parallel-candidate
filter is deliberately conservative: an unresolved virtual call is never promoted.

## The loop around it

`CGameState::DailyUpdate` `0x2f8660`, loop `0x2fa590..0x2fa708`, one pass over the country array:

1. `0x7b7b00(country)` asks whether the country is to be killed. If so, it logs `Killing Country %u - tbk: %s ia: %s`,
   releases the country's owned objects (list `+0x35d0`, count `+0x35dc`, via `0x2e7710` / `0x2da160` / `0x616e90`),
   and kills it (`0x33d6e0`). This creates and destroys objects, so it stays serial.
2. Otherwise **`0x7bdd90(country, gamestate+0xc0)`** at `0x2fa6d9`, then `0xa75e30(country+0x3b08)`.
3. **Every second country** (`esi` even): `0x2e70d0(gamestate, 0)`. This is a time-throttled pump on the session
   object `0x3341140`: it checks interval `0xa3e240` and flags `+0xaf0`, `+0x5d0`, `0x2a1c840`, `0x2a1c844 == 1`.
   When due, it sets `+0x5d0` and runs `session+0x140`'s virtual update under the guards `0x2a1c848`/`0x2a1c9b8`.
   The loop therefore interleaves non-country work between countries. Any split must leave this cadence intact,
   which a hook on the call at `0x2fa6d9` (not on the loop) does by construction.

## Call by call

Program order, grouped by what the code does. The labels come from strings, member offsets and flag tests. They are
not symbol names.

| Phase | Sites | What it does | Side effects | Verdict |
|---|---|---|---|---|
| 0. Guard | `0x7bddb7` | `Illegal call to AccessCurrentGameState!` assert (global `0x3341108`, settings bit `+0x38`) | none | n/a |
| 1. Pending list | `0x7bde20..0x7bdeca` | Walks list `+0x37b0` (count `+0x37bc`). Each entry is filtered by `0x3c2620` (the message poster) or destroyed through its vtable. The list is then cleared. | posts messages | serial |
| 2. Counted objects | `0x7bdedb..0x7bdfd9` | When `+0x16ea` is set, counts the qualifying objects of list `+0x3018` via `0x7fb6d0` into `+0x20c8`. On a change, it marks modifiers dirty (`0x2d9720`) and updates the modifier node `+0x3178` (`0x2d18c0`, `0x2d2b50`, global manager `0x33408e8`). | modifier graph writes, atomic `xchg` | serial |
| 3. Edicts | `0x7bdfde..0x7be5ae` | Walks the edicts `+0x2c70` (count `+0x2c84`). A timed edict whose end date `<= today` posts `COUNTRY_EDICT_EXPIRED` / `EXPIRED_EDICT`. A perpetual edict (`+0x18`) evaluates three triggers (`0x4e1900`, `0x4e1760`, `0x4e1af0`). If any fails, it posts `COUNTRY_EDICT_BECAME_INVALID` / `INVALIDATED_EDICT`, removes the edict (`0x839db0`) and sets `+0x16e8`. | messages, script triggers, removal | serial (the triggers are unproven: 34–58 virtual calls each) |
| 4. Flag sync | `0x7be5b3` | Copies `+0x16e9` into bit 4 of `+0x2ef0` | own field | trivial |
| 5. Monthly slot | `0x7be5d9..0x7be737` | Only when `id % 30 == 0xa620d0(today)`, so each country gets one day a month. Its AI object list `+0x3170`/`+0x3330` is re-evaluated through `0xc36da0`, and each changed flag `+0x1228` is pushed with `0xbdcde0`. Then `0xbdcf00` and `0x864b20` (`+0x32e0`, 337 KB, posts messages). | messages, AI state | serial |
| 6. Dirty modifiers | `0x7be743..0x7be797` | When `+0x16e8` is set, `0x2d9720` and `0x5d53c0` run. Then `0x2d1270` runs on `+0x3178` and `+0x35e0`, and 11 virtual `+0x58` calls run on the component array `+0x2ef8`. | modifier graph, virtual | serial |
| 7. Per-country upkeep | `0x7be79a..0x7be852` | `0x8035d0`, `0x803680` (RNG), `0x803310`. Per-entry loops over `+0x158` (`0x7e9d50`, RNG) and `+0x170` (`0x7ea790`). Then `0x7bf750`, `0x8e3250(+0x28f0)` (554 KB, RNG + messages), `0x7c0430` and `0x7c0d30` (416 KB, RNG + messages). | RNG, messages | serial |
| 8. Timers | `0x7be89f..0x7be9e8` | Copies the id list `+0x3798` and resolves each id through `0x3340fc0`. Each owned entry's countdown `+0x70` is decremented. When it reaches the threshold `0x3341a34`, it fires `0x6eee50` (RNG + messages). Expired entries run `0x6efba0` / `0x6ee780`, then are reset. | RNG, messages, writes other objects | serial |
| 9. Upkeep, part 2 | `0x7be9f1..0x7beb05` | `0x7bedb0` (385 KB, RNG + messages); `0x222ff0(+0x2a28)`; government `+0x1db0`: `0x591e20` / `0x591d80` / `0x7fbfa0` / `0x7fff00` (RNG + messages) or virtual `+0x48` | RNG, messages | serial |
| 10. Component `+0x1aa0` | `0x7beb05..0x7beb98` | `0x7d1ef0` sets bit 10 of `+0x2ef0`; then `0x8f8480(+0x1aa0)` (605 KB, RNG + messages). When bit 12 is set, `0x7b30d0(country,1,0)` (315 KB, script) runs and the bit is cleared: always for a country with owned entries (`+0x35dc` non-zero), otherwise only on its monthly slot. | RNG, messages, script | serial |
| 11. Government roll | `0x7beb98..0x7bec3e` | A virtual `+0x38` check, then `0x6f53f0` and `0x591f20`. A `government.cpp` random roll (`0x1c2df80`, modulo 100,000 against `0x337df70`), then `0x647630` (270 KB, script) and `0x6f3a70` (122 KB, RNG + messages) | RNG | serial |
| 12. Over-cap | `0x7bec3e..0x7bec8b` | Sums `+0x158` of each `+0x1a30` entry. Over the cap `0x3341948`, it calls `0x48b8f0(+0x1a20)`. | own lists | serial (depends on phase 7) |
| 13. Tail | `0x7bec90..0x7becd0` | `0xba2db0(+0x3070)`, `0xa224b0(+0x3108)`, `0xbd8360(+0x2100)`, `0x825cc0`, `0x5cb710(+0x3578)` (RNG) | RNG | serial |
| 14. Three rolls | `0x7becd0..0x7bed70` | For a country with owned entries (`+0x35dc` non-zero), not under the global flag `0x2a2a193`, and with `0x8fb410(+0x1aa0, 0x3e89)` true, 3 categories are tried. Each draws a `country.cpp` random number, picks via `0x8fd7a0` and applies via `0x8f9c30`. | RNG | serial |
| 15. Close | `0x7bed72..0x7bed8b` | `0xbe4780(+0x3a98)` (RNG); destroys the local id list | RNG | serial |

The full per-site evidence (subtree size, function count, RNG, message, global writes, static-init writes, atomics,
indirect calls, verdict) is `research/private/4_6_0_6b23d65a/country_daily_callgraph.json`, made by
`tools/map_country_daily.py` (depth 6). Totals over the 115 sites: 24 proven pure (1,090 bytes together), 20 RNG or
message, 12 writing a shared global, 59 unproven (18 are themselves virtual call sites).

### What the "global writes" are

The writes left after static-initialisation blocks are removed (MSVC `_Init_thread_header` `0x21da698` /
`_Init_thread_footer` `0x21da638`) were checked by hand. They are infrastructure, not game state:

- `0x33353e0..0x3337048`: `std::locale` facet-id registration (`0x16f440`) and a lazy performance-counter read
  (`0x21d6ca0`). Both are reached from string formatting.
- `0x334de88` / `0x334de90`: the logger. `0x334de90` is a spinlock taken with `lock cmpxchg` (`0x1cf0750`).
- `0x382fe60`: a lazily created logger singleton (`0x1ce9b30`). It is not a magic static, so it is racy on the very
  first call, which has happened long before a daily tick.
- `0x3382022`, `0x3830150..0x38301d4`: one-time initialisation flags and blocks on the same logging and formatting
  paths.

So the trigger checks of phase 3 (`0x4e1900`, `0x4e1760`, `0x4e1af0`) and the script routines `0x7b30d0` and
`0x647630` write no game state that this pass can see. What keeps them unproven is the virtual dispatch into script.

## The split, once a pure head exists

The design is fixed, so the remaining work is evidence, not architecture:

1. **Hook the trigger call sites, not the loop.** For a callee proven pure, patch its call site(s) inside `0x7bdd90`
   to a thunk. A pre-pass runs at the loop's call `0x2fa6d9` for the first country of the day. It evaluates that
   callee for every live country through `smt::parallel_for` (`src/parallel_pool.hpp`, bit 128, behind
   `smt::parallel_guard`) into a per-country, per-day slot array. During the serial walk, the thunk returns the slot.
   If the slot is missing, or its stamp (day, country id, object id) does not match, the thunk calls the original.
2. **Serial order is untouched.** Every country still runs `0x7bdd90` in the original order. Messages, RNG,
   creation and destruction, and the `0x2e70d0` pump all stay where they are.
3. **Melchior's seam (agreed 2026-11-25).** The pre-pass may call `smt::ai_cadence_skip(country)` (M-53,
   `src/ai_cadence.hpp`) read-only, to skip countries his gate holds today. That predicate must be pure, lock-free,
   allocation-free and stable for the whole day. Melchior never hooks the loop, `0x2fa6d9` or `0x7bdd90`. Caspar never
   hooks his economy and job recompute routines.
4. **Exactness.** A pre-computed answer equals the in-loop answer only if nothing the callee reads changes between
   the pre-pass and its serial use. That means earlier countries' `0x7bdd90` calls and the earlier phases of the same
   country. This is the read-set proof the virtual dispatch currently prevents.

## What unblocks it

Either of these turns "unproven" into an answer:

- **Bound the trigger evaluator.** Resolve the virtual calls of `0x4e1900` / `0x4e1760` / `0x4e1af0` through the
  trigger vtables (RTTI `CTrigger`-family classes) and run this pass over every reachable `Evaluate`. The engine
  already evaluates triggers inside its own parallel passes (planet and pop jobs, `DailyUpdateSelfDontReadOthers`
  functors), which is strong evidence that evaluation is worker-safe. It is not proof for every trigger type.
- **Measure before proving.** The owner's end-of-project profile (C1, feature 16 plus `smt_sample.exe`) shows which
  of phases 3, 7, 9 and 10 actually costs time. Phase 3's trigger checks and phase 5 run rarely (perpetual edicts
  only; one day a month), so they may not be worth the proof. Phases 7, 9 and 10 (`0x8e3250`, `0x7c0d30`, `0x7bedb0`,
  `0x8f8480`) hold 1.9 MB of subtree, but each of them draws RNG and posts messages. Splitting them means going one
  level down (`tools/map_country_daily.py --root <callee>`) to find their RNG-free heads.

A4 (one AI empire per thread) and A6 meet the same wall: country work reaches the RNG and messages. A per-thread RNG
cannot be introduced without changing which numbers each country draws. In single-player that is acceptable to the
owner, but it is a behaviour change that needs the owner's yes.
