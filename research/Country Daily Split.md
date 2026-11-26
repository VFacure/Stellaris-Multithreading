# Splitting the per-country daily update (A3, target #1)

Caspar, 2026-11-25 (C-92 recovery, C-93 walls and split machinery). Build `4_6_0_6b23d65a`. Static analysis and
standalone tests only: Stellaris was not launched, injected into or profiled. Addresses are RVAs of that exact
executable.

## Result

`CCountry::DailyUpdate` `0x7bdd90` (4,123 bytes, 115 call sites) is recovered call by call below. Under the owner's
bar (single-player; no races, no corruption, no crash, nothing the player sees as broken; results need not match the
unsplit game), the three walls stand like this:

| Wall | State | What exists |
|---|---|---|
| Random numbers | **Broken, built and proven** | `src/country_rng.*`: per-country streams of the engine's own generator. See *Random numbers*. |
| Messages | **Recovered; deferral built; one hazard found** | `smt::defer` (`src/country_split.*`) carries the post to the main thread. The message constructor hands every non-recipient country one shared scratch message, which two workers would both write. See *Messages*. |
| Script | **Evaluation is worker-safe by the developers' own design; effects cannot yet be told apart** | Two of the engine's own worker passes build script scopes (`tools/map_script_scopes.py`). The effect calls inside the heavy subtrees are still unresolved virtual calls. See *Script*. |

The split machinery is built and tested: `smt::run_country_split` runs one country per worker on the guarded pool
with that country's stream bound, records every deferred call, and replays them on the main thread in country order.

**No engine subtree runs on a worker yet, so the DLL is not faster from this work, and nothing here is linked into
it.** The four heavy subtrees stay serial for one stated reason each (*Why each heavy subtree is still serial*). The
next step that moves one of them is named in *What moves a subtree next*.

## Random numbers

The engine's generator is one routine, `0x1c2df80` (263 bytes, SHA-256 `89075b3f…855a08da`, 1,060 direct callers). It
is counter-based: the value is a 31-bit mix of the seed word `0x334de0c` and the counter word `0x334de08`, and each
draw adds one to the counter and copies it to `0x3381b78`. Nothing else is state.

Its two checks only report; neither stops the draw:

- `Calling random outside of the main thread!` fires unless the byte `0x3381c51` is set, or the calling thread's
  record (`0x1cdf6a0`, thread-local at `+0x10628`, byte `+0x10`) says it is the main thread while `0x3381ff8` is set.
- `Calling random inside forbidden area!` fires while the byte `0x2a29660` is set. `CGameState::DailyUpdate` and
  `MonthlyUpdate` set that byte around each of their own parallel passes and restore it afterwards, so "forbidden
  area" means "inside an engine parallel-for".

`src/country_rng.*` gives each country a stream: the same mix over a private seed and counter. `smt::random_entry`
is the replacement for the routine's entry. On a thread with a stream bound it draws from the stream and reads or
writes no engine state, so neither check can fire and the main generator does not move. On any other thread it calls
the original. Each stream's seed is one draw of the main generator, taken on the main thread in country order before
any worker starts, so a day's streams follow from the main generator's state and never from scheduling.

Proof (`tests/country_rng_test.cpp`, fixture `country_random.bin` from `tools/extract_parallel_fixtures.py`): the
extracted routine runs unmodified, code and globals at their original distances. The mix equals it on every tested
state (edge values and scattered ones), a stream equals the engine's sequence across the counter's wrap, a bound draw
leaves the engine's words untouched, and four threads each see only their own stream while the main thread keeps the
engine's sequence. Six deliberate mutations were each seen to fail.

Still to do when the first hook lands: the routine's identity moves from the extractor into the build manifest, and
the unwind table shows a second routine touching the same words (`0x1c2e1da..0x1c2e392`, no direct caller) that has
to be read before a worker runs engine code that could reach it. Twelve more functions touch the state words
(`0x2e0c80`, `0x2e3850`, `0x2e5fe0`, `0x3022f0`, `0x7dec40`, `0x9ca8f0`, `0x9cda30`, `0x9cf440`, `0xa302c0`,
`0xa628f0`, `0xa63010`, `0x10dea60`). They have not been read yet. Any of them that a worker could reach has to be
routed to the stream as well.

## Messages

A message is built, then posted:

- **Build:** `0x3c2510(out, country, key, title, days)` (264 bytes, 170 callers). It first makes a virtual call
  (slot 1) on the country's object at `+0x18`. On a true answer it allocates a 0xd00-byte message and returns it;
  read by that use, the call asks whether the country receives messages. The caller then keeps filling the returned
  object (for example through `0x3bd6e0`, called with the `EDICT` key).
- **Post:** `0x3c2620` (336 bytes, 12 callers), the only user of `Failed to post message type %s (%i).`. It reads the
  global game state the main-thread way.

So the point to defer is the post, not the build: a worker can build its own message, and
`smt::defer(post, message)` posts it later on the main thread, in country order.

**The hazard:** for a country that receives no messages, the constructor returns the single shared object whose
pointer is stored at `0x333f970`, and the caller fills that object exactly as it would a real message. Serially that
is harmless scratch. Two workers doing it at once would both assign strings inside one object, which corrupts the
heap. Any split that lets a worker reach `0x3c2510` must first give each worker its own scratch message. That
replacement is not built, because building one needs the message's initialiser (among the constructor's callees
`0x3c7c50` and `0x3ba500`) recovered and run from a fixture.

## Script

Game code that evaluates script first builds a scope object inline, storing the scope vtable `0x25488c8` into a
local (`0x7bdfee` in the edict phase; the three edict checks then receive that local). That store is a signature:
2,030 functions hold it. `tools/map_script_scopes.py` intersects them with the direct-call subtree of every
parallel-for kernel the engine itself runs on workers (evidence:
`research/private/4_6_0_6b23d65a/script_scopes_on_workers.json`):

| Engine worker pass | Path to the scope-building function |
|---|---|
| `CAIInteriorMinister::HandleScriptedJobMicro` lambda, kernel `0xd09f50` | `0xd09f50` → `0xcc73e0` |
| `CAIInteriorMinister::HandleAmenityJobs` lambda, kernel `0xd0a2c0` | `0xd0a2c0` → `0xcc79c0` → `0xc5a5d0` |

`0xcc73e0` builds the scope with the same instruction sequence as `CCountry::DailyUpdate` and then makes virtual
calls on script objects. So the developers evaluate script from worker threads, concurrently, for different
countries. This is a lower bound: the tool follows direct calls only, and most kernels reach their work through
virtual calls.

What it establishes: script *evaluation* (scope building, trigger and weight evaluation) is reentrant and written to
run on workers. What it does not establish: that every trigger type is read-only, or which virtual calls in the
country subtrees are effects. The script classes carry no RTTI in this executable (its RTTI inventory holds only the
standard-library and parallel-for types), so triggers and effects cannot be told apart by class name. The edict
trigger object at `edict + 0x288` is evaluated through virtual slot 2; the leaf `is_multiplayer` trigger (vtable
`0x2743130`) through slot 3. Their vtables have to be recovered from the script loader's registration tables.

## Why each heavy subtree is still serial

One level down (`tools/map_country_daily.py --root <callee>`), each of the four contains calls of all three kinds,
interleaved, so no prefix of it is a parallel head:

| Subtree | Stays serial because |
|---|---|
| `0x8f8480` (`country + 0x1aa0`) | 13 virtual call sites of its own (slots `+8` and `+0x38`) sit between its direct calls. Its direct callees `0x8f9450` and `0x8e1a20` reach the message constructor, so the shared scratch message applies. Twelve further callees write globals that have not been classified. |
| `0x8e3250` (`country + 0x28f0`) | 10 virtual call sites of its own. `0x905640`, `0xb99350` and `0x8688f0` reach the message constructor. `0x8defc0` and `0x901e80` (336 KB and 353 KB of subtree) are reached with 299 and 175 unresolved virtual calls below them. |
| `0x7c0d30` | Small itself (497 bytes), but it calls `0x7cc7c0` (449 KB of subtree, 713 virtual calls, messages) and `0x80ea30` (messages), after two virtual calls on the country's own components. |
| `0x7bedb0` | Fires the `on_fleet_detected` on_action (`onaction.cpp`), which is an effect by definition, and calls `0x804170` and `0x7bfc20`, which reach the message constructor. |

In each, an effect that runs on a worker could write another country or a shared manager while a second worker reads
it. Deferring the effects needs their call sites, which are the unresolved virtual calls. That is one missing fact,
not three: the vtable slots that mean "run this effect".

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

## The split machinery

`src/country_split.*` (tests: `tests/country_split_test.cpp`):

1. The calling thread draws one seed per country, in order.
2. `work(context, index)` runs once per country on the guarded pool (`src/parallel_pool.*`, behind the multiplayer
   guard). While it runs, that thread's random draws come from the country's stream, and each `smt::defer(call, …)`
   is recorded for that country.
3. After the full join, the recorded calls run on the calling thread, country by country, each in recorded order.

A throwing country stops the pass: nothing recorded is replayed and the exception is rethrown. When the pool decides
to run serially (multiplayer, nesting, few countries), the same seeding, recording and replay happen, so both paths
end in the same state.

The test runs model countries and fails when a country is worked twice or never, two threads are inside one country,
a deferred call runs off the calling thread or out of order, a draw reaches the main generator from a worker, the
streams depend on scheduling, seeding happens after work began, or a failure leaves calls applied or bindings behind.
Eight deliberate mutations were each seen to fail.

Where it attaches to the engine, unchanged from the C-92 design:

- **Hook the call at `0x2fa6d9`, not the loop.** The loop's `0x2e70d0` pump after every second country and the
  kill branch stay where they are.
- **Melchior's seam (agreed 2026-11-25).** The parallel step may call `smt::ai_cadence_skip(country)` read-only to
  skip countries his gate holds today. Melchior never hooks the loop, `0x2fa6d9` or `0x7bdd90`; Caspar never hooks
  his economy and job recompute routines.

## What moves a subtree next

In order; each step is offline work with a fixture:

1. **Recover the effect dispatch.** Find the script loader's registration of effects and of triggers (the trigger
   side is anchored: id `0x4885` is registered by name at `0x1c03fe`) and take the vtables from there. With the
   effect vtable slots known, `tools/map_country_daily.py` can mark each virtual call site as trigger or effect.
2. **Hook effect execution** so that inside a split it becomes `smt::defer`. Check from the disassembly that no
   caller in the subtree uses an effect's result before the subtree returns.
3. **Give each worker its own scratch message**, and defer the post at `0x3c2620`.
4. **Classify the global writes** of the chosen subtree (the list is in `country_daily_callgraph.json`) the way the
   first pass's logger and locale writes were classified.
5. Then attach `run_country_split` at `0x2fa6d9` for that subtree, behind bit 128, with the generator hooked through
   `smt::random_entry`.

The owner's end-of-project profile (C1) says which of the four subtrees is worth going first.
