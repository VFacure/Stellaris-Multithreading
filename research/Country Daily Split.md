# Splitting the per-country daily update (A3, target #1)

2026-11-25 (recovery, an earlier change walls and split machinery, an earlier change script classes, subtree identities and the
research cadence). Build `4_6_0_6b23d65a`. Static analysis and standalone tests only: Stellaris was not launched,
injected into or profiled. Addresses are RVAs of that exact executable.

## Result

`CCountry::DailyUpdate` `0x7bdd90` (4,123 bytes, 115 call sites) is recovered call by call below. Under the project's
bar (single-player; no races, no corruption, no crash, nothing the player sees as broken; results need not match the
unsplit game), the three walls stand like this:

| Wall | State | What exists |
|---|---|---|
| Random numbers | **Broken, built and proven** | `src/country_rng.*`: per-country streams of the engine's own generator. See *Random numbers*. |
| Messages | **Recovered; deferral built; one hazard found** | `smt::defer` (`src/country_split.*`) carries the post to the main thread. The message constructor hands every non-recipient country one shared scratch message, which two workers would both write. See *Messages*. |
| Script | **Classes recovered; evaluation is worker-safe by the developers' own design; effect call sites are not** | 514 trigger classes and 507 effect classes, from the loader's factories (`tools/map_script_classes.py`). Two of the engine's own worker passes build script scopes (`tools/map_script_scopes.py`). See *Script*. |

The split machinery is built and tested: `smt::run_country_split` runs one country per worker on the guarded pool
with that country's stream bound, records every deferred call, and replays them on the main thread in country order.

**No engine subtree runs on a worker.** One change identified what each of the four heavy subtrees is and tried each one
against the evidence that can be had without running the game. None can be shown safe on a worker that way: the
reasons are in *Why no subtree went to a worker*. What an earlier change ships instead is the serial layer the task allows for
that case, on the research subtree: *Research cadence (feature 256)*. It is linked into the DLL and tested. Its gain
is not measured; the end-of-project profile (C1) measures it.

**One change adds the safety net and puts the research modifier on it.** The net runs a candidate for every country on
workers behind a write fence, abandons any run that would write past it, and runs those again serially: see
*The safety net*. The research speed modifier `0x8f6f40`, the expensive half of the research gain, is its first
use (`research_split`, second word, bit 2). The A3 write watch's first run in the game agrees with the static map:
outside its own country the research subtree writes only the main random generator.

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

The hook landed (`src/split_enablers.*`), with the routine in the manifest's `split_enablers` section. The
other routines on the same words are read and classified under *A7*: the batch form and the scoped-seed routine are
routed too; the rest run outside a day's tick or only read the words.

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
heap. One change gives each worker its own (*A7*, the enablers).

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
country subtrees are effects.

### The script classes

The script classes carry no RTTI in this executable (its RTTI inventory holds only the standard-library and
parallel-for types), so they cannot be told apart by name. They can be told apart by how the loader makes them.
The registration at `0x1c03fe` only binds a name to a token id (`0x1d5fc00` fills a name record). The classes
themselves come from small factories: `operator new`, a memset, the family's base constructor, then the store of the
class's own vtable. `tools/map_script_classes.py` lists them (evidence:
`research/private/4_6_0_6b23d65a/script_classes.json`):

| Family | Base constructor | Base vtable | Classes | The class's own work | Check |
|---|---|---|---|---|---|
| Triggers | `0x3dafc0` | `0x2527810` | 514 (629 factories) | slot 3 (`+0x18`): 509 different functions, pure virtual in the base | those functions name `trigger_impl*.cpp` |
| Effects | `0x43c4a0` | `0x2549fe0` | 507 (534 factories) | slot 11 (`+0x58`): 497 different functions | those functions name `effect_impl*.cpp` |

The trigger family is anchored on the `is_multiplayer` trigger the single-player guard already uses. Slot 2
(`0x3db240`) is the wrapper that 512 of the 514 trigger classes share, which is why the edict triggers are entered
through slot 2 and the leaf through slot 3. An effect is executed through slot 11.

What this does not give is a classification of call *sites*. A site holds a slot offset, not a class, and other
class families use the same offsets: the eleven `+0x58` calls in phase 6 are on the country's own components, not on
effects. Deferring effects therefore means hooking effect execution at its entry (the functions in slot 11, or the
list executor that calls them), not marking sites.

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
it.

## Why no subtree went to a worker

Each subtree was named from the strings its routines use, then tested against the two kinds of evidence available
offline.

| Subtree | What it is | What it does that is not the country's own |
|---|---|---|
| `0x8f8480` (`+0x1aa0`) | The research daily update (`technology_status.cpp`): research gain per category, progress, finishing a technology, special projects, drawing new options | Finishing a technology (`0x8f9450`) posts `MESSAGE_TECHNOLOGY_RESEARCH_FINISH` and reads the global game state; `0x8e1a20` and the special projects draw random numbers and post messages. The daily path up to a finish is the country's own. |
| `0x8e3250` (`+0x28f0`) | Special projects, situations and the delayed-event manager (`special_project_instance.cpp`, `situation.cpp`, `delayed_events.cpp`, `mission.cpp`) | `0xb99350` fires delayed events (`DEM: ToFire`), which are effects on any scope; situations evaluate abort triggers and then act. |
| `0x7c0d30` | Diplomacy: federation law votes and incoming transmissions (`0x80ea30`, `0x7cc7c0`) | A vote and a transmission each involve other countries and the federation they share. |
| `0x7bedb0` | Fleet detection and first contact (`on_fleet_detected`, `MESSAGE_FIRST_CONTACT_DISCOVERED`) | It fires an on_action and creates the contact between two countries: two workers would create the same contact from both sides. |

**The engine's own workers do not run any of it.** The direct-call closure of all 192 parallel-for kernels the
engine runs on workers (depth 8, 517 functions) was intersected with the call sites of `CCountry::DailyUpdate`, the
four subtrees and `0x7cc7c0`. The only shared callees are logging, string formatting and static-initialisation
helpers (`0x173dd0`, `0x252da0`, `0x1cea210`, `0x21da4c4`). So there is no routine here that the developers already
run concurrently, which was the one kind of evidence that settled script evaluation.

**The static map cannot prove the rest.** The map sees stores to fixed addresses. It does not see stores through
pointers, which is how game code writes another country, a federation, a contact or a manager. The research
subtree alone holds 259 unresolved virtual calls under its gain routine and 872 under the finish routine. Running
that code on a worker would be a claim that none of those calls writes shared state, with nothing to check it
against, since no automated test may run the game. That is a crash or a corrupted save waiting for the one test, and
the project's bar is that nothing may break. Three of the four subtrees are also cross-country by purpose, so for them
deferral would have to cover most of what they do.

What would change this is in *What moves a subtree next*.

## Research cadence (feature 256)

**Correction (2026-12-04).** The research daily update computes research only on its research day, day 1 of every
30-day month, every country the same day. So `research_cadence` never reuses a value on 4.6.0 or 4.6.1, and
`research_split` now passes on that day only. See `research/Research Monthly and Fleet Intel.md`. The rest of this
section describes the design as built.

The research subtree's path on its research day is: for each of the three categories, ask the gain routine
`0x8f7f60` for the research gain, then add it to the progress. The gain is the country's research income times a speed modifier, and
the modifier routine `0x8f6f40` (4,125 bytes) is the expensive half: seven times over, it allocates a list, copies
and sorts modifier ids into it and walks the country's modifiers; 144 KB of code is reachable below it.

`0x8f6f40(status, out, category, breakdown)` is a getter. `tools/verify_research_cadence.py` checks this from its
instructions: it returns at one place; both ways there store one 64-bit value through `out` and return `out`; the
register holding `status` is never the base of a store; every other store is a 32-bit element of the scratch lists
it allocates itself; a category of 3 or more returns zero at once.

Feature `research_cadence` (bit 256, `src/research_cadence.*`) hooks it. For an AI empire that the weekly-AI
predicate holds today (`smt::ai_cadence_skip`: AI, at peace, not its weekday, single-player), the hook returns the
value it kept from the last time the engine computed it. Everything else asks the engine: the player's empire and
any human one, an AI empire at war, an AI empire on its weekday, every tooltip, a category out of range, a status
that is not the one embedded in its country (`country + 0x1aa0`, pointing back at `+0x10`), a kept value of another
country id or a week old, a date that went backwards, and multiplayer.

What changes for the player: an AI empire's research speed follows a change to its modifiers within a week instead
of within a day. Its income, its reserves and its progress still move every day. This is the project's weekly-AI
decision applied to one more value.

What it saves: three modifier computations per held AI empire per day, six days out of seven. The size of that
saving is not measured.

Tests (`tests/research_cadence_test.cpp`, with the reviewed 4.6.0 layout on a model galaxy): ten weeks of 16 AI
empires, a human and an empire at war, and each refusal path above; several threads at once. Eleven deliberate
mutations of the hook were each seen to fail, and the verifier refused eight wrong manifest values (both offsets,
the category count, a routine's bytes, a missing external, both evidence addresses, and two routines swapped).

## The safety net (A6)

`src/country_safety_net.*` (tests: `tests/country_safety_net_test.cpp`). The project's bar is that the split can never
corrupt anything, and the static map cannot prove that of engine code. The net enforces it at run time instead.

1. **Fence.** For one pass, every page that holds a byte of a fence range (every country object of the registry, the
   write watch's globals) is read-only for the whole process. Reads are free, and nothing inside the fence changes
   while it stands.
2. **Run.** The candidate runs once per country on the guarded pool, with the country's random stream and defer()
   recording bound (`CountryBinding`, `src/country_split.*`). It writes its results only to buffers of its own, in
   pages that are never fenced.
3. **Abandon.** When engine code faults inside a run, whether on a fenced page or anywhere else, the faulting write
   never happens. The exception handler resumes the thread at the run's start (`RtlCaptureContext` before the run,
   then the callee-saved registers, the stack and the instruction pointer put back), and the run is discarded. Its
   recorded calls and results go with it. The engine frames below are dropped without running: what they allocated
   is leaked, never freed twice.
4. **Serial.** After the join the fence comes down. Kept runs are committed in country order, replaying their recorded
   calls first. Then every discarded country runs the engine's own serial call, in order.

Code outside the engine (the C runtime, the system, this DLL) is never abandoned, because it may hold a lock. When it
writes a fenced page inside a run, the page is opened for that one instruction and protected again. While it is open,
every other thread inside a run is suspended, so no run's write passes it unseen. A write that lands inside a fence
range taints its run, which is then discarded (`tainted` counts these). A thread is never left suspended inside
ntdll: there it may hold the vectored-handler list or the heap that the stepping thread passes through on its way back.
The first build without this rule deadlocked in testing, and the stacks showed exactly that. A thread beside the pass
(a game thread that is in no run) that writes a fenced page waits until the fence comes down, then writes.

When can a run be abandoned while it holds a lock? Only when it took the lock outside the fence and then wrote inside
it. For the research modifier, the direct-call closure (433 functions, depth 16) writes two image pages that the fence
covers. Both writes are the logger's: its spinlock `0x334de90` and `0x334de88`, which share a page with the random
state. Taking that spinlock is itself the fenced write, so such a run is abandoned before it holds anything. Its
magic-static guards (`0x333e8ec`, `0x333e904`) and the CRT init lock they sit under are on unfenced pages. The 225
indirect calls in that closure remain unresolved, and the net, not the static map, is what stands behind them.

What the net does not see is a heap write outside the fence ranges: a list another country owns, or a manager's map.
For the research modifier this is covered by `tools/verify_research_cadence.py`, which shows from the instructions that
the routine stores only through `out` and into scratch lists of its own. For any other candidate, the A3 write watch
log is the evidence.

### The research split (feature `research_split`, second word, bit 2)

`src/research_split.*` (tests: `tests/research_split_test.cpp`). The research daily update `0x8f8480` is hooked. Its
first call on the research day (day 1 of every 30-day month, the only day it computes research) runs one guarded
pass: for every AI empire, the modifier routine runs on a worker for each of the three categories. The modifier hook hands the values back when the serial loop asks for them
that same day. The player's empire, every empire a human controls, and every tooltip keep the engine's exact path.
There is no pass in multiplayer, and none while the write watch is loaded (both hook `0x8f8480`, and the DLL refuses
the pair).

What changes for the player: an AI empire's research speed modifier is the one from the start of its day, not the
one at its own turn in that day's loop.

**Which of `0x8f8480`'s 42 calls stay serial, and why.** The three gain calls (`0x8f7f60`, once per category) now get
their expensive half from the pass. The rest stays in the engine's serial loop:

- **The daily progress and the finish write the country itself.** The fence is a page protection, the same for every
  thread, so a worker cannot be allowed to write its own country while it is fenced from the others. Windows has no
  per-thread view of a page. Buffering those writes would mean emulating every store instruction, reads of the same
  bytes included, and that is not a sound base for "never corrupts".
- **The finish path `0x8f9450`** (finishing a technology) posts `MESSAGE_TECHNOLOGY_RESEARCH_FINISH` into the message
  manager on the heap, outside any fence, and draws random numbers. A3 run 1 saw the draws (`0x8f6350` < `0x8f9450`).
  The post could be deferred, but the finish also adds the technology and resets progress in the country, so it runs
  serially in any case. It runs once per finished technology, not every day.
- **13 virtual call sites** (slots `+8` and `+0x38`) have unresolved targets. Seven sites draw random numbers or post
  messages. The other sites write only the logging, locale and one-time-initialisation globals classified above, or
  are small.

The daily cost is the modifier: seven sorted heap lists per category (*Research cadence*). That is what the pass
takes.

**Counts for the profile.** `SMT_ResearchSplitCounts` (an export of the DLL) returns the net's totals for this feature
(passes, countries, kept, fallbacks, and the discards by kind) and the values handed back.

**Evidence.**

- The net, over 64 model countries of the reviewed size side by side, with eight threads and a thread writing a country
  beside the passes. It ran 1,525 passes of random behaviours: clean runs, writes to another country, to its own
  country, to a watched global, to a byte beside it, faults, a spinlock inside the fence, and writes by the C runtime.
  In every pass, the results, the writes past the fence and the global equal a plain serial run. Exactly the clean
  countries are kept, in order, and every other country runs serially once, in order, after them. Deferred calls of
  discarded runs never appear. Every discard is counted under its kind, no spinlock is ever left taken, every page gets
  its protection back, and the thread beside the passes waits and its writes all land. The fence that cannot be put up
  runs everything serially, a pass inside a run is serial, and a throwing run keeps nothing. 40 runs in a row passed.
- The feature, over three weeks of a model galaxy with the reviewed layout: two humans, two empires at war, two "lazy"
  empires whose modifier writes their own country, and the rest at peace. One pass per day. Values equal the
  engine's. Empires that compute that day are computed ahead once on a worker; lazy ones are discarded and computed
  once serially, and their write lands once. Humans and tooltips reach the engine. Yesterday's values are never served,
  and multiplayer runs no pass.
- 19 source mutations, each caught: 12 of the net, 7 of the feature. Two earlier mutants went uncaught and the tests
  were strengthened. One was equivalent (a bystander that re-faults instead of waiting). The other pointed at a
  vacuous check (it asked about an empire that was held that day).

**Next candidates on the same net** (`0x8e3250`, `0x7c0d30`, `0x7bedb0`). Each of them writes its own country and
other countries by purpose (special projects and delayed events; federation votes and transmissions; first contact).
So they hit the same own-country wall as the research progress, and every run would be discarded. They need the
A3 combined run (`research/A3 Diagnostic Run.md`) to show which of their getters, if any, are worth computing ahead.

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

Where it attaches to the engine, unchanged from the earlier design:

- **Hook the call at `0x2fa6d9`, not the loop.** The loop's `0x2e70d0` pump after every second country and the
  kill branch stay where they are.
- **The seam (agreed 2026-11-25).** The parallel step may call `smt::ai_cadence_skip(country)` read-only to
  skip countries his gate holds today. The project never hooks the loop, `0x2fa6d9` or `0x7bdd90`; the project never hooks
  his economy and job recompute routines.

## What moves a subtree next

Step 1 of the earlier list is done: the effect and trigger classes are recovered (*The script classes*). The rest, in
order:

1. **A runtime check that a subtree writes only its own country.** This is the missing evidence, and it cannot be
   had statically. The cheapest form is a diagnostic feature that runs the candidate routine on the main thread,
   as today, with the pages of every other country and of the shared managers write-protected, and records each
   fault. It needs one game session, which needs a person at the game. Without it, steps 2 to 5 build on a guess.
2. **Hook effect execution** at its entry (slot 11 of the 507 effect classes, or the list executor that calls
   them) so that inside a split it becomes `smt::defer`. Check from the disassembly that no caller in the subtree
   uses an effect's result before the subtree returns.
3. **Give each worker its own scratch message**, and defer the post at `0x3c2620`.
4. **Classify the global writes** of the chosen subtree (the list is in `country_daily_callgraph.json`) the way the
   first pass's logger and locale writes were classified. For the research gain routine the 27 addresses are the
   same locale, logger and one-time-initialisation set, plus five in `0x2a1bb00..0x2a1c038` that are not yet read.
5. Then attach `run_country_split` at `0x2fa6d9` for that subtree, behind bit 128, with the generator hooked through
   `smt::random_entry`.

The research gain routine is the first candidate: its daily path is the country's own, and the research cadence
already shows where a precomputed value can be handed back to the serial pass (the hook on `0x8f6f40`). A parallel
pre-pass would fill that same cache from workers before the country loop starts.

More serial layers of the same kind as the research cadence, each provable offline: the gain routine's other
callers, and the other getters the daily update calls for values that an AI empire can hold for a week. The
end-of-project profile (C1) says which are worth taking.

## A7: the evidence widened, and option 1 built

**Option 2 is built: the watch's heap fence** (choice `heap`). `research/A3 Diagnostic Run.md` has the details and the
sitting's command. With it, the combined A3 run sees a candidate's writes into the heap and the game's own data, not
only into other countries and the three named globals. Its own temporaries are told apart, and
`tools/analyze_write_watch.py` gives each candidate a verdict. Building it found one Windows constraint:
exception dispatch writes a reference count beside each vectored handler entry, and those live in the process heap. A
fence over them deadlocks the first fault, so those pages stay open. The test proves both.

**Option 1 is built, off by default.** Four second-word bits run one whole piece each: `piece_research` (the
research daily update `0x8f8480`), `piece_projects` (`0x8e3250`), `piece_diplomacy` (`0x7c0d30`) and `piece_detection`
(`0x7bedb0`). They are evidence-gated (`evidence_gated_features` in `src/feature_names.hpp`): a fresh install leaves them
off, and a bit leaves that set when the sitting reads `clean` or `clean apart from the random generator` for its piece.
`tools/split_enablers.py` checks every fact below against the executable
(`research/private/4_6_0_6b23d65a/split_enablers_discovery.json`).

### How a piece runs (`src/country_pieces.*`)

The first time the country loop calls a switched-on piece on a new day, one split runs (`run_country_split`). Every AI
empire of the registry runs the engine's piece on the pool, except one the loop will kill today. The loop's own kill
predicate (`0x7b7b00`, and the alive check `0x7b7c00` it calls) stores nothing, so the pass asks it first. Each empire
gets its own random stream, seeded from the main generator in country order before any worker starts. Its posts are
recorded and replayed on the main thread in country order. When the loop then reaches an empire that ran ahead, the
call returns at once. The player, every empire a human controls, a call from a worker and every call in multiplayer
take the engine's path.

Each piece takes the country plus its offset in rcx. The diplomacy piece also takes the daily update's second argument
(the game date, `gamestate+0xc0`) in rdx, and the pass passes the same value. The research piece shares research_split's
hook on `0x8f8480` when both are on.

What changes for the player: an AI empire's piece runs before the day's country loop instead of at its own turn in it.
It draws from its own stream, and its messages reach the game state in country order, after all the pieces ran.

### The three enablers (`src/split_enablers.*`)

1. **A null message of the worker's own.** The build `0x3c2510` hands an empire that receives no messages the shared
   null message (`[0x333f970]`). Inside a split, the hook makes a new one the way the initialiser `0x1ec140` does:
   `message_size` bytes from the engine's operator new `0x21da170`, zeroed, then the default constructor `0x3b9a40`.
   It gets a copy of the null message's two vtables (`0x2517f50`, 8 slots; `0x2517f90`, 2 slots) with one difference:
   the destructor slots are the ordinary message's (`0x3b9ef0`, and the thunk `0x3caab8`). The null message's own
   destructor `0x20dee0` clears the shared pointer and frees its protected region, so an object that kept it would
   destroy the shared message the first time a caller freed it.
2. **Posts deferred.** Inside a split, a post of a null message (shared or own) answers false at once, as the null
   message's slot 7 (`xor al,al; ret`) does. Any other post is recorded and answers true. The replay makes the engine's
   post, and destroys a message it refuses. The 12 direct callers of the post `0x3c2620` either ignore its result or,
   on false, destroy the message unless it is the shared one. So a refused message is destroyed exactly once, as
   serially. The post-or-destroy wrapper `0x3c2770` (139 callers) is deferred whole. A worker's own null message given to
   it is destroyed there, as the wrapper destroys every message it does not post.
3. **Random numbers on streams.** The generator `0x1c2df80` and its batch form `0x1c2e1b0` (one routine in three chained
   unwind regions, the second of which an earlier change had noted without a caller) draw from the bound stream. Eighteen routines
   touch the generator's words. The other fifteen run at load, save, new game, hotjoin or multiplayer commands, or only
   read the words (`0x7dec40` logs the seed). By direct calls, the pieces reach only the generator, `0x7dec40` and, from
   diplomacy, the scoped-seed routine `0x10dea60` (incoming transmissions, then the portrait selector). That routine
   saves the words, zeroes them, evaluates script and puts them back. Inside a split its hook binds a stream at seed 0,
   counter 0, which draws the values the zeroed words give. It runs under one lock in a plain split, so two workers
   never interleave the saves and restores. In a guarded run it takes no lock, because the words are fenced there and
   its first write discards the run.

What the static map does not settle, and the sitting does: whether a piece writes anything shared through its
unresolved virtual calls. The enablers make the known shared writes (the null message, the post, the generator) safe;
the evidence covers the rest.

### The sub-page fence (`src/country_safety_net.*`, `FenceRange::owner`)

A fence range may name the run that owns it. That run's engine code may write it: each such write is stepped over its
page like code outside the engine, with every other runner held (`own_steps`). Objects smaller than a page can then each
be one run's own while the rest of the page stays fenced. Own writes land in place, so the net keeps a copy of every
owned range from before the pass. It puts a discarded run's ranges back before its serial call, which would otherwise
make those writes a second time (and every run's, when the fence breaks or the work throws). A write by engine code to a
byte no range holds discards the run, unless the pass sets `step_neighbours`. `tests/safety_net_owner_test.cpp` packs 40
objects of 0x460 bytes into shared pages.

### Target #4, ships monthly (`ships_monthly`, second word bit 6, `src/ships_monthly.*`)

Built, and evidence-gated like the pieces. `research/Serial Targets.md`, target 4, has the loop; `tools/ships_monthly.py`
checks it. A CFleet is `0x13a8` bytes (its deleting destructor `0xd71f70` frees that size), not the 1.1 KB the owner id's
offset suggested, so a fleet spans two or three pages and shares its boundary pages with its neighbours. Each fleet is
its run's own range; every country and the watched globals are fenced for everyone. Why it waits: a fleet's ships and
other heap objects are not fenced. Each own write is also stepped with every runner held, so the profile decides
whether it is a gain at all.

## an earlier change: every shared write of projects and diplomacy, named

The sitting of 2026-11-27 (`research/Sitting 2026-11-27.md`) watched the four pieces for 31 days with the heap fence. Apart
from the random generator (which the per-country streams cover), projects and diplomacy wrote the heap at five storing
instructions. Each one, read from the instructions:

| Piece | Storing instruction | Called from | What it writes | Whose it is |
|---|---|---|---|---|
| projects | `0x8e3377` (`dec [rbx+0x20]`) | the piece itself | a special project's days left; the project is one of the pointers the piece's argument holds at `+0x60` (int32 count at `+0x6c`) | the country's: an object of `0x1f0` bytes (vtable `0x257c1b8`, deleting destructor `0x8ff860`), in its own list |
| projects | `0x16b22b` (`mov [rcx+0x14], 0`) | `0xb99350` (delayed events, `delayed_events.cpp`) < `0x8e3904` | the count of a situation's to-fire list (the clear writes it even when it is empty), at situation `+0x330+0x18` | the country's: a situation named by an id at `+0x48` of the argument (count `+0x54`), found in the situation registry `[0x3340f80]`; an object of `0x668` bytes (vtable `0x2513c98`, deleting destructor `0x21b8e0`) |
| diplomacy | `0x1aeb95f` (`mov [rcx+0x14], eax`) | `0x1aeb8b0` < `0x1a05050` | the count of the calling thread's scratch pool, as a buffer is borrowed | the thread's: see below |
| diplomacy | `0x1a05107` and `0x1a05335` | `0x1a05050` (a script trigger, under `0x3db240`/`0x3dd0c0`) | the borrowed buffer's size | the thread's |
| diplomacy | `0x297415`, `0x297419` | `0x297320` (push back) < `0x1a05335` | the pool's pointer array and count, as the buffer is given back | the thread's |

**The scratch pool is a thread_local of the executable.** Its initializer `0x12acb0` (run on demand, once per thread,
guard byte at `+0x10` of the executable's TLS block) allocates a fresh `0x30`-byte pool (two pointer vectors) and stores
it at `+0x348` of the TLS block, slot 0 of the thread's TLS array; its destructor `0x23cb6c0` runs at thread exit.
Several hundred routines read its slot (most of them between `0x19bfd30` and `0x1aeb49e`, script code reached through the
evaluator `0x3db240`/`0x3dd0c0`); they borrow int buffers from it (`0x1aeb8b0`) and give them back (`0x297320`). On a worker the same code reaches the worker's own pool. Nothing to change: it is per-thread by the
engine's own design. The main thread's pool lives on the heap and was allocated long before any window, which is why the
watch read it as `heap`.

**So every one of the five is per-country or per-thread already.** None needs deferring. Two things had to be made true
and visible instead:

1. **The watch tells them apart** (`src/country_owned.hpp`, manifest `owned_lists` and `thread_scratch`). Before each
   window's run starts, it reads the objects the subject's lists name and the watching thread's pool, and logs a write
   there as `owned`, apart from the verdict. An object another country's list names too stays `heap`
   (`owned_contested`). `tools/country_write_watch.py` proves every layout fact from the instructions and refused 15 of
   15 wrong manifest values.
2. **The pieces hold it at run time.** A project or situation is one country's only if no other empire names it. The
   projects pass now checks this each day before it starts (`owned_objects_apart`, `src/country_pieces.cpp`): an object
   named by two empires, or an entry that names no object (a null pointer, an id the registry does not hold), means no
   pass that day, and every empire's piece runs at its own turn in the loop (`refused_days`). The second case matters:
   for an id it cannot find, the engine falls back to the shared null situation `[0x33402d0]` and may write it.

What this does not show: that in a war, a federation vote or a fired delayed event the pieces write nothing else. The
watch saw 31 quiet days. A delayed event that fires runs a scripted effect, which can write anything; the narrow re-run
(`research/A3 Diagnostic Run.md`, *The narrow re-verify*) and later sittings are the evidence for more.

**The protection failures were the fence's.** Exactly ten a window, in every window, country and save alike: regions
whose protection the system refused to change, attempted at fence-up. Nothing was changed in them, so they are holes in
the fence, not failures. The watch now logs each such allocation once (`unfenced`, with its address, size, protection,
type and the system's error), skips it from then on, and counts `unfenced_regions` and `unfenced_bytes`;
`protect_failures` keeps only what does matter. `sitting_go.py` accepts up to 16 named holes a run. Which regions they are
is the next run's first line of evidence.

**A bug found on the way, fixed.** The save watch's own-range parameter of `arm()` was named `own_count`, like the
own-block table's counter, so `own_count=0` cleared the parameter and never the table. Blocks a run allocated stayed
"own" in every later window, for every country: the watch was looser than it said. The sitting's "touches shared state"
verdicts stand (a looser watch only hides writes), but its `own` counts include later windows' writes into earlier
windows' blocks. `tests/country_write_watch_test.cpp` now writes an earlier window's block and expects `heap`.
