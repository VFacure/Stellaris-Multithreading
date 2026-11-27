# Event pulses, AI maths and the autosave (C7, C8, C10) on 4.6.0

Backlog tasks C7 (spread the periodic event pulses across days, engine side only), C8 (cheaper approximate maths for AI
scoring, threat and fleet power) and C10 (autosave off the main thread). Mapped in M-59, built in M-60 (Melchior). Static
analysis and standalone tests only: Stellaris was not launched or injected into. Addresses are RVAs of `4_6_0_6b23d65a`.

## C7: Feature2 bit 43 `pulse_spread`, built (`standalone passed`)

**The pulses.** The on_action database is a singleton: `0x1d36f0` allocates 0x170 bytes, stores it at `0x333e2a0` and runs
its constructor `0x542f00`. The loader `0x543880` (reached only through the virtual-base thunk `0x544490`) matches the
fourteen pulse names and stores each one's on_action at [rdi-X]; with the virtual base at object `+0x108` the slots are
`+0x90` (`on_monthly_pulse`) to `+0xf8` (`on_late_game_pulse_country`). The readers:

| Pulse | Fired by | Site |
|---|---|---|
| `on_monthly_pulse` (global) | CGameState::MonthlyUpdate `0x2fcfc0` | once a month; not per country, not spread |
| `on_monthly_pulse_country` (slot `0xc8`) | CCountry::MonthlyUpdateSerial `0x7c1f50`, which MonthlyUpdate calls for every country | `0x7c291c` |
| `on_yearly_pulse_country` (slot `0xd0`) and the bi-yearly, five-year, decade, mid- and late-game country pulses | the yearly update `0x2fe900`, per country | `0x2fef7f` (yearly) |

Both country sites are behind the same test (bit 2 of the country type's event flags, `[[country+0x2ee8]+0x80]`) and fire
through the on_action runner `0x5429c0(unused, on_action, scope, mode 0, extra 0)`. Each builds its CScope (0x170 bytes)
inline: the engine's random number (`0x1c2df80(file, line)`), the vtable `0x25488c8`, the seed hash, the root
`{type 4 = country, id}`. The same construction exists out of line: `0x428040(scope, seed)` (it calls the reset
`0x42b770`, which hashes the seed with the inline sites' constants); the destructor is `0x2cec40` (the vtable's slot 0,
`0x428000`, is the deleting destructor that calls it and frees 0x170 bytes).

**The calendar.** CDate is hours since `0x29c55c0`; the day of the year is (hours/24) mod 360 (`0xa62140`), the month is
day-of-year / 30 (`0xa62110`). The tick `0x2ecf40` runs the daily update, then MonthlyUpdate when the month index
changed and the yearly update when the year changed, in the same tick. So `engine_day % 30 == 0` is a month's first day
and `engine_day % 360 == 0` a year's.

**The feature.** An AI country's monthly pulse fires on day `id % 30` of each month and its yearly pulse on day
`(id % 12) * 30 + id % 30` of each year (the low 24 bits of the id). Each AI country still gets one monthly and one yearly
pulse a month and a year, with the engine's events, scope construction and conditions; only the day moves, so the
first of the month no longer evaluates every empire's pulse events at once. Human countries and multiplayer keep the
engine's timing.

- The runner is hooked (MinHook). Called from either country site (return address `0x7c2921` or `0x2fef84`) for a scope
  whose country is an AI and not on its day, it returns without firing.
- `0xa75e30`, which CGameState::DailyUpdate calls for every country right after CCountry::DailyUpdate (`0x2fa6e5`,
  argument country+`0x3b08`), is hooked. From that site it runs the engine's routine, then fires the pulses due today:
  random draw, `0x428040`, the root, the runner, `0x2cec40`, behind the same flag test.
- Stateless: the rule is a function of the id, the date and the AI test, so a save loaded mid-month fires every pulse
  still due once. A country that turns human (or AI) between the first and its day may miss or repeat one pulse.
- Not spread: the bi-yearly, five-year, decade and game-phase pulses (rare) and the global `on_monthly_pulse`.

Proof: `tools/pulse_spread.py` re-derives every value (the slots against the loader's layout and two independent
readers, the registers the sites hold, the scope routines, the daily loop's instruction boundaries).
`tests/pulse_spread_test.cpp` lays the ten routines at their RVAs, checks them, then drives the engine's own call
instructions with the engine's stack: 3 years of 61 countries (AI, human, no pulse events, one destroyed and one created
mid-year) give exactly one pulse per month and year on the expected day; a run started mid-month and mid-year (a loaded
save) fires each pulse still due once and none twice; multiplayer, other callers, stale and non-country scopes go to the
engine. 9 of 9 layout mutations and 8 of 8 source mutations (run from scratch copies) were caught.

**Gain, honestly.** The work is the same; it is spread over the month, so the month-start frame time drops. A profile
that sums all days of a month (the owner's comparison) will show little; the hitch at the first of the month is what
changes. Seam: if Caspar's country split moves the daily country loop off the main thread, the fire stops (its call no
longer comes from `0x2fa6ea`), and must move to the split's serial step.

### C7 step 3: Feature2 bit 45 `scripted_trigger_cache`, built (`standalone passed`)

**Where the state cannot change.** A cache over a whole day would need, per trigger, proof that it reads nothing the
day changes, which no static pass can give for script. Inside one country's AI update it is given: the AI only queues
its actions, so the game state stands still (the window of `ai_weight_cache`, `rule_cache` and `opinion_cache`). The
cache lives there, for AI scopes, and answers exactly.

**The routine.** A scripted trigger in script (`my_trigger = yes`) is one object of one class per call site: the
class's read slot resolves the template by name and builds the call site's own instance (parameters substituted) at
`+0xd0`. Its vtable is `0x27514a0`, found as the table whose read slot (12) is the routine naming `[%s]: Error in
scripted trigger, cannot find: %s`. Its evaluation is trigger slot 3, `0x1af2f60(this, scope) -> bool`: it asks the
instance's evaluation with the same scope and compares the answer with the call site's yes/no or a value (operators
1, 0x1d3, 0x1d4, 0x3cb, 0x3cc, 0x427). It writes only its stack, reads no global, and calls only virtuals of objects
reached from `this` (plus the bad variant access, which does not return). Nothing calls it directly; the vtable is its
only reference. A second class (`0x257a768`) forwards straight to the instance's own work and is not cached.

**The feature.** The evaluation is hooked. Inside an AI update, a repeat of (call site, scope key) is answered from a
per-thread 1,024 x 4 table, the key kept whole (the call site and the AI weight cache's scope key: identity and three
links). Outside an update, and for a scope with saved targets or parameters, the engine evaluates. Every call site has
its own instance, so the key is per call site: two call sites of one template are two keys.

Proof: `tools/scripted_trigger_cache.py` derives the class, the routine and its facts from the instructions and checks
the manifest. `tests/scripted_trigger_cache_test.cpp` runs the engine's evaluation, country AI update and scope
constructor, relocated, under the production hooks: plain, every path and operator answers as a model of the engine;
hooked, repeats inside an update are remembered and equal the engine's, scopes without a key, nested call sites, a
crowded memory (6,144 call sites), the next update, two threads and the restore behave as described; 3,000 random
updates with 447,035 questions matched the engine, 56,609 evaluated instead of 450,538. 8 of 8 source mutations
(scratch copies) were caught.

**Gain, honestly.** Unmeasured. It saves the repeats of the same call site on the same scope inside one AI update; the
weight and rule caches already remove repeats one level up, so the rest is what this cache can find.

## C8: Feature2 bit 44 `ai_threat_day_cache`, built (`standalone passed`)

**The routine.** `0xcb0e90(out, system, country, mode)` is the system threat sum: it zeroes *out, reads the AI's ratio
(country+`0x3888` -> +`0x250`) and a per-(country, system) value (`0xbf99e0(country+0x1768, [system+8])`), then walks the
system's two fleet id lists (`+0x1268`/`+0x1274`, `+0x12b0`/`+0x12bc`, fleet registry `0x333e920`, null fleet
`0x333eea0`) and adds CalcMilitaryPowerOfHostileFleet `0xcb0bc0` for each. Its ten direct callers: the script trigger
`hostile_military_power` (`0x1b17100`, mode -1) and nine AI call sites in six routines, among them the system hostility
helper `0xd1b080` (`SysHstl`, 22 callers) and the planners `0xd26860`, `0xd26fe0`, `0xd13ad0`, `0xd41250`, `0xcb10ad`.

**The feature.** The threat sum is hooked. Called from one of the nine AI sites (return address) for an AI country in
single player, its answer is kept per thread for the game day in a direct-mapped table (8,192 entries, 192 KB per
thread), keyed by system id, country id and mode. The trigger, other callers and human countries compute. A cached
answer can be up to a day older than the fleets' last move: inexact AI maths, which the owner accepts. Nothing is kept
across days or written to a save.

Proof: `tools/threat_cache.py` finds the routine from the trigger, proves its prologue and callees and lists every call
site (no jump reaches it). `tests/threat_cache_test.cpp` runs the engine's own `0xcb0e90` in place under a real MinHook
hook, its two callees as recorders, entered from the engine's own call instructions: over 40 days of 800 queries the AI
sites answer the day's first answer after the fleets change, a new day recomputes, the trigger, other callers and the
human always compute; three forced table collisions (mode, country, system) each get their own answer; four threads
keep their own answers; multiplayer computes. 3 of 3 layout mutations and 8 of 8 source mutations were caught.

Next C8 layers, not built: the AI's economic scoring, and a war-score distance cache (`0xd519f0` asks a path distance
through `0xb6b120` and the path cache `0x622ae0`; B-29's path day cache covers part of it).

## C10: autosave off the main thread, blocked (evidence)

- **Compression and writing already run off the main thread in the engine.** `CSaveGameTaskManager` (RTTI names of its
  `Update` lambdas; `save_game_task.cpp`) builds a ref-counted job in `0xb802f0` whose callable (vtable `0x259da80`, call
  slot `0xb80920`) runs `0xb7f7a0`: zip the meta data and the gamestate (`Failed Zipping Gamestate!`), then write the file
  locally or to the cloud. `0xb802f0` hands the job to the job system's queue (`[manager+0x2d8]+0x80`, `0x16d6c0` /
  `0x16d570`), and `0x1cf5e00` wakes its workers. The fallback the task names ("move compression and the file write
  off-thread at least") is what the engine already does; a flag (`0x2a296d8` with a count at `+0x6c8`) picks between
  two queueing paths and is not settled.
- **What stops the game is the serialization.** The gamestate text is written by one thread while the game waits; that
  is the path `save_fast_writer` and `save_fast_format` already made faster. Moving it off the main thread needs a
  consistent snapshot of every object the writer visits (countries, planets, pops, fleets, ships, leaders, wars, the
  event queue and the rest), because the next tick changes them. The engine has no copy routine for that state, and a
  hand-written deep copy of the whole game is far outside what can be proven by this project's standalone tests.

So C10 stays open with this blocker; the next layer that is not blocked is making the serialization itself cheaper.

**Corrected in M-64 (A8).** No snapshot is needed. The game waits for the whole write, so the state stands still. The
real blocker is the section writers' own write set. [Main Thread Offload](Main%20Thread%20Offload.md) maps the 74
sections, describes the split, and routes the evidence it needs to the sitting's heap watch.
