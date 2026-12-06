# Offload framework

How work leaves the main thread in this project: the verdict per subsystem, the ceiling, the shared machinery and the
order of the offloads. `docs/PLAN.md` holds the rules every offload follows; this file holds the evidence and the guide.

## Verdict

**Offloading is possible, and no subsystem is impossible.** Three facts from the canon save shape what it can give:

1. **More than two fifths of the main thread is already inside the engine's own parallel passes.** The engine runs them on the
   main thread plus three workers. On a 4-core, 8-thread machine those passes already hold every physical core, so
   they gain only from the second hardware thread of each core.
2. **The rest, under three fifths, is serial, and one routine holds a third of that.** The strike craft manager's serial loop is about
   21% of the main thread. Nothing else serial is above 4%. After it comes a long tail of routines at 1 to 3% each.
3. **The ceiling on this machine is about 1.6x from threads alone**, on top of what is reached by doing less work.
   A tenfold gain is not available from threads on four cores: see *The ceiling*.

So the order is: the strike craft loop first (it is the pilot), then the tail in ranked order, each through the
framework. Offloads and work cuts combine: where the same value is computed many times, the offload computes it once
per distinct input, on a worker.

## The measurement

- **Source.** The stack captures of bench runs A (vanilla code paths) and B (all features) on the canon save:
  `research/private/bench/runs/<run>/sample.jsonl`, 120 s each, every thread.
- **Method.** The main thread is the thread with the most processor cycles. Each sample carries the cycles since the
  thread's previous sample, so shares are shares of main-thread CPU. A sample is *parallel* when its stack holds the
  engine's job runner (4.6.1 `0x1cf9f80`), its parallel-for (`0x1d02390`), the AI dispatcher (`0xc93990`) or the ship
  update's own dispatch (`0x3519d0`, which does not go through the parallel-for); otherwise it is *serial*. A sample belongs to the innermost tick phase on its stack (`research/Phase Clock.md`).
- **Scale.** Run B is 491 ms per game day with the main thread 98% busy: 1% of the main thread is about 4.8 ms a day.
- **Limit.** One 120 s capture per run. The phase clock replaces these shares with measured milliseconds when it runs.

### The main thread on the canon save

| Phase | Run A: parallel | Run A: serial | Run B: parallel | Run B: serial |
|---|---:|---:|---:|---:|
| Micro update (movement, combat rounds, strike craft) | 25.5% | 28.9% | 19.7% | 35.3% |
| AI update | 14.0% | 0.0% | 14.5% | 0.1% |
| Daily update | 4.0% | 13.2% | 4.8% | 13.1% |
| Monthly update | 1.6% | 2.5% | 1.5% | 2.6% |
| Frame (GUI, draw, the game loop) | 0.8% | 9.5% | 1.1% | 7.3% |
| **All** | **45.8%** | **54.2%** | **41.6%** | **58.4%** |

The other threads: three engine workers at about half a core each, and nothing else above 7%. The workers are busy
only while the main thread is inside a parallel pass.

### The serial work, by routine (run B)

Each row is the first routine under its phase, without the parallel passes it launches. Addresses are 4.6.1.

| Share | About ms a day | Routine | What it is |
|---:|---:|---|---|
| 20.6% | 99 | `0x91d070` in the micro update | The strike craft manager's update: its serial loop over every strike craft and missile (`strike_craft.cpp`) |
| 3.8% | 18 | `0x21e2860` in the frame | The program's main routine: the game loop outside every phase |
| 3.4% | 16 | `0x2e7760` in the micro update | `RenderFrame`: frames drawn inside the tick |
| 2.6% | 12 | `0x348c00` in the daily update | A daily-update helper, not yet named |
| 2.5% | 12 | `0x7bf460` in the daily update | `CCountry::DailyUpdate`, every country |
| 2.2% | 10 | `0xf4ea20` in the micro update | Fleet movement's serial part |
| 1.6% | 8 | `0xdb578c` in the micro update | A per-ship target check, not yet named |
| 1.4% | 7 | `0xf686c0` in the monthly update | The monthly colony job pass |
| 1.3% | 6 | `0xd774e0` in the micro update | The per-fleet micro step (`fleet.cpp`, `fleet_combat.cpp`) |
| 1.0% | 5 | `0xeac510` in the micro update | The aura dispatcher: its serial apply |
| 0.7% | 3 | `0xbb01b0` in the micro update | The per-fleet combat step |

About 14% more is spread over routines below 1% each. The ship update `0x2ee790` (2.3%) is not in this table: it is
the main thread's share of a parallel pass, and its serial fill of random values is 0.03%.

### The strike craft update

`0x91d070` runs once per micro update, ten times a game day. It has two halves:

1. **A parallel pass** (`0x91d7b0`, about 13% of the main thread in run B): every craft's own movement, on the
   engine's workers.
2. **A serial loop**, last craft first. For each craft it calls the per-craft update `0x919ed0`, then removes the craft
   if it died.

The per-craft update's cost is its opening, not its attack code. Of its 15.1% of the main thread, 13.8% is in the
routine's own instructions, and nearly all of that lies before the first branch that can change another object:
- it finds the craft's ship and the ship's owner;
- it reads the ship's modifier list and scans it once per speed modifier of the craft's type, and once more for one
  fixed modifier (linear scans; the samples sit on the scan loops and on the loads that miss the cache);
- it scales the type's base speed by the sum, and stores the craft's new speed, limited to one step of acceleration;
- it looks its target up and returns unless the target is in range.

The speed depends only on the ship's modifier list and the craft's type. Every craft of one type on one ship computes
the same value, every micro update. This is the pilot: see *The pilot*.

## The ceiling

**On the reference machine (4 cores, 8 threads).** The engine's parallel passes run on four threads, one per core.
Serial work leaves three cores idle. If a share `m` of the serial work moves to the idle cores and runs there three
times as fast as it holds the main thread now, a day costs `0.42 + 0.58 × (1 − m) + 0.58 × m / 3` of today's.

| Share of the serial work moved | Day's cost | Gain |
|---:|---:|---:|
| 25% | 0.90 | 1.11x |
| 50% | 0.81 | 1.24x |
| 75% | 0.71 | 1.41x |
| 100% (not reachable: object creation and script effects stay) | 0.61 | 1.63x |

The second hardware thread of each core adds about a fifth to a pass that scales. The engine starts three workers on
this machine, not seven; a pool that fills the other four hardware threads during the engine's own passes would cut
the parallel 42% by about a sixth, another 1.07x. That needs the engine's passes to hand work to our pool, which is a
change to its job system and is not planned here.

**So threads alone give about 1.3x to 1.6x here**, and less on a machine with fewer cores. What goes beyond that is
work the offload makes unnecessary: a value computed once per distinct input and not once per object. The strike craft
loop is the first such case.

**On a 2-core, 4-thread machine** the engine's passes already use both cores. An offload still gains when it removes
repeated work, and steps aside when it only spreads the same work: the framework decides per site from the measured
times (see *The framework*).

## Feasibility, by subsystem

The shapes are those of `docs/PLAN.md`. "Share" is of the main thread in run B, serial part only. "Frees" is the
estimate of what the offload takes off the main thread, in ms per game day on the canon save.

| Subsystem | Serial share | Verdict | Shape | Frees | What stays serial, and the evidence |
|---|---:|---|---|---:|---|
| Fleets and movement: strike craft | 20.6% | **Possible. The pilot** | Parallel items with a merge: the speed of every (ship, type) pair on the workers, the engine's loop takes each value from a table | 55 to 65 | Target hits, damage and removal: they change other ships (`0x919ed0` after `0x91a36e`; the removal in `0x91d070`). A hit ends the table's use for that pass |
| Fleets and movement: the rest of the micro update | about 9% | **Possible, piece by piece** | Parallel items with a merge | 15 to 25 | The ship update `0x2ee790` is already a parallel pass; its serial fill of random values costs 0.03%. Combat is not provable statically: about 220 virtual calls in the step (`research/Combat Threads.md`); it needs the checking mode on a live battle |
| Path searches | under 1% | **Possible, not worth it now** | Snapshot, compute, apply | under 3 | Order paths already run in an engine parallel pass (`research/Fleet Performance.md`, B5). The general request is 0.05% of the main thread on the canon save |
| Scripts and events | about 10% (in the phases above) | **Possible for triggers, not for effects** | Parallel items with a merge, for trigger evaluation only | 10 to 20 | Effects create and destroy objects and write any scope. The engine already evaluates triggers on workers in two of its own passes (`research/Country Daily Split.md`, *Script*). A split needs the checking mode per call site, because a mod's trigger can reach any scope |
| The tick's own loop | about 6% | **Possible** | Parallel items with a merge; work cut first | 10 to 15 | Three daily-update helpers of one shape hold most of it (`0x348c00`, `0x349c40`, `0x34a300`, 243 bytes each), with the frames drawn inside the tick. The helpers are not decoded yet: the clock must open them before anything is built |
| Pops, jobs, economy and market | about 2% | **Possible, small** | Parallel items with a merge per planet; snapshot, compute, apply for market values | 5 to 8 | The monthly job pass `0xf686c0` is serial per colony. It is already run less often for the AI (`weekly_jobs`) |
| GUI and render preparation | 7.3% | **Possible** | Overlap with a read-only stretch; snapshot, compute, apply for lists | 10 to 20 | The draw call itself must stay on the thread that owns the device. List building reads the game and writes only GUI objects (`research/Main Thread GUI.md`) |
| AI commands | 0.1% | **Nothing to move** | none | 0 | The AI's thinking is already a parallel pass (14.5%, `research/Main Thread Offload.md`). Its commands are actions and stay serial; they cost 0.1% |
| Countries | 2.5% | **Possible, built once already** | Parallel items with a merge, behind the write fence | 5 to 8 | Messages, script effects and the shared random generator. `src/country_split.*` and `src/country_safety_net.*` carry all three across; `research_split` is the first use |

No row is marked impossible. Two parts stay on the main thread in every row, and the estimates leave them out:
- **Object creation and destruction.** The engine's object tables hand out slots from a free list without a lock
  (`0x91d23d` to `0x91d2b8` is one such removal). Two threads cannot do this at once, and a reader on a worker must not
  hold a slot that a removal frees.
- **Script effects.** An effect may write any object.

What would overcome them: a deferred list (the worker records the creation or the effect, the main thread replays it
in a fixed order). `smt::defer` in `src/country_split.hpp` is that list.

## The framework

`src/offload.hpp` is the one way work leaves the main thread. An offload is a **site**: a named place in the engine's
day, declared once (`OffloadSite site{"name"};`). The framework gives every site the same three things.

### The shapes

| Shape | Call | Who writes the engine's state | Use it when |
|---|---|---|---|
| Items | `offload_items(site, items)` | `apply`, on the calling thread, in index order | The work splits into items, and the caller can wait for them inside its own phase |
| Snapshot, compute, apply | `offload_start`, later `offload_join` | The caller, after the join, from the task's result | The input changes slowly: the caller copies it into the task's context, and applies the result at a fixed point |
| Overlap | The same two calls, with a guard range | The caller, after the join | The task reads live state beside a stretch of the main thread that only reads it. The join is the hard barrier: place it before the tick's first write |

`offload_items` returns false when it did nothing: the site is not active, the game is not single-player, or there are
too few items for a fork. The caller then runs the engine's serial path. An invalid ticket from `offload_start` means
the same.

### The safety every site gets

- **The check.** On a checked pass the work runs both ways on the same input: on the workers and serially on the
  calling thread. The results are compared byte for byte, and the serial one is applied. The first passes of a site are
  checked, then one in every 256 (`OffloadCheckPolicy`).
- **The guard.** A site may declare ranges its workers read. On a checked pass they are fenced read-only while the
  workers run. A worker that writes one fails the site. Another thread that writes one fails it too, and that write
  waits until the workers have ended, so they never see it.
- **The fallback.** A site that fails a check or the guard refuses every later pass for the session and writes
  `offload <name>: failed, serial for the rest of the session: <why>` to the log. The engine's serial path runs from
  then on.
- **Stepping aside.** After its first eight checked passes, a site whose offloaded compute was not faster than the
  serial one steps aside the same way, with its own log line. This is how a site stays out of the way on a machine
  with few cores.
- **The report.** Every 30 game days each site writes one line: its state, its passes, its checks, and the main
  thread's time in it per game day. A site's feature also keeps an activity counter, like every other feature.

### The machine

- **Items** run on the project's pool (`parallel_pool.hpp`): the hardware threads less one, plus the caller.
- **Tasks** run on background lanes: what is left beside the main thread and the engine's own workers
  (`offload_lane_count`). On a machine with none left, a started task runs at its join, on the joining thread: the
  serial path, at the fixed point.
- No site names a core or a count.

### How to write an offload

1. **Find the pure part.** Read the routine and mark the first instruction that can change an object other than the
   item's own, or run script. What comes before it is the candidate. The engine's own parallel passes show what the
   developers already run on workers.
2. **Write `compute`.** It reads shared state and writes only its result slot. It must give the same bytes for the
   same input: no clock, no random draw, no pointer to its own stack in the result.
3. **Write `apply`.** It runs on the calling thread, index 0 first. It is the only step that writes the engine's state.
4. **State the rule that keeps the result valid** from the moment the workers read to the moment the engine uses the
   result, and enforce it in code. For work that the engine's serial loop consumes, that means: stop using the results
   at the first step that can change the workers' inputs.
5. **Add a check against the engine**, not only against your own compute: on a schedule, let the engine compute and
   compare. The framework's check proves the workers agree with a serial run of your code. Only this one proves your
   code agrees with the engine.
6. **Prove it standalone.** Run the engine's extracted routine over a model world, alone and behind the hooks, and
   require the same state after every pass. Add a sabotage run: a write your rule does not expect must end the
   feature, and the passes must still equal the engine's.
7. **Ship it off by default** (`evidence_gated_features`) until a bench run shows its checks clean and its gain.

### A worked example: the pilot, in outline

The strike craft speed (`src/strike_craft_speed.cpp`) is the steps above, in this order:

```cpp
OffloadSite site{"strike_craft_speed"};                 // one site, declared once

// Step 2: on a worker. Reads the craft, its ship, the ship's container, the type; writes only `result`.
void compute_speed(void* context, std::size_t index, void* result);
// Step 3: on the main thread, index 0 first. Fills the table the engine's loop will read.
void keep_speed(void* context, std::size_t index, const void* result);

// In the hook right before the engine's serial loop:
OffloadItems items;
items.count = crafts;
items.result_size = sizeof(Computed);
items.context = &input;                                 // what the workers read, fixed before they start
items.compute = &compute_speed;
items.apply = &keep_speed;
pass.active = offload_items(site, items);               // false: the engine computes this pass itself
```

- **Step 4, the rule.** `serve_run` uses an entry whose craft still has the id, the container and the type it was
  computed from. Once `pass_broken()` is true (a craft has been in range of its target, or the manager's list has
  shrunk), one usable entry in `strike_recheck_every` is left to the engine and compared.
- **Step 5, the check against the engine.** On an engine-checked pass `serve_run` serves nothing, and `check_run`
  compares the engine's speed with the entry's. A difference calls `site.leave(...)`.
- **Step 6, the proof.** `tests/strike_craft_speed_test.cpp`.

### What not to fence

The guard changes page protection. A system call that writes a fenced page fails without a fault, so a fence over
memory other threads hand to the system can break them (`src/world_stop.hpp` records one such crash). Fence only pages
the site knows hold nothing but the workers' input. For wide ranges, stop the other threads first with the world
stop. The pilot declares no guard range for this reason: its inputs are engine heap objects.

### Proof

`tests/offload_test.cpp` covers each shape, the check, the guard on both sides (a worker's write, another thread's
write), stepping aside, a throwing compute and the report. It runs no game code.

## The pilot: strike craft speed

Feature `strike_craft_speed` (second word, bit 50; `src/strike_craft_speed.hpp`). It is on by default since its
first bench (run G, below).

- **What moves.** The top speed of every strike craft and missile, computed on the worker pool right before the
  manager's serial loop, while the main thread waits. The per-craft update then takes its speed from a table and
  skips the engine's own computation: the ship's modifier list is not scanned on the main thread.
- **Why it is safe to read there.** The workers run between the engine's own parallel pass and its serial loop. That
  parallel pass makes the same reads on the engine's workers: the ship lookup and the modifier getter (4.6.1
  `0x91b662` to `0x91b6aa`).
- **The rule that keeps the table valid.** A served craft must still have the id, the container and the type its
  entry was computed from.
- **After a hit.** A craft in range of its target runs the update's second half, which hits ships and can run script,
  and the loop removes dead craft. Either could change a ship's modifiers under the table. The first build therefore
  left every speed to the engine from the first hit or removal of a pass (the strict rule), and compared each with
  the table. On run G all 22.0 million of them were equal: 8.3% of the year's speeds, and a quarter to a third in
  the months with large battles. The table is now served after a hit too. One usable entry in 16 after a hit
  (`strike_recheck_every`) is left to the engine and compared. The first that differs brings the strict rule back
  for the session, with a log line; the feature goes on serving before a hit.
- **What a difference after a hit would mean.** A speed served between the change and the recheck that sees it is one
  micro update old: a craft's top speed follows a change of its ship's speed modifiers a tenth of a day late. The
  model world of the test makes every hit change a ship, and there the recheck sees it within the first passes.
- **The checks.** The framework compares the workers with a serial run. On engine-checked passes (the first 64, then
  one in 64) nothing is served: the engine computes every speed, and each is compared with the table's. A difference
  before any hit ends the feature for the session.
- **What the log shows.** The activity line counts the speeds served, the passes, the engine speeds checked equal, and
  what was declined and why. Three counters watch the time after a hit: the speeds taken from the table there, the
  engine's speeds that still equalled it, and those that differed. The offload line gives the main thread's time in
  the passes per game day, over the days since the line before it.
- **Run G** (1.4.3, the canon bench year, 2026-12-05, `research/private/bench/RUNS.md`): 404.4 ms a game day against
  442.8 for 1.4.2; the micro update 203 ms against 227. No mismatch, no guard hit, no speed that differed after a hit.
  Checked passes: 69 ms on the workers against 247 ms serial.
- **The hooks.** Five mid-routine runs in the manager and the update, found and proven on both builds by
  `tools/strike_craft_speed.py`. The two routines are the same instruction for instruction on 4.6.0 and 4.6.1.
- **Proof.** `tests/strike_craft_speed_test.cpp` runs the engine's manager and update over a model world, alone and
  behind the hooks: serving after a hit where hits change no ship, under the strict rule where they do, engine-checked,
  with too few craft, and under sabotage. Where hits change ships and the table is served after them, the recheck must
  bring the strict rule back.
- **Gain.** Run G: 24 ms of the micro update. Serving after a hit adds the 8.3% of speeds the strict rule left to the
  engine; its bench is still to run.

### The manager's loop: `strike_craft_skip`

Feature `strike_craft_skip` (second word, bit 55; `src/strike_craft_speed.hpp`). Off by default until its bench. It
needs `strike_craft_speed`: it is a second use of the same pass.

- **What it takes off the main thread.** On run I (1.4.4) the manager's own loop is 3.9% of the main thread, nearly
  all of it the cache miss on the craft's dead flag (`+0xa8`), and the per-craft update 4.4%: about 28 ms a day
  together. With the speed served, the update's cost is its lookups (ship, fleet, target) and the target's position.
- **What the update does for most craft.** After the top speed it stores the craft's new speed (one step of
  acceleration, at most the top speed), then returns, having written nothing else, when the target is not valid,
  when the craft is still below its top speed, or when the target is out of range (4.6.1 `0x919ed0` `+0x35c` to
  `+0x498`). Only a craft at its top speed and in range goes on to the hit.
- **The decision.** The workers run that path for every craft beside its speed: idle (one of the three returns), busy
  (in range), or unknown. The path calls two routines and three virtual functions:
  - the target lookup (`0x9ac000`) and the distance (`0x3a9a00`) write no memory but their result;
    `tools/strike_craft_skip.py` pins their shapes and audits every write on both builds;
  - the target's validity (`+0x78`), its position (`+8`) and the ship's modifier getter (`+0x90`) are decided only
    when the code is exactly `mov al,1 ; ret`, `xor al,al ; ret` or `lea rax,[rcx+disp] ; ret`, inside the image,
    directly or through one `sub rcx,imm8 ; jmp` adjustor. Every call there sampled in runs G to I landed in one of
    these forms (4.6.1 `0x1c8a60`, the thunk `0xdac9bc`, `0x1ca1c0`, `0x1ca220`). Other code makes the craft unknown.
- **The skip.** A run at the loop's head (`+0x75`) stores an idle craft's new speed and goes on to the loop's step
  (`+0x27b`): no lookup, no flag test, no update.
- **The whole pass.** When the workers find every craft of a pass idle, the prepare run stores every new speed in one
  loop and goes on at the manager's epilogue: no run at the head for each craft. No craft acts and none is removed,
  so the stores are the loop's only effect, each to its own craft, and their order does not matter.
- **The rule.** From the first craft of a pass that the engine updates or removes, the rest of the pass is the
  engine's. Until then the main thread has written nothing since the workers read except the new speeds of the craft
  skipped before, and each is read only by its own craft's decision. So unproven code, a hit and a removal can never
  make a skipped craft's decision stale.
- **The check against the engine.** On engine-checked passes (the pilot's: the first 64, then one in 64) nothing is
  skipped. While the pass is live, each decided craft's update is watched: it must store the decided speed, and reach
  the hit exactly when the decision said busy. A difference stops the skipping for the session, with a log line.
- **What the log shows.** The activity line counts the craft skipped, the passes skipped whole, the engine-checked
  updates that matched, and the craft declined: after the pass's first engine update, in range, or undecided.
- **Proof.** `tests/strike_craft_speed_test.cpp` places the forms in its fake image and runs the engine's manager
  and update over a world whose getters and targets are those forms: passes equal the engine alone with skipping,
  every pass engine-checked, and unproven targets whose validity writes another craft's speed; in the plain world,
  whose code is the test's own, nothing is skipped. In a calm world, where no craft dies, returns or arrives, passes
  whose craft are all idle are skipped whole and the others go craft by craft.
- **Gain.** Run J (1.4.5, `research/private/bench/RUNS.md`): 11.7 million craft skipped per 30 days, none declined in
  most windows and none differed, yet the micro update moved only 0.9 ms a day against run K. For each craft the run
  at the head saves and restores every register and calls a handler, which costs about what a skipped craft saved.
  In the busiest window every pass was idle as a whole, so the whole-pass skip removes that cost there; its bench is
  still to run.

### The per-craft body's angle wrap: `strike_angle_wrap`

Feature `strike_angle_wrap` (second word, bit 63; `src/strike_angle_wrap.hpp`). Off by default until its bench. It is
not an offload: it makes the engine's own per-craft body cheaper wherever it runs.

- **What run M shows** (1.4.6; *The micro update on run M*, below). The engine's parallel pass over the craft holds
  the main thread 52.5 ms a game day: 28.0 running its own share of the craft and 24.5 waiting in the job wait for the
  workers' last ones. On the worker threads, 135 of the per-craft body's 429 samples (4.6.1 `0x91b360`) sit in two
  short loops at its head, `+0x40` and `+0x60`.
- **What the loops do.** The body takes the angle from the craft's heading to its new direction and wraps it into
  [-B, B] (B = 314200, pi in fixed point) by taking away or adding the period P (628400, 2 pi) once per turn. A craft's
  heading is never wrapped back, so on a late-game save the difference holds many turns and the loops run that many
  times.
- **The closed form.** With |x| - B - 1 = qP + r for |x| > B, the loops leave:
  - x - (q + 1)P for x > B;
  - x + (q + 1)P for x < -B;
  - otherwise x.
  It is exact for every 64-bit x when 0 < P <= 2B + 1, and the engine's P is 2B. With a larger P the add loop could
  undo part of the subtract loop, which the closed form does not do.
- **The patch.** 70 bytes written over the loops at start-up, with the result in rax and r10 as the loops leave it.
  - The period's global has one writer, so the patch holds P = 628400 itself. It divides by it with a multiplication
    by its reciprocal, exact for every value below 2^63; a 64-bit division costs 40 to 90 cycles on the processors of
    the Skylake family.
  - It also writes rdx and the flags, which the next instructions write before they read either.
  - It reads and writes no memory, does not read r8 and calls nothing, so nothing of ours runs per craft. The
    extension restores the loops' bytes when it unloads.
- **What the tool proves** (`tools/strike_angle_wrap.py`, both builds): the loops' exact bytes, found once; the lines
  before them load the difference and the period from one global; no branch from outside lands inside them; the
  period's global has one writer in the code, storing 628400; and the lines after them read r10 and write rdx and the
  flags before reading them.
- **Proof.** `tests/strike_angle_wrap_test.cpp` builds the engine's own loop bytes and the replacement into two
  functions and requires the same rax and r10 from both. The loops get the engine's period in r8 and the replacement
  gets junk there. The inputs: every x within four periods of zero, both sides of every turn boundary up to 2,000
  turns, and random values up to a million turns. Where the loops would run too long, the 64-bit edges, the turn
  boundaries near them and a million random values are checked against a 128-bit reference that is itself checked
  against the loop. It then writes the patch into a fake image, restores it, and refuses an image with one byte
  changed, in the site or outside it.
- **Gain.** Still to bench. The loops are about a third of the pass's work on the workers, so the main thread's wait
  in the pass should shrink by up to about 15 ms a game day.

### The engine's fixed-point sine: `fixed_sine`

Feature `fixed_sine` (second word, bit 7; `src/fixed_sine.hpp`). Off by default until its bench. Like the angle wrap,
it makes engine code cheaper wherever it runs.

- **What run M shows.** The engine's sine and cosine reduce the angle to [0, pi/2] and call one routine, the series
  (4.6.1 `0x1d03ec0`, 18 call sites: the two wrappers and inlined copies). 242 of run M's samples have their leaf in
  it: 211 on the worker threads, 133 of them in the strike craft pass's per-craft body (as many as the angle wrap's
  loops), and 31 on the main thread, about 4 ms a game day. 157 of the 242 sit on the instruction right after its
  division.
- **What the series does.** x - x^3/3! + x^5/5! in fixed point (1e5 = 1), in three iterations: each divides the power
  by its factorial with a 64-bit idiv (by 1, 6 and 120), then raises the power by x^2 with a pair of fixed-point
  products. The pair after the last term is not used. A 64-bit idiv costs 40 to 90 cycles on the Skylake family.
- **The rewrite.** The routine's body is written again from `+0x1d` (435 bytes); its prologue and epilogue stay, so its
  unwind data still describes it.
  - The terms divide by 6 and 120 with a multiplication by the reciprocal, truncating toward zero as idiv does.
  - The pair of products is the routine's own bytes, copied, and runs three times as in the engine; the loop's counter
    ends at zero as the engine's does.
  - So at the return every general register and the arithmetic flags hold what the engine's routine leaves, and the
    only memory written is the result. No caller can tell the two apart, so none needs to be checked.
- **What the tool proves** (`tools/fixed_sine.py`, both builds; the 464 bytes are the same on 4.6.0 and 4.6.1):
  - the routine, by its hash, and its unwind data, exactly;
  - that it calls nothing and reads no global, and the pair of products it copies;
  - that no branch from outside lands past its entry (18 direct callers on each build), and that no 8-byte pointer or
    4-byte RVA in the image's data names its body.
- **Proof.** `tests/fixed_sine_test.cpp` calls the engine's routine and the rewrite through a small thunk that seeds
  every general register with the same random values. It compares rax, rcx, rdx, r8 to r11, every callee-saved
  register, the arithmetic flags and the result, on:
  - every value within 2^21 (the sine passes 0 to 157,080);
  - 40,000 values of every magnitude up to 2^63 and their negatives (the products' slow path);
  - the 64-bit edges, and a million random values.
  It then writes the patch into a fake image, runs it there, restores it, and refuses a routine with one byte changed
  in its body or its prologue.
- **Gain.** Still to bench. On the worker threads of the strike craft pass the series is as large as the angle wrap's
  loops were, and most of it is the divisions.

### The engine's inlined id searches: `inline_id_scan`

Feature `inline_id_scan` (second word, bit 10; `src/inline_id_scan.hpp`). Off by default until its bench. Like the sine,
it makes engine code cheaper wherever it runs.

- **What run O shows** (1.4.8; *The micro update on run O*, below). The strike craft pass's per-craft work calls a
  modifier sum (4.6.1 `0x91c9b0`): for each of a list's items it looks the item's modifier up in the ship's container,
  one id per step, and adds the value, capped as the engine's general lookup caps it. That lookup is inlined, so
  `modifier_scan`, which detours the two lookup routines, never sees it. Its loop is about a seventh of the pass's work
  on the worker threads. Image-wide, 28 such loops have samples, 6.5 ms a game day on the main thread alone.
- **The loop.** `movsxd D, I ; cmp dword ptr [A + D*4], K ; je FOUND ; inc I ; cmp I, N ; jl LOOP`, registers varying
  by site: a do-while from slot I. At FOUND, I and D hold the first slot holding K and the flags are that compare's; at
  EXIT, I = N, D = N - 1 sign-extended and the flags those of `cmp I, N`.
- **The thunk.** A jump over the loop's movsxd and compare goes to a thunk built for the site from the loop's own
  instruction bytes:
  - slot I is compared and the count tested as the loop does (so a slot at or past N on entry is read as the loop reads
    it);
  - with eight or more slots left, four per step with SSE2 (pcmpeqd, then the first matching lane), reading only slots
    below N; xmm0 and xmm1 are saved below a moved stack pointer and put back whole;
  - the rest one per step with the loop's own bytes;
  - every exit runs the loop's own compare on its final slot, so every general register, xmm0, xmm1 and the flags leave
    the thunk as they leave the loop. The cap and everything after FOUND stay the engine's.
- **What the log shows.** The activity line gives the sites patched and the searches at the two sites that matter most:
  the strike craft modifier sum and the AI and script lookups (the manifest's `counted`, per build). Their thunks add 1
  to the calling thread's shard on entry, as the activity counters do, with D and the flags, which the loop writes
  next, so the count changes nothing the loop leaves.
- **What the tool proves** (`tools/inline_id_scan.py`, both builds: 108 sites in 72 routines each): the exact shape
  (five distinct registers, none rsp; `[A + D*4]` with no displacement; the jl closing the loop), each routine by its
  hash, no branch into the bytes the jump covers, both exits in the routine. Twelve candidates of other shapes are
  listed as refused. The manifest claims each whole loop as written, so no other feature may write inside it.
- **Proof.** `tests/inline_id_scan_test.cpp` runs every site's loop at its own address in a fake image and its thunk on
  the same states: 1 to 300 ids ending against a page that cannot be read, the key absent, first, last, repeated or at
  the start, the search starting at 0, inside, at the count or past it, every other register random. An int3 at each
  exit and a vectored handler record every general register, the flags, xmm0 and xmm1; they must be equal, at the same
  exit, with no read the loop does not make. Then every jump is written through the DLL's own preparation, every site
  run through it, and all put back. Before building, a model of the thunk in an emulator of the instructions it uses
  agreed with every loop on 12,960 states per build, and caught three deliberately broken emitters.
- **Gain.** Still to bench. The loops' samples suggest about 4 to 6 ms a game day directly on the main thread, and a
  shorter strike craft pass.

### The target search's candidate lists: `strike_target_lists`

Feature `strike_target_lists` (second word, bit 11; `src/strike_target_lists.hpp`). Off by default until its bench.

- **What run O shows** (1.4.8). Under the strike craft pass's per-item callback, the target check (4.6.1 `0xbb26d0`) is
  about 15% of the worker threads' work, and the target search it calls (`0xbb2a00`) most of that. The search starts
  with two builders (`0xd959d0`, `0xd95aa0`): for every fleet in its owner's fleet's combat list (`[fleet + 0x7a8]`, a
  16-byte entry per engaged fleet), the listed fleet's first id array (`+0x920`) or its second (`+0x940`), appended into
  an engine vector that grows a fleet at a time. The builders and the allocations behind their appends are about 8% of
  the pass's worker time, and every searching craft of a fleet repeats them.
- **The context is the owner's fleet.** The target check looks `[owner + 0xa58]` up in the same table, with the same
  default, as the builders look up the engaged fleets: the search's context is a fleet, not an engagement object.
- **Nothing the pass runs writes the lists' sources.** The wrapper is the pass's call, so nothing runs between the
  build and the pass. Inside it, the 87 routines both per-item loops reach by direct calls (leaf routines followed too)
  store to no field in `0x7a8`-`0x7b7` or `0x920`-`0x94f` and form no pointer to one. The virtual calls of the check
  and the search (slots `+8`, `+0x70`, `+0x78` of the object the type lookup returns) resolve through the constructors
  that install them (this executable has almost no RTTI) to read-only getters of the ship, strike craft and type-1
  classes; the ship's `+0x70` makes one more virtual call, to a getter too. Those twelve routines store nothing at all.
- **Every buffer the search frees is one the engine's operator new handed out.** The search reads only its vectors'
  data and size, never their capacity, and never grows them. Each of its three exits frees a buffer through the engine's
  operator delete when it is not null, and its C++ unwind data (`__CxxFrameHandler4`) holds exactly one action per
  vector, the engine's vector destructor, which does the same. The builder calls run in the unwind states that destroy
  nothing (list a) or only list a (list b). The append grows through the same operator new.
- **The pass's scratch.** Above its home area the pass writes its caller's fifth-argument slot as scratch; the manager
  reserves six arguments' room there. The wrapper calls the pass with six arguments, and the tool proves the pass only
  writes that area, within 0x30 bytes.
- **The feature.** The manager's call of the pass goes to a wrapper. It walks the pass's crafts as the pass will (the
  craft, its owner, the owner's busy flag, the owner's fleet), builds both lists of every fleet it meets with the
  engine's builders, publishes them, calls the pass and destroys them with the engine's vector destructor. The search's
  two builder calls go to a filler. A search the target check made (its return address, read from the search's frame,
  is the check's; the tool derives the slot from the search's prologue) on a built fleet gets one operator new
  allocation holding the built list, or none for an empty one, exactly as the engine's builder leaves it but for the
  capacity. Every other search uses the engine's builder.
- **Checked passes.** The first 64 passes, then one in 64, serve nothing: every search uses the engine's builder and
  compares its list with the built one, element by element. The first difference turns the feature off at once for
  every worker, and no list is compared or served after it. The activity line gives the lists served, the fleets
  built, the lists compared equal and different, and the searches left to the engine (another caller, a fleet not
  built).
- **Proof.** `tests/strike_target_lists_test.cpp` runs the engine's search, builders, append, deallocate, destructor,
  rotate and distance at their own addresses in a fake image, over model worlds of fleets with combat lists, ships and
  candidates, stale and missing ids among them, the pass a test routine calling the search from the check's own call
  site. Each pass runs with the engine's builders and through the feature; every search must return the engine's target
  and visit the engine's candidates in its order, every freed buffer must be one operator new handed out and still
  live, nothing may stay live after a pass, and the checked and served passes and the counts must add up. A fleet array
  changed inside a checked pass must be caught once and turn the feature off; one changed between passes must be
  rebuilt and served right. Fourteen broken variants of the module are each caught.
- **Gain.** Still to bench: up to about 8% of the strike craft pass's worker time, less the walk and one copy per
  search.

## The offloads to take next, ranked

The first list, from runs A and B. Items 1 to 10 are built or decoded; what is left in 1.4.6 is ranked again below
(*What is left in 1.4.6, ranked*).

Each is one item for one agent, built on `offload.hpp` by the steps above. "Frees" is from the canon-save table; the
phase clock's first run replaces these figures.

| # | Offload | Shape | Frees (ms a day) | First step |
|---|---|---|---:|---|
| 1 | Strike craft: serve the table after a hit. Built (*The pilot*, After a hit); its bench is still to run | Items | up to 10 more | Bench it against run G |
| 2 | Strike craft: the manager's own loop (the craft lookup and the dead-craft test, about 5% of the main thread). Built (*The manager's loop: `strike_craft_skip`*); its bench is still to run | Items | 15 to 20 | Bench it against run I |
| 3 | Frames drawn inside the tick (`0x2e7760`). **Decoded: not buildable, and nothing else in it pays** (*Frames drawn inside the tick, decoded*) | none | 0 | |
| 4 | Fleet movement's serial part (`0xf4ea20`) and the per-fleet micro step (`0xd774e0`). **Decoded: neither can hand its fleets to the workers exactly; their memory waits are prefetched instead (`fleet_prefetch`, built)** (*Item 4, decoded*) | none; a relay | 4 to 4.5, its bench | Bench `fleet_prefetch = on` |
| 5 | The three daily-update helpers (`0x348c00`, `0x349c40`, `0x34a300`) | Items | 10 to 15 | Decode one; they share a shape |
| 6 | `CCountry::DailyUpdate` pieces that only read. **Decoded (run I), and `tech_scan` built for the one that only reads** (*Item 6, decoded (run I)*): the tech alternatives' can-research checks, 2.8 to 4.4 ms a day; the rest writes from its start, or is item 9's | Items, checked against the engine | 2 to 3.5, its bench | Bench `tech_scan` against run I |
| 7 | The per-ship target check (`0xdb578c`) and the aura dispatcher's apply (`0xeac510`). **Decoded (run I), and `hangar_refill` built** (*Item 7, decoded (run I)*): the target check is the step's in-combat weapons; the out-of-combat hangar refills move to the workers; the aura dispatcher keeps nothing worth moving | Items, on the ship walk | 2 to 3, its bench | Bench `hangar_refill` with `ship_step_skip` against run I |
| 8 | The monthly colony job pass (`0xf686c0`). **Decoded: nothing exact to move** (*Item 8, decoded (run I)*): the engine already computes each colony's month on its workers, and the serial apply writes from its first step | none | 0 | |
| 9 | Script triggers at a call site that only reads. **Ranked, and `component_weights` built for the hottest** (*Script triggers at a call site that only reads*): serial triggers are 12.7 ms a day in run I, spread over askers of 1 to 3 ms | Items, with the check per call site | 3 to 10 | Bench `component_weights` against run I |
| 10 | The passes' tails: the main thread waits 84 ms a day for the workers' last tasks in run I, 28 of them in the strike craft pass (4 in run H). **Decoded, and `pass_grain` built** (*The passes' tails, decoded*) | Items, a finer split | up to 25 | Bench `pass_grain`: its line compares the wait per pass on the engine's chunks and on finer ones |

## What is left in 1.4.6, ranked (run M)

What the main thread still does in 1.4.6 (run M: 343.2 ms a game day corrected, 1.99x, 410% CPU), where it can go, and
the order to take it. The 1.0 bar is about 272 ms a day: about 70 ms more. Source: run M's clock (the year) and its
capture (`sample.jsonl`, 2,522 main-thread samples, about 0.13 ms a day each), placed as in *The tick's own day*: every
caller of the job runner counts as a pass, the task wait and the frame-smoothing loops' spins as waiting, unwind chunks
folded into their routines, our DLL's frames named from its symbols. Scripts: `research/private/m120/` (`split.py`).

**Result.**
- **The capture books 335 ms a day to the main thread: 87 in the engine's passes, 86 waiting, 163 serial.** The waits
  are inflated by the capture: the sampler is a ninth busy thread on eight hardware threads, and it takes one from the
  worker that holds a pass's last claim. The strike craft pass's tail is 25.8 ms a day in the capture and 1.1 to 1.5 in
  `pass_grain`'s year-long lines on finer days. Waits are ranked from those lines and the clock, not from the capture.
- **The largest serial item is our own.** Our DLL holds 58 ms a day of the main thread outside waits. 35 of it is the
  strike craft offload's prepare run: the framework's serial apply (`keep_speed`, 18), waking and joining the pool
  (6.8), zeroing a buffer of every result (3.8), the run itself (3.6) and the rest of `offload_items` (1.8). The ship
  and aura sites' prepare runs add 4.4 (their apply `keep_entry` 1.3, the pool 2.3). The strike craft site's own timer
  puts its passes at 20 to 26 ms of the main thread a day over the year. Each item's apply reads a result another core
  wrote and stores it into a table: cache traffic, one item at a time, on the one thread that is the wall.
- **The AI phase is one long item a day, not a balance problem.** `tick/ai` is 38.2 ms a day. The main thread runs about
  8 ms of AI items and 3 of frames, then spins about 27 while a worker finishes. All threads together spend about 55 ms
  a day on AI items, so eight threads could finish them in about 8. Of the workers sampled within 12 ms of the main
  thread's spin, about one in eight is busy: on average one of the seven.
- **`component_weights` served nothing in run M.** On its seventh pass one weight computed on the pool differed from the
  main thread's, and the site ended itself, as designed (*Run M, and the repair* below).

| # | Pathway | Where it is in run M | Frees (ms a day) | Shape | Exact | First step |
|---|---|---|---:|---|---|---|
| 1 | **The framework's own cost on the main thread.** The workers apply what belongs to one slot; the join spins briefly, then sleeps and is woken once | The strike craft site 35 and the ship and aura sites 4.4 in the capture; the strike craft site's timer 20 to 26 a day | 10 to 15 (most of it the strike craft site's apply and buffer) | Items, applied on the workers | yes: the same writes, each to its own slot; checked passes run as before | **Built: `offload_lean`** (below), with the strike craft site opted in (its apply raises a flag for "a craft is not idle" instead of counting the idle ones). Bench it against run M |
| 2 | **The AI dispatcher's long item. Decoded, and `ai_item_order` built** (*The AI dispatcher's long item*): one large empire's weekly planning, mostly the interior minister's station searches | `tick/ai`: about 27 of its 38 ms is the main thread waiting; 87.7 and 61.2 ms on two weekdays, 19 to 27 on the others | ordering: a few, its bench; a split: not exact on what is known | Order the costliest first (built) | ordering: yes; a split: not on what is known (one country per thread; run M's difference) | Bench `ai_item_order`: its line names the long item's country and compares the control days |
| 3 | **`component_weights`, repaired** | The search 5.4 ms a day on the main thread in the capture (4.0 in run I, 13.6 in run L), in bursts: the top 1% of days hold 300 to 400 ms in `day/countries` | 3 to 5 | Items | yes, checked against the engine | **Built** (below): no fork inside a country's AI update. Bench it with `offload_lean` |
| 4 | The modifier cascade's task list (`0x1d08480`, `modifiers/flush`). **Decoded: nothing to order** (*The modifier flush's task graph, decoded*) | 10.1 a day; its wait 3.5 to 11 a day in `pass_grain`'s lines | under 0.5 | none: its nodes are parallel passes themselves | | The main thread taking part in the held node's pass while it waits (not built) |
| 5 | The ships' daily pass (`0xdb1310`, `tick/day`) | 4.8 serial: the repair under `fleet_hibernate`'s wrapper 2.6 (our sleep test 1.3, the engine's repair 1.3), the rest under 0.9 each | 2 to 3 | A cheaper sleep test; then items per ship | yes | Profile the wrapper's own test (`ship_repair_sleeps`) |
| 6 | The per-fleet context map in the micro update (loops 3 and 5) | Its insert 1.2 and its lookup and copy 1.2 (2.4 in run B) | about 2 | A move in place of the copy (*Each part*, 5) | yes | The fleet loops' lane |
| 7 | The idler's game-state update outside the tick (`0x1dcf50` → `0x1c13520` → `0x1c145f0`) | 4.6, spread over the commands it runs (`0xefcfb0` 1.9, `0x792810` 0.8, nothing else above 0.5) | under 1 each | none | | Not worth a feature |
| 8 | Draw, widgets, nested frames (`frame/idler` 34.5, `frame/gui` 12.9) | The device's thread and the widgets (*Frames drawn inside the tick, decoded*) | 0 | none | | Stays |
| 9 | `tick/month` | 14.2 a day with the game's one-off month spread; the colony job pass 4.9 (decoded: nothing exact to move), the rest under 1 | 0 | | | Decoded |
| 10 | Trigger call sites after `component_weights` | The tech alternatives (the country daily pieces' lane), the country pulse events' triggers 1.5 (run I), the colony job pass's 1.2, opinion modifiers 0.8 | under 1.5 each | Items | | No site of an item's size is left |

The country daily pieces, the strike craft loop and the fleet loops have their own lanes; rows 6 and 10 name what falls
in them. Row 1's strike craft change is the five lines of its apply, made with the framework's.

### Built: the lean passes (`offload_lean`)

Feature `offload_lean` (second word, bit 61; `src/offload.hpp`, `src/parallel_pool.hpp`). Off by default until its
bench. It has no engine code of its own: it changes how the framework runs the sites' passes.
- **The workers apply.** A site may declare that its apply writes only what belongs to its own index, into tables the
  site reads only after the pass returned true (`OffloadItems::apply_anywhere`). On an unchecked pass, each worker then
  computes an item into a result zeroed for it alone and applies it at once. The calling thread neither applies nor
  holds a buffer of every result, and no such buffer is zeroed or read. Checked passes run as before: both ways,
  compared, applied in index order on the calling thread.
- **The lean join.** Every parallel pass, offloaded or not: once the calling thread has run out of claims it spins up to
  50 microseconds for the workers still finishing theirs, and sleeps only if one is still inside after that. Only the
  last worker to leave wakes it; before, every leaving worker did.
- **Why the results are the engine's.** An item's compute and apply are the same functions with the same input; only
  the thread that runs the apply changes, and no two items write the same byte. A pass that throws returns false, as
  before, and the site reads none of what was applied.
- **Who opts in.** The strike craft site, which is the one that pays: its apply writes the craft's table slot (live craft
  of one pass have distinct slots) and its decision at its loop index. It used to count the idle craft to know whether
  a whole pass was idle; it now raises a flag when a craft is not idle, which a worker writes at most once a pass.
  `component_weights` too (its apply fills its candidate's slot). The ship and aura sites can follow the same way.
- **What the log shows.** The activity line counts the passes joined lean, the items the workers applied, the passes
  they applied and the joins that slept after the spin. Each site's offload line gives its main-thread time per day,
  comparable with run M's.
- **Proof.** `tests/offload_test.cpp`: off, nothing changes; on, each item is computed and applied once on the workers
  with the serial values, each into a zeroed result; a checked pass applies in order on the calling thread; a site that
  does not opt in is applied in order; a slow worker makes the join sleep, and the pass returns only after every item;
  a throwing pass is handed back. `tests/strike_craft_speed_test.cpp` runs the mild world and the calm world again with
  the lean passes on: the same speeds served, the same craft and passes skipped, equal to the engine.
  `tests/component_weights_test.cpp` serves every search with the lean passes on, equal to the engine. Source mutants:
  see the commit.
- **Expected.** Most of the strike craft site's apply and buffer (about 22 ms a day of the capture, 10 to 15 on its
  timer) and part of the pool's waking, in every site's passes.

### Run N: the strike craft site's cost moved into the whole-pass skip

- **What run N shows.** `offload_lean` ran: 12 million items a month applied on the workers, about 1,000 passes a
  month applied there. Yet the strike craft site's offload line still read 19 to 23 ms a day of the main thread, as
  in run M. In run N's capture 19.3 ms a day of the main thread is `skip_whole_pass` (the whole-pass skip,
  `strike_craft_speed.cpp`), on its two loads: each decision's craft pointer and that craft's speed field.
- **Why.** In run M the serial apply (`keep_speed`, 18 ms a day) wrote every decision on the main thread, so the
  whole-pass loop that follows found those lines in its cache. With the lean passes the workers write the decisions,
  and the loop then walks about 30,000 decisions and 30,000 craft a pass, every line written or last read by another
  core. The cost moved from the apply into the next serial reader; it did not move into the join.
- **The repair.** The whole pass's stores run on the worker pool (`parallel_for`, chunks of 256 craft, from 2,048
  craft up), which returns only after every store. Each store goes to its own craft and their order is free, as
  before. `tests/strike_craft_speed_test.cpp`'s calm world (6,000 craft, passes skipped whole, with and without the
  lean passes) checks the result against the engine. Expected: most of the 19 ms a day, less the pool's round trip
  (about ten passes a day).

## The AI dispatcher's long item (run M)

What `tick/ai` holds in run M, what its long item is, whether it splits, and the order built for it. Source: run M's
clock (one row a game day) and its capture, placed as in *What is left in 1.4.6, ranked*; the instructions of 4.6.1 and
4.6.0. Scripts: `research/private/m122/` (`ai_items.py`, `runs.py`, `long_parts.py`, `subtree.py`, `stores.py`).

**Result.**
- **The phase follows the week.** `tick/ai` averages 38.2 ms a game day; its median is 23.3. By the clock's day modulo
  seven it is 87.7 and 61.2 ms on two days and 18.8 to 27.5 on the other five. `weekly_ai` plans each empire at peace on
  its own weekday, so the large empires' planning falls on two days of seven. The days above 60 ms are a quarter of
  the days and hold 60% of the phase.
- **The long item is one empire's planning.** The phase's items cost 55.5 ms a day on every thread (46.8 on the
  workers, 8.7 on the main thread). A worker sampled inside AI items on consecutive sweeps (47 ms apart) was inside one
  item: the capture holds 13 runs of three to five samples, 62 to 157 ms. The main thread spends 21.7 ms a day in the
  dispatcher's loop waiting and about 5 more in that loop's frame checks.
- **What a long item does.** The planner (`0x1cb8670`) runs three stages over the AI's ministers (the planner's slots
  29 to 31: `0x1cb8ad0`, `0x1cb8e00`, `0x1cb9160`). Inside long items (runs of two samples or more, 15.5 ms a day):
  - stage 2, 63%: the interior minister's station searches, one `BuildStation` call (`0xccd940`) per construction ship
    (33%), and the diplomatic stance (`0xd51d20` → `0xd53ad0`, 16%);
  - stage 3, 32%: the interior minister's jobs (`0xcc9780`, 17%) and building plans (`0xc4e410`, 11%).
  Over every item the station searches are 19.2 ms a day: about 3 ms a call, six or seven calls a day by
  `ai_construction_ships`' line. Two fifths of each call is the megastructure placement search (`0xce7dc0`), which
  scores every system the ship can reach. Stage 1's resource tables (`0xcc6160` → `0xc183b0`) are 11.4 ms a day, in short
  items.
- **The order of the items is free.** Once a tick the AI phase (`0x300820`; 4.6.0 `0x300080`) calls the dispatcher
  (`0xc93650`; `0xc91d10`) with its list of country AIs. With the defaults the dispatcher hands the list to its
  frame-smoothing runner (`0xc93990`; `0xc92050`): every thread claims one item at a time from one shared counter, in the
  list's order. An item claimed late starts late, and the phase waits for it. `tools/ai_item_order.py` proves that the
  dispatcher, the runner and the runner's task body (`0xc953c0`; `0xc93a80`, reached through the job vtable's run thunk)
  read the list only as data[i] for each i below the count, and call only the item's update on it. The index the body
  records before each call is read only by the engine's log-line builder, which prints it as `[i%u]`. After the call the
  AI phase walks its own list, in its own order, for the AIs' commands. So a copy of the list in another order runs
  every item once, on the same object; only the order the threads start them in changes, and that order already varies
  with the threads' timing.

### Built: the costliest first (`ai_item_order`)

Feature `ai_item_order` (second word, bit 8; `src/ai_item_order.hpp`, `tools/ai_item_order.py`,
`tests/ai_item_order_test.cpp`). Off by default until its bench.
- **The hook.** An entry hook on the dispatcher. On the runner's path (the AI debug flag clear, the task threads on,
  one tick per turn), on the main thread, in single-player, with 2 to 512 items and a known day, it hands the engine a
  copy of the list ordered by each item's cost on the same weekday of an earlier week (within 28 days), costliest
  first, equal costs in the engine's order. Anything else keeps the engine's list.
- **The costs.** The country AI update window (the update's hook, `ai_weight_cache.cpp`) times each item, on whichever
  thread runs it; the feature installs the window.
- **The measurement.** One game day in four keeps the engine's order and is timed the same way. Each 30-day line gives,
  for both kinds of day, the dispatch's time, its items' time on every thread, the longest item and how long after the
  dispatch began it started, and names the window's longest items by country and weekday. That line answers which
  country the long item is.
- **Proof.** `tests/ai_item_order_test.cpp` runs the engine's dispatcher at its RVA in a fake image behind the
  production hook, with stand-ins for the runner and the parallel-for that run the engine's claim loop over real
  threads, and model AIs behind the production update window. On both builds: the engine alone on its three paths; 22
  days behind the hook, every item once on its own object, the engine's list never written, the order the stable sort
  of the hook's predictions, the large items of each weekday first from the second week, control days in the engine's
  order; eight threads; eight paths left to the engine; the window and its line. Source mutants: see the commit.
- **Expected.** Ordering saves the long item's start delay: the time the threads spend on the items listed before it.
  With seven workers and a few dozen items that is a few milliseconds on the heavy days, if any. The phase's floor stays
  the long item itself, 60 to 90 ms on two days a week. The bench's control days give the figure; under 0.5 ms a game
  day, the feature is cut.

### Bench O: the order gains nothing

On bench O (1.4.8) the longest item already started 0.03 to 0.10 ms after the dispatch began, on the engine's days and
on the ordered days alike, and the dispatch took the same time on both. `ai_item_order` stays off, cut by its own rule.
The single longest items ran 113 to 189 ms: one country's weekly planning. The phase's floor is that item's own
length, so the next lever is to shorten it from inside (*The megastructure placement search*, below).

### Splitting the long item: not exact on what is known

- **The engine runs one country's AI on one thread.** Every path of the dispatcher calls each item's update once, on
  one thread. The AI object's per-update scratch (`+0x4c0`, `+0x4d8`, cleared by the update), its queued commands
  (`+0x530`), and the AI update caches (one memory per thread and update) all rest on that.
- **Run M shows that a second thread inside one country's update can disagree.** `component_weights` computed one
  country's candidate weights on the pool while that country's update ran on the main thread. On its seventh pass, one
  weight of 10,311 checked differed from the update thread's (*Run M, and the repair*). The cause is not known: the
  caches, or a value the update builds lazily.
- **The largest part runs one ship after another.** Each `BuildStation` call ends by allocating that ship's commands
  (vtables `0x25a46c8`, `0x25b6488`) and queueing them; it writes nothing else outside its frame. Whether the next ship's
  searches read what the AI chose for the earlier ships is not decoded (the searches and their 34 callees).
- **Next step for a split.** The cause of run M's difference first: a capture of the differing weight's block. Then the
  station searches' reads of the AI's own state, ship by ship. Until both are known, a split is not exact.
- **Inside one search instead.** One placement search scores every system the ship reaches with three asks that only
  read; those split exactly, inside the country's own update, while the choice stays serial (*The megastructure
  placement search, decoded*). Its engine check also tells the caches from a second thread, which is run M's question.

## The megastructure placement search, decoded (run N)

One exact piece of the long item, decoded and built: the systems a megastructure placement search scores. Source: run
N's capture (1.4.7, every thread), the instructions of 4.6.1 and 4.6.0. Scripts: `research/private/m123/`
(`subtree.py`, `long_share.py`, `calltree.py`).

**Result.**
- **Where its time goes.** `BuildStation` (`0xccd940`) is 17.9 ms a game day on every thread in run N; 12.8 of it is
  its megastructure part (`0xce72a0`), and 8.3 is the placement search (`0xce7dc0`, the interior minister's
  `FindBestPositionForMegaStructure`). 7.95 of the 8.3 run on the engine's workers, inside the AI dispatcher's items.
  Inside long items (a thread in AI items on two or more consecutive sweeps, 15.2 ms a day) the search is 3.2 ms a
  day, 2.6 of it the per-system scoring.
- **What the search does.** It builds the list of systems the construction ship reaches (`0x60cbd0`, 1.75 ms a day),
  a scope of the ship on its frame, and a counter-based random state seeded from its sixth argument, asks the
  minister's country, and calls the scoring routine (`0xce7950`, 6.6 ms a day) once per listed system, in the list's
  order.
- **What scoring one system does.** Three asks, each stopping the system at the first false:
  - possible, `0xe69f40` (1.85 ms a day): the type's system check (`0x963ea0`, no
    waystations) and its `possible` trigger, evaluated on the system's scope with the country as `from` and the ship
    as `fromfrom`;
  - queue, `0xe66740` (0.66): CanQueue, which reads the type and the country's megastructures and asks CanAfford
    (already cached per search by `mega_afford_cache`);
  - weight, `0xe6afe0` (3.75): the type's `ai_weight` block (type + 0x2520) on the system's scope with the country as
    `from`, through the weight block routine the AI weight cache hooks.
  A zero weight ends the system. A weight of 100.0 or more gets a random part of up to 2% from the shared counter. Then
  the type's placement mode (type + 0x2660) decides: 0 asks the planet search (`0xcf2d80`, 0.3 ms a day) and keeps the
  best total; 1 draws one of the system's own positions; 2 draws a random system of the galaxy. Modes 1 and 2 draw only
  when the system beats the running best, so the counter's sequence depends on the order.
- **What it writes.** The three asks build their scopes on their own stack and, with the script profiler's flag clear
  and no reason text asked, write nothing else; they receive the type, the country, the system and the ship's scope,
  never the counter, the caller's best or the result. Only the choice writes outside the frame: the counter (on the
  search's frame), the caller's best and the search's result. The planet search writes only its out value.
- **So the asks are the parallel part, and the choice stays serial.** The engine already evaluates the same three asks
  concurrently, for different countries, on its workers. Inside one country's AI update the AI only queues its actions,
  so what they read does not change during the search.

### Built: `mega_scores`

Feature `mega_scores` (second word, bit 9; `src/mega_scores.hpp`, `tools/mega_scores.py`, `tests/mega_scores_test.cpp`).
Off by default until its bench.
- **The fork.** A mid-routine run in the search (4.6.1 `0xce7fff`, `mov rcx,[rbp+0x130]`, right after the country is
  known and before the loop) forks one offloaded pass: each listed system's three answers, computed on the worker pool
  in the engine's order of asking (queue only when possible, the weight only when both). Every call of the search
  passes the run, and the tool proves the loop is entered only through it.
- **The serve.** The scoring routine's three direct calls are redirected (`0xce7999`, `0xce79b7`, `0xce79d8`). A call
  takes the pass's answer when its system is the pass's next one and its type, country and ship scope are the pass's;
  anything else ends the pass, and the engine answers. The random part, the planet search and the choice are the
  engine's, on the searching thread, in the list's order.
- **Where it forks.** Only inside a country's AI update (the country-update window, installed with the feature), never
  with the profiler's flag set, and only for 24 systems or more. The search runs on the engine's workers there, so this
  is the first offload forked from inside an engine pass: the pool's threads take the long item's systems while the
  other items finish, and the pool serves one fork at a time. The searching thread waits in the join, so an ask that
  took a lock the searching thread holds for its whole update would stall it. The asks' direct paths take none with
  the profiler off and no reason text asked (only the profiler's scopes and the reason's localisation lock); their
  triggers' virtual calls are the code the engine already runs on its workers for every country at once.
- **The caches.** The pool's threads run outside every AI update, so the AI-update caches (weights, game rules,
  scripted triggers) answer nothing there. The searching thread takes items of the pass too, and runs the serial side
  of checked passes; while it computes, its caches are suspended (`AiCacheSuspend`, `ai_weight_cache.hpp`), so both
  sides evaluate the same way. The engine's own calls keep their caches.
- **The checks.** The framework checks the first 64 passes both ways, then one in 64. Engine-checked passes (the first
  256, then one in 32) serve nothing: each engine answer is compared with the pass's. A difference ends the feature for
  the session, with a line naming the type, the system, the ask, the engine's answer, the workers' answer and the
  engine's answer again with the caches suspended. The 30-day line gives the searches, the passes, the systems scored on
  the workers, the searching threads' time in the passes a game day, what was served and checked, and the mismatches
  by ask. The workers share the ship's scope object; its 0x170 bytes are
  compared after every pass, and a change ends the feature.
- **Run M's question.** That line settles it for this search. If the engine's answer differs from the workers' but its
  answer with the caches suspended equals them, the AI-update caches answered differently from a fresh evaluation. If
  all three differ, a value changed during the update. If the engine's two answers agree and the workers' differs, the
  difference is the second thread's.
- **Proof.** `tests/mega_scores_test.cpp` runs the engine's search and scoring routine at their RVAs in a fake image over
  a model galaxy, in all four placement modes, with the engine alone and behind the run and the three calls. Every search
  must match on both builds:
  - serving every pass (also with the lean passes), and every pass engine-checked with the framework's both-ways check;
  - a list reordered inside the loop by the serial side, a system listed twice, and a list below the minimum that keeps
    the last search's first systems while their answers change;
  - outside an AI update and with the profiler on (the engine's alone);
  - eight threads searching at once, each inside its own update;
  - under sabotage (the planet search flips a later system's answer: the check ends the feature) and an ask that writes
    the ship's scope (the compare ends it).
  The test also requires that no ask of a served search is made where the AI caches answer.
- **Expected.** The parallel part is 2.6 ms a game day of the long items' thread time (6.3 of 6.6 ms a day over every
  item). With the pool's threads free while the long item runs last, the long item shortens by up to about 2 ms a game
  day. The main thread waits for that item, so it gains as much, plus about 0.4 ms of searches it runs itself. Under
  0.5 ms a game day on the bench, the feature is cut.
- **Not built.** The reachable-systems list (`0x60cbd0`, 1.75 ms a day) stays serial; so do CanQueue's calls outside
  the search (`0xce72a0` asks it per type before searching, 2.9 ms a day) and the rest of `BuildStation` (`0xccc9a0`,
  4.9 ms a day).

## The modifier flush's task graph, decoded (run M)

Row 4 of *What is left in 1.4.6, ranked*. Source: run M's capture and `pass_grain`'s lines; scripts
`research/private/m122/` (`subtree.py`, `flush_jobs.py`).
- **The graph.** The flush (`0x33c5a0`, `modifiers/flush`) runs the modifier manager's persistent task graph
  (`[manager + 0x28]`) through the engine's generic graph executor. `0x1d07dd0` sets it up and `0x1d08f10` starts it.
  The frame-smoothing loop `0x34e220` then runs ready nodes itself (`0x1d08510`) and waits for the nodes a worker holds
  (`0x1d08480`, then the task wait `0x171bc0`), drawing a frame every tenth round.
- **Its nodes.** Under the node runner `0x1d083d0` inside that loop: `0x358d10` (→ `0x358320`, 2.9 ms a day on the main
  thread), `0x358df0` (→ `0x358620`, 0.4) and our own merge task (`map_end_guard`, 0.1). `0x358320` and `0x358620` are
  frame-smoothing parallel passes themselves.
- **The wait.** The main thread waits 7.2 ms a day there in the capture: 5.7 in the task wait, 1.5 running a node no
  worker took. `pass_grain`'s lines give 3.2 to 15 ms a day per 30-day window.
- **So the long job is a node that is itself a parallel pass.** The main thread waits for the node a worker runs, while
  that node's items are spread over the workers. Which node the main thread takes decides only whether the other node
  gets the main thread as one more of its threads. Ordering the two or three nodes saves at most that share, under
  0.5 ms a game day: not a feature. The nodes' own tails are `pass_grain`'s (`0x358320`: 1.53 ms a day with the
  engine's chunks, 0.27 with finer ones, in run M's third window).
- **What would pay instead.** The main thread taking part in the held node's own pass while it waits. Not built: the
  task wait serves every pass, and the held task does not expose the item list of the pass it runs.

## The rest of the micro update, decoded

What the micro update does on the main thread besides strike craft, what each part writes, and which shape fits it.
Source: the same captures (runs A and B, BENCH_2368, 4.6.1) and the instructions of `0x2eea90`. Each sample is placed
by the address in the micro update's own frame, so every serial sample lands in exactly one part. Figures are main-thread
time per game day, serial only.

**Result.** Without strike craft and without the frames drawn inside the tick, the micro update holds **55 ms a day of
serial work in run B (46 in A)**. One part, the per-ship loop, is 14 ms of work that writes only each ship's own fields:
it is the first offload. Three more parts fit the framework with a merge. One part, order execution and combat
set-up, stays serial until the checking mode has run on a live battle. Together the four offloads free **about 18 to 22 ms
a day** in run B.

**One correction to the measurement above.** The per-ship pass `0x2ee790` (`UpdateShipParallel`) runs its body
through a second engine parallel-for, `0x3519d0`: it dispatches through `0x35b740`, and the main thread runs its own
share through `0x39cfc1` → `0x2ee140`. That parallel-for is not one of the three markers. With it counted, the parallel
share is 45.8% in A and 41.6% in B, all of the difference inside the micro update. The ship update's serial random
draws (`0x1c358b0`, one value per ship) are 0.03% of the main thread, about 0.1 ms a day: they are not a blocker.

### How one micro update runs

`0x2eea90` runs 20 times a game day. In order:

1. **Fleet list.** It copies the fleet ids into a static list (`0x2a28828`) and runs `0x3476f0` over it, partly in
   an engine parallel pass (not decoded). Then it empties the list `0x2a28810`.
2. **Loop 1, per fleet: engagements.** For a live fleet with flag bit 21 of `+0x1268` clear, `0xe905c0` updates the
   fleet's combat part (`fleet+0x798`) and may add fleets to `0x2a28810`.
3. **Loop 2, per fleet listed in `0x2a28810`.** Under that fleet's lock (`+0x10a8`), it applies a waiting result
   through two virtual calls.
4. **The per-fleet context map** (`0x3738e90`, entries of `0xc0` bytes) is cleared and sized for the fleet count.
5. **Loop 3, per fleet: micro step.** For a fleet in combat it builds a combat context (`0xbb01b0`, with
   `[fleet+0x810]`); for any other fleet the context is empty. Then the per-fleet micro step `0xd774e0`, then the
   context goes into the map, keyed by fleet id (`0x363850`).
6. **The alive-ship list** (`0x2a287f8`): every ship of the game state that is alive.
7. **Three engine steps:** fleet movement `0xf4ea20`, auras `0xeac510`, and the per-ship pass `0x2ee790`.
8. **Loop 4, per ship:** the per-ship step `0xdb5700`, then the ship's counter `+0xb1c` goes down by one and bit 2 of
   `+0x510` is cleared. Every 1,000 ships, a frame may be drawn (`0x2e76d0`, `0x2e7760`).
9. **Loop 5, per fleet:** the fleet's context is looked up (`0x3516c0`) and copied out of the map, then strike craft
   (`0x91d070` on `fleet+0x930`) and `0x8e7e20` (on `fleet+0x910`) run with it.

### Where the time goes

| Part | Run B, ms a day | Run A, ms a day | What it is |
|---|---:|---:|---|
| Loop 4: per-ship step | 15.5 | 14.6 | In B: 1.4 ships in combat, 14.1 every ship (the loop's fleet lookup 6.2, the walk of the ship's groups 5.7, the hangar update 2.2) |
| Loop 3: micro step and combat context | 13.2 | 9.4 | In B: the micro step 6.2 (fleet combat `0xe8e080` 2.8, the fleet's front order 2.8), the combat context 3.4, fleet reads and the map insert 3.6 |
| Fleet movement, serial part | 10.4 | 6.7 | The per-fleet apply `0xf51000` 7.2 (its state step `0xf4f790` 2.9, its fleet check `0xd90aa0` 1.6); the passes around it (`0xf57b90` over fleets, `0xf57dd0` and `0xf58010` over ships) 2.8 |
| Auras, serial part | 4.7 | 4.5 | The per-fleet apply `0xd9f450` 3.0; the dispatcher's own loop 1.7 |
| Loop 1: engagements | 3.9 | 2.7 | `0xe905c0` 2.2; reading each fleet 1.7 |
| Loop 5: context lookup and copy | 2.4 | 4.8 | The map lookup `0x3516c0` and seven vector copies per fleet |
| The alive-ship list | 2.0 | 1.2 | Reading each ship's table entry and type |
| Fleet list and `0x3476f0` | 1.2 | 0.9 | Plus 0.9% of the main thread in its parallel pass |
| Context map clear | 0.6 | 0.7 | |
| `0x8e7e20` and freeing the context | 0.4 | 0.7 | |
| Per-ship pass, serial part | 0.3 | 0.2 | The random draws are about 0.1 of it |
| **The rest of the micro update** | **54.6** | **46.4** | |
| Strike craft (the pilot) | 99.5 | 93.7 | |
| Frames drawn inside the tick | 19.5 | 63.4 | Render, not fleets: the GUI and render row |

Limit: one 120 s capture per run, about 3,800 main-thread samples, so 0.1% is about four samples. A part under 1 ms
a day is a rough figure. Run A spent less in fleet movement and more in loop 5 than B; the two runs' galaxies had
drifted apart by the capture.

### The micro update on run M (1.4.6)

Run M (the canon bench year with 1.4.6, `research/private/bench/RUNS.md`), placed by the same rule: 2,522 samples of
the main thread, 0.133 ms a game day each. The micro update is 126.4 ms a day, against 203 in run G.

| Part | Run M, ms a day |
|---|---:|
| Strike craft | 56.1 |
| Fleet movement | 13.9 |
| The micro update's own instructions | 10.4 |
| Loop 3: combat context | 8.4 |
| Frames drawn inside the tick | 8.3 |
| Loop 3: micro step | 6.3 |
| Auras | 6.3 |
| Loop 4: per-ship step | 5.5 |
| Loop 1: engagements | 2.4 |
| Per-ship pass | 2.4 |
| Fleet list | 1.7 |
| The rest, each part under 1.5 | 4.7 |

- **Strike craft** is the engine's parallel pass over the craft, 52.5 ms: the main thread runs its own share of the
  craft for 28.0 and waits in the job wait (`0x171bc0`, through this extension's wait hook) for 24.5. The manager's own
  instructions are 2.1 and the serial loop's per-craft update 1.5, since most craft skip it.
- **The job wait** is 49.9 ms a day as a leaf anywhere on the main thread: the pass's tails are still the largest
  single cost of the micro update. Half of that wait is the strike craft pass's.
- **Inside the per-craft body,** two loops that wrap an angle are about a third of the workers' work in the pass; they
  are the next piece (*The per-craft body's angle wrap*, above). The engine's sine series, which the body calls twice
  per craft, is as large again (*The engine's fixed-point sine*, above).

### The micro update on run O (1.4.8)

Run O (the canon bench year with 1.4.8, the angle wrap on): 2,437 samples of the main thread, 0.122 ms a game day each.
The clock's tick/micro is 141.9 ms (154.1 in run N); sampled, the micro update is 115.8 ms (126.4 in run M).

| Part | Run O | Run M |
|---|---:|---:|
| Strike craft | 54.2 | 56.1 |
| Fleet movement | 13.8 | 13.9 |
| The micro update's own instructions | 7.1 | 10.4 |
| Frames drawn inside the tick | 6.7 | 8.3 |
| Loop 3: combat context | 6.6 | 8.4 |
| Auras | 6.0 | 6.3 |
| Loop 3: micro step | 5.6 | 6.3 |
| Loop 1: engagements | 3.7 | 2.4 |
| Loop 5: context lookup | 3.2 | 1.2 |
| Per-ship pass | 2.6 | 2.4 |

- **Strike craft:** the pass is 45.9, the main thread running its share for 30.2 and waiting 15.7 (24.5 in run M): the
  angle wrap mostly shortened the wait.
- **The pass's work on the worker threads** (1,303 samples under its per-item callback): the sine series and its
  wrappers 17% (`fixed_sine`); the inlined modifier lookup in the modifier sum about 13% (`inline_id_scan`); a cluster
  of target and engagement routines around `0xbb26d0` about 15%, not decoded yet; the callback's id-to-object lookups
  9%, cache misses; the fixed-point atan2 (`0x1d06cc8`) and `0xf95310` about 5%. Not worth an exact rewrite: the body's
  two divisions by a divisor known only at run time (2.3%) and the vector divided by a scalar (`0x3e16b0`, 3%).

### Each part: what it writes, and its shape

**1. Loop 4, the path every ship takes (14 ms a day). Shape: parallel items with a merge. First to build.**
- **What it is.** `0xdb5700` walks the ship's component groups (`[ship+0xa70]`, count `+0xa7c`). Each group holds
  weapons (`+0x58`) and hangars (`+0x70`). For every hangar it calls `0x72e280`, the hangar update.
- **The hangar update.** It scans the ship's modifier list for modifier `0x1bf`, which scales the refill rate, and
  `0xbbdf40` scans it again for `0x1c1`, which scales the capacity. Both are linear scans through the getter at vtable `+0x90` of `ship+0x40`.
  It then refills the hangar's craft stock (`+0x20`) up to its capacity and its launch progress (`+0x28`), in fixed
  point.
- **It writes, on a ship whose fleet is not in combat:** the hangar's `+0x20` and `+0x28`, and in the micro update's
  loop the ship's `+0xb1c` and bit 2 of `+0x510`. Nothing outside the ship. No random draw.
- **It reads:** the ship's fleet (`[ship+0xa58]` through the fleet table), the fleet's combat state (`[fleet+0x810]`
  `+0x32c` and `[fleet+0x7b4]`), the ship's modifiers, the hangar's component type (`+0x1170`, `+0x1178`,
  `+0x1180`), one define (`0x3389780`) and one game rule (bit 5 of `[0x2a35d20]+0x133f8`).
- **What stays serial:** ships whose fleet is in combat, 1.4 ms in B. Their weapons fire (`0x72a740` writes the
  target) and their hangars launch craft (`0x91d430` creates an object in the fleet's strike craft manager).
- **The split.** Ships out of combat run on the workers; ships in combat run after, on the main thread, in the
  engine's order. The frames every 1,000 ships stay on the main thread.
- **What must be proven, in the checking mode.** No in-combat ship's work changes what an out-of-combat ship reads:
  its fleet's combat state and its modifiers.
- **What the modifier getter needs.** It is evidence, not proof: the engine calls it on its own workers in the strike
  craft parallel body (`0x91b662..0x91b6aa`), but its virtual targets are not resolved. So the offload ships
  evidence-gated, with an engine-side comparison of every hangar's two fields on checked passes.
- **The container rule.** The workers read the ship table and the ship objects only while the main thread is blocked
  in the join, and no ship is created or removed between the list and the join.
- **Gain.** The work is mostly cache misses along ship, group and hangar. It spreads well over threads: about 10 of the
  14 ms on four threads.

**2. Fleet movement's per-fleet apply (7.2 ms, plus 2.8 in the passes around it). Shape: parallel items with a merge.**
- The engine already computes each fleet's movement in a parallel pass (`0xf5ab30`). It then applies each result on
  the main thread, fleet by fleet, through `0xf51000`.
- The apply writes the fleet's movement record: its state step `0xf4f790` (the state is at `+0x180`), and a reset of
  the record at `+0x188` every time.
- A fleet that arrives, or is missing in action, goes through `0xf59920`, `0xe340c0` or `0xd910d0`. That changes
  which system holds the fleet, and it can start events, so it stays serial, in the engine's order.
- The split: the checks and the state step for fleets that stay where they are run on the workers; arrivals run
  after, serially.
- Before building: decode `0xf4f790` (with its part `0xf50a20`) and `0xd90aa0` for their writes.
- Gain: 4 to 6 ms.

**3. The aura apply (3.0 ms). Shape: parallel items, per fleet.**
- `0xd9f450` hashes the fleet's aura lists and stores the hashes (`+0x1318` to `+0x1330`).
- Only when a hash changed does it go through the fleet's own ships (`+0x320`, count `+0x32c`) and update their aura
  modifiers.
- To prove: that update stays inside the fleet's ships and does not reach the owner country.
- Gain: 2 to 3 ms.

**4. Loop 1, engagements (3.9 ms). Shape: parallel items with a merge.**
- `0xe905c0` returns at once for a fleet in states 0, 1, 4 or 5 (`[fleet+0x690]`).
- Otherwise it reads the fleets in its engaged list (`+0x160`), their owners and the owners' relations (`0x7bdf20`,
  `0xb62850`). It updates the fleet's own combat part and appends to `0x2a28810`, the list loop 2 works through
  (`0xe91720`).
- The merge: each fleet's appends are recorded on the worker and joined in fleet order.
- Before building: decode `0xe8da70`, `0xe96690`, `0xe91720` and `0xe92c00` for their writes.
- Gain: 2 to 3 ms.

**5. Loop 3, order execution and combat set-up (13.2 ms): stays serial for now.**
- The micro step runs the fleet's front order (`[fleet+0x1218][0]`, virtual `+0x38` once and `+0x40` every call).
  That is every order type of the game: it moves, merges, builds and colonises. A finished order is removed and
  destroyed (`0xd95520`).
- The combat context `0xbb01b0` saves and restores process-wide state around its body (`research/Combat Threads.md`).
- Both need the checking mode on a live battle, and a census of the order types seen in a game, before any split.
- **A work cut fits here instead of an offload.** Each sub-tick, the context goes into a hash map in loop 3 and is
  copied back out in loop 5 (seven vectors per fleet), then freed. A move in place of the copy saves most of loop 5's
  2.4 ms.

**6. Smaller parts.**
- The alive-ship list (2.0 ms) can be built by the same worker pass as part 1.
- The fleet list (1.2 ms) and the map clear (0.6 ms) would free under 1 ms each, and are left.
- The per-ship pass's random draws (0.1 ms) need nothing.

### The order of the offloads

| # | Part | Frees, ms a day (run B) | Exact | First proof |
|---|---|---:|---|---|
| 1 | Loop 4, ships out of combat | about 10 | yes, if the checking mode shows no in-combat ship changes what they read | engine-side comparison of every hangar's two fields; evidence-gated |
| 2 | Fleet movement's apply, fleets that stay | 4 to 6 | yes, arrivals serial | decode `0xf4f790` and `0xd90aa0` |
| 3 | The aura apply | 2 to 3 | yes, if the ship modifier update stays in the fleet | decode the ship modifier update |
| 4 | Loop 1, engagements | 2 to 3 | yes, appends merged in fleet order | decode its four callees |
| — | Loop 3, orders and combat set-up | 0 for now | not provable statically | checking mode on a live battle, order census |

### Built on the framework

Both offloads below ship off by default and evidence-gated, until a bench shows their checks clean and their gain.
Each has its own feature bit, its discovery tool (both builds), and a standalone test that runs the engine's extracted
routines over a model world, alone and behind the hooks. Each has engine-checked passes: the first 64, then one in 64,
on which nothing is skipped and the main thread compares the workers' entry again at the call.

**`ship_step_skip` (bit 52): part 1, narrowed to what is provably a no-op.**
- For a ship out of combat whose groups hold no hangar, the per-ship step changes nothing.
  `tools/ship_step_skip.py` proves it on the step's instructions: with the combat byte clear, every instruction the
  step can reach writes only its own stack, and its one call, the hangar update, sits inside the loop over a group's
  hangars.
- The workers walk every ship before the loop: its fleet, the fleet's combat part, every group's hangar count. They
  also load the lines the loop reads next.
- The loop skips the step call for those ships. The fleet's combat state is read again at the call, so a fleet that
  enters combat inside the loop keeps its ships' steps.
- Ships with hangars keep the engine's step. It writes only the hangar's two fields out of combat, so they are the
  next step if the activity line shows them large.
- Expected: most of the step's walk for the ships it skips, up to about 6 of the loop's 14 ms in run B.

**`aura_apply_skip` (bit 53): part 3, reordered ahead of part 2.**
- Part 3's no-op is cleaner to prove than part 2's.
- For a fleet whose slot matches what it holds (three counts, three hashes and the last value), the apply stores the
  same values and returns. `tools/aura_apply_skip.py` proves it on the instructions: on that path the apply writes
  only its own stack and the fleet's six count and hash fields, and calls only the hash. The hash and its inner
  routine write only their stack and two addresses on it.
- So the workers run the engine's own hash, compare every fleet before the loop, and the loop skips the apply for the
  fleets that match.
- Expected: most of the apply's 3 ms in run B.

### Part 2, decoded further: fleet movement's apply is smaller than ranked

- Of the per-fleet apply's 7.2 ms in run B, 2.8 ms is one call: the state step's `0x964d50` runs the "ship enters a
  system" routine `0x970720` (`galactic_object.cpp`) for each ship of the fleet.
- That routine fires the `on_entering_system_first_time` on-action, so it stays serial.
- In run B, 2.4 of those 2.8 ms are our own extension inside `VirtualQuery` (see below), not the engine.
- The rest is the fleet check `0xd90aa0` (read-only: flags, combat counts, a virtual of the owner country; 1.6 ms of
  cache misses), the reset of the movement record at `+0x188` on every fleet every sub-tick, and the passes around it.
- Revised estimate: 2 to 3 ms, by the same pattern as the two built (walk on the workers, skip a proven no-op), once
  the record reset is shown to store what the record holds.

### A cost of our own: `VirtualQuery` on the main thread

- In run B the extension spends about 9.5 ms a game day of main-thread time inside `VirtualQuery` (`ntdll`
  `ZwQueryVirtualMemory`). Run A, in profile-only mode, spends none.
- Where: 4.7 ms under the AI dispatcher, 3.2 ms under the on-action path (2.4 of it inside the micro update's "ship
  enters a system"), and the rest under three daily routines.
- The likely owner was the script watch's readable check before it read a marked object's name. Run F, with
  `script_watch` off, put the whole watch at about 2 ms a day. The check is gone: the watch copies each name with
  `ReadProcessMemory` (`src/script_watch.cpp`, `copy_out`), one system call where the check made one, because a
  check followed by a plain read could fault when another thread freed the object in between.

### Part 4, decoded further: the engagement loop mostly decides there is nothing to do

- `0xe905c0` reads the fleet's state (`[fleet+0x690]`) first, and for states 0, 1, 4 and 5 returns at once, having
  written only its own stack.
- In run B, about 1.2 ms of its 2.2 ms is that first load and the early return (cache misses). About 1.0 ms is the
  fleets that go on (`0xd6fad0` and the engagement list), and the loop's own fleet reads are 1.7 ms.
- The same pattern as the two built (decide on the workers, skip the call) frees about 1 to 2 ms.
- The fleets that go on stay serial until the writes of `0xe8da70`, `0xe96690`, `0xe91720` and `0xe92c00` are decoded.

### Item 4, decoded: fleet movement's serial part and the micro step (run I)

What ranked item 4 holds on the main thread in run I (1.4.4, every offload on), where each routine first reaches
another fleet, and what was built. Source: run I's `sample.jsonl` (the main thread; every caller of the job runner
counted as a pass), the instructions on 4.6.1, and the canon save's fleets from its `gamestate`. Scripts in
`research/private/c152/`.

**Result.** The two routines hold 10.6 ms a day of serial main-thread time (11.7 in run J, 1.4.5: 5.1 and 6.6), and
neither can hand its fleets to the worker pool and stay exact. What the main thread mostly does in them is wait for
memory, so `fleet_prefetch` takes the wait away instead: each loop's call goes through a relay that asks for the
lines the engine reads a few fleets later.

| Part | ms a day (run I) | What it is |
|---|---:|---|
| Movement apply loop, `0xf51000` per fleet | 5.0 | The fleet check `0xd90aa0` 2.2 (1.85 of it the stall on the fleet's flags line), the reset of the record's arrival entry 1.5, the record's own load 0.5, the moving fleets' state step 0.8 |
| Micro step `0xd774e0` | 5.6 | The fleet's combat part `0xe8e080` and its tail call 5.0: for a fleet in combat, its ships' positions against the engaged fleets and modifier lookups; the rest under 0.3 each |
| Loop 3's own reads (`0x2eea90`) | about 1.9 | Each fleet's slot, id, combat part and flags, before the micro step |

**Where each first reaches another fleet.**
- **The movement apply.** Its short path (the check, then the reset of the record's arrival entry at `+0x188`)
  touches only the fleet's record, and 2,546 of the save's 2,634 fleets take it (`move_idle`); 88 move. A moving
  fleet's state step `0xf4f790` reaches `0x964d50` and "ship enters a system" `0x970720` on arrival, which fires
  `on_entering_system_first_time`; the arrival `0xf59920`, the next leg `0xe340c0` and the missing-in-action path
  `0xd910d0` write the fleet's place and orders. An on-action's script can change any later fleet of the same loop,
  so a decision a worker took before the loop can be stale at its call. Serving decisions only until the first
  moving fleet saves nothing: the first of the 88 is the seventh fleet.
- **The micro step.** For a fleet in combat, `0xe8e080` first removes the engagements that ended (`0xe8da70`,
  `0xe96690`), then moves its ships against the engaged fleets' positions, which those fleets' own steps change
  later in the same loop. The order update (the front order's virtual `+0x40`) is every order type. Item 5 of
  *The order of the offloads* above stands: not provable statically.

**Built: `fleet_prefetch` (second word, bit 57; `src/fleet_prefetch.hpp`).**
- The movement loop's call of the apply (4.6.1 `0xf4ec18`) and loop 3's call of the micro step (`0x2ef078`) are
  redirected to a relay (`src/fleet_prefetch_relay.S`). The relay saves rcx, rdx, r8, r9 and xmm0 to xmm3, asks for
  lines, restores them and jumps to the engine's routine, which starts with the loop's registers, stack and return
  address.
- What it asks for: in the movement loop, the record twice the distance (4) ahead, and the flags, ship counts, kind
  and owner of the fleet of the record at the distance; in loop 3, the fleet at the distance (from the loop's id
  list and the fleet table): its id, ship count, combat part, orders and flags.
- A prefetch changes no memory and never faults. The relay's own loads are the loop's array or list, the table's
  slot and a record's fleet pointer, which the engine reads a few fleets later.
- `tools/fleet_prefetch.py` proves on both builds the routines' shapes, the instructions the relays rely on, and that
  nothing in either loop body writes the index, count or frame register. `tests/fleet_prefetch_test.cpp` runs both
  real loops in a fake image, alone and through the relays: the same calls with the same registers, xmm0, return
  address and stack, exactly the named lines asked for, and nothing read past the arrays.
- Expected: most of the stalls, about 3 ms a day in the movement loop and 1 to 1.5 in loop 3. Off by default until
  its bench, which reads the clock's `tick/micro` and the activity line (fleets read ahead).

### Item 7, decoded (run I): the per-ship step's hangars, and `hangar_refill`

What is left of ranked item 7 with `ship_step_skip` and `aura_apply_skip` on (runs I, K and L, the micro update split by
its call sites, every caller of the job runner a parallel marker; scripts in `research/private/c154/` and `c155/`).

| Piece (serial, ms a game day) | I | K | L | What it is |
|---|---:|---:|---:|---|
| The per-ship step `0xdb5700` | 4.5 | 4.2 | 5.2 | The ships `ship_step_skip` leaves to the engine: in combat, or with hangars |
| of which the hangar update `0x72e280` | 2.2 | 2.6 | 3.3 | The ship's modifier list read twice (rate `0x1bf`; capacity `0x1c1`, `0x1c0` in `0xbbdf40`), each a cache miss |
| of which the weapons in combat (`0x72a740`) | 0.7 | 0.6 | 0.1 | The ranked list's "target check" `0xdb578c` is this chunk of the step: it writes targets |
| The aura dispatcher `0xeac510` | 2.9 | 3.4 | 2.3 | Its list of valid fleets, a clear (`0xeadf90`, 0.4 to 1.2), `aura_apply_skip`'s own per-fleet serve (about 1 in K), the applies of changed fleets |

**The hangar update** (4.6.1 `0x72e280`, 4.6.0 `0x72cce0`). The step calls it for every hangar of every group with its
context: the ship, its fleet and the combat byte. It finds the hangar's ship in the ship table, reads the ship's
modifier list, scales the hangar type's refill rate, and only in combat launches a craft. Then it asks the capacity
(`0xbbdf40`, 4.6.0 `0xbbc600`) and stores the hangar's stock, at most the capacity, and its launch progress, at most the
type's maximum. With the combat byte clear it writes nothing but those two fields: so for a ship out of combat the
whole step is two stores per hangar, from values that depend only on the hangar, its type, the ship's modifiers and
the game rules (`tools/hangar_refill.py` proves it on both builds).

**Built: `hangar_refill`** (second word, bit 60, on `ship_step_skip`; `src/ship_step_skip.*`, `tools/hangar_refill.py`,
`tests/hangar_refill_test.cpp`). Off until its bench.
- No run of its own. After the ship walk, in the same prepare run, a second offloaded pass takes every ship the walk
  found out of combat with at most eight hangars, and runs the engine's own update on a copy of each hangar (its first
  0x30 bytes, all the update reads) with the step's context and the combat byte clear. Each copy holds the two values
  the update would store.
- At the step call, a ship whose fleet is still out of combat takes its hangars' two values and skips the step. A fleet
  that entered combat inside the loop keeps the engine's step.
- Engine-checked refill passes (the first 64, then one in 64) and every engine-checked walk let the step run, and at
  the next ship the main thread compares every hangar's two fields with the pass's values. A difference ends the
  refill for the session, with a log line; the skip goes on. The refill has its own offload site, so the framework
  checks and steps it aside on its own.
- **Proof.** `tests/hangar_refill_test.cpp` runs the engine's micro update loop, step, hangar update and capacity in a
  fake image over a model world (3,000 ships, carriers with one to nine hangars, empty to over-full hangars, negative
  and clamped rates, stale ship ids, both settings of the game rules, launches in combat). Every pass equals the
  engine's in these cases: refilling; refill passes engine-checked; walks engine-checked; the refill disarmed. A
  launch that changes a later carrier's refill rate is caught and ends the refill; left unchecked, it changes the
  passes. Twelve source mutants are caught.
- **Gain.** For its bench: most of the update's 2.2 to 3.3 ms a game day, less the stores and the second fork.

**The aura dispatcher.** Nothing in it is worth moving beyond the skip `aura_apply_skip` already makes: its list of
valid fleets and its clear are under 2 ms together, and the applies of changed fleets write ship modifiers. The skip's
own per-fleet serve costs about 1 ms a day in run K; as with the strike craft loop (`strike_craft_skip`), skipping
the whole loop when every fleet matches would remove it.

### The fleet loops in 1.4.6 (run M), and `micro_prefetch`

What the micro update's own loops still cost the main thread in run M (1.4.6: `ship_step_skip`, `aura_apply_skip`,
`fleet_prefetch` and `strike_craft_skip` on). Each main-thread sample with the micro update on its stack goes to one part
by the address in the micro update's frame (`research/private/c156/micro_full.py`, every caller of the job runner a
parallel marker). "Ours" is time whose innermost frame is this extension's; "passes" is the main thread inside an engine
pass, its own share and its wait; "nested" is a nested clock phase, here frames drawn inside the tick. Milliseconds of
the main thread per game day; one sample is about 0.13, so a part under 1 ms is a rough figure.

| Part | Engine, serial | Ours | Passes | Nested | Run I, engine serial |
|---|---:|---:|---:|---:|---:|
| Fleet list and `0x3476f0` | 0 | 0 | 1.8 | 0 | 0 |
| Loop 1: engagements | 4.3 | 0 | 0 | 0 | 2.8 |
| Loop 2: waiting results | 0.4 | 0 | 0 | 0 | 0.5 |
| Loop 3: combat context and micro step | 6.8 | 2.8 | 5.1 | 0 | 7.8 |
| Loop 3: map insert and frees | 0 | 0.8 | 0 | 0.5 | 0.1 |
| The alive-ship list | 2.3 | 0 | 0 | 0 | 2.2 |
| Fleet movement `0xf4ea20` | 1.6 | 1.0 | 10.5 | 0.5 | 4.8 |
| Auras `0xeac510` | 2.6 | 0.9 | 2.7 | 0 | 2.0 |
| The per-ship pass `0x2ee790` | 0.4 | 0 | 0.6 | 1.5 | 0.1 |
| Loop 4: per ship | 11.2 | 0.1 | 0 | 0.9 | 9.5 |
| Loop 5: context lookup and copies | 2.2 | 0.3 | 0 | 0 | 1.7 |
| Loop 5: strike craft `0x91d070` | 3.6 | 0.1 | 54.5 | 0 | 28.8 |
| Loop 5: `0x8e7e20` and frees | 0.8 | 0 | 0 | 0 | 0.5 |
| Frames drawn after loop 5 | 0 | 0 | 0 | 7.1 | 0 |
| **The micro update in the capture** | **36.1** | **6.1** | **75.1** | **10.6** | |

The capture's micro update is 127.8 ms a day against the clock's 154.1 for the year: the capture is 120 s of it.

**Where the serial time of the fleet loops goes.**
- **Loop 4, 11.2:** the step 5.1 (its hangar update 2.6, which `hangar_refill` takes), and the loop's own reads 5.9:
  the ship's fleet id (`+0xa58`, 3.0), the fleet's id compare (1.0), the ship's alive question (`0xdc2550`, the line at
  `+0xb00`, 1.2) and the ship's kind line (0.5). `ship_step_skip`'s walk touches those lines on the workers, but the
  main thread still waits for them.
- **Loop 1, 4.3 (2.3 to 3.0 in runs I, K, L):** its own reads of each fleet's flags, ship counts and reinforcement
  counts (2.0) and the engagement update's first load and early return for a fleet that is not engaged (1.2).
- **The alive-ship list, 2.3:** one line per ship, its id and kind.
- **`fleet_prefetch`'s own cost, 2.1:** the step relay 1.2 and the apply relay 0.9, each waiting on a load it makes
  itself (the table slot; the record's fleet). It still pays: the movement apply fell from 4.8 to 6.1 (I, K, L) to 1.6,
  and loop 3's engine time from 7.8 to 9.4 to 6.8.
- **Fleet movement's 10.5 in passes:** the engine's movement passes, 5.1 of it the main thread in the task wait
  (`pass_grain`'s subject).

**What is exact to move: nothing of these three loops.** Loop 1's engagement update changes the engaged fleets and the
list loop 2 works through. In loop 4 the ships in combat fire and launch craft in the engine's order, and every ship's
timer and flag are written inside the loop, between the frames it draws every 1,000 ships. The alive list is a push in
the order of the ids. What the main thread waits for in all three is memory.

**Built: `micro_prefetch`** (second word, bit 62; `src/micro_prefetch.*`, `src/ship_step_skip.*`). Off by default and
evidence-gated until its bench.
- The engagement loop's call of the engagement update (4.6.1 `0x2eed54`) and the alive list's call of its push
  (`0x2ef3ef`) go through relays (`src/micro_prefetch_relay.S`) that keep rcx, rdx, r8, r9 and xmm0 to xmm3 and jump to
  the engine's routine with its own stack and return address, as `fleet_prefetch`'s do.
- Each relay asks in two stages and never waits itself: the table slot of the item twice the distance ahead (its
  address needs no load), then the object of the item the distance ahead, read from the slot it asked for a distance
  earlier. For a fleet: the lines run M's samples wait on, its ship counts, combat state (`+0x690`), combat part and
  reinforcement counts (its kind, id and flags lines are hot from the fleet list's pass). For a ship: its id and kind.
- In loop 4, `ship_step_skip`'s serve run asks for the lines of every ship up to eight ahead and of its fleet, from
  the walk's entries (which now keep the fleet): the ship's kind, flags, fleet id and timer lines, and the fleet's
  kind and id line unless the ship before named the same fleet. Each ship once a pass. The serve run's own reads of
  the fleet wait about 0.1 ms a day, so they are not asked for: in run M `fleet_prefetch`'s relays wait at their own
  prefetch instructions, so every line asked for takes a fill buffer the loop's own misses need.
- `tools/micro_prefetch.py` proves on both builds the micro update's shape, the instructions the relays rely on, and
  that nothing in either loop body writes the index and count (cursor and end) registers. `tests/micro_prefetch_test.cpp`
  runs both real loops in a fake image, alone and through the relays: the same calls, registers, return address, stack
  and pushed ships, exactly the named lines asked for, nothing read past the lists (each ends at a guard page).
  `tests/hangar_refill_test.cpp` runs the real ship loop behind the skip with the read-ahead armed: the passes are the
  engine's, and each pass asks for exactly the ships after the first served, in order. 19 source mutants are caught.
- Expected: most of the three loops' stalls, about 2 of loop 1's, 1.5 of the alive list's and 3 to 4 of loop 4's:
  6 to 7 ms a game day, for its bench (the clock's `tick/micro` and the activity line).

### Row 6, built: the combat map without probe or copy (`combat_map_lean`)

Feature `combat_map_lean` (second word, bit 40; `src/combat_map_lean.*`, `src/combat_skip_empty.*`,
`tools/combat_map_lean.py`, `tests/combat_map_lean_test.cpp`). Off by default until its bench; needs
`combat_skip_empty`.
- **What it costs in run M.** The fifth loop of the micro update looks every fleet up in the map of combat
  participants. With `combat_skip_empty` only fleets in combat have an entry, so most lookups miss: their probe waits
  on the slot's first byte (1.3 ms a game day; run M's samples sit after that load). A fleet found is copied out (seven
  arrays allocated and filled) and freed after its missile update: 0.7 ms, and 0.25 for the frees.
  `combat_skip_empty`'s own hook costs 0.7 more (a locked counter, the thread id from the system, a search of the ids
  it passed).
- **The record.** The hook's lean path keeps the fleet indices it hands to the engine's insert since it last saw the
  map empty, one bit each. Every key enters the map through that insert (the discovery tool proves the insert's
  callers, the third loop and its own rehash, and that every instruction naming the map lies in the micro update, the
  per-ship pass, the insert or a static initializer), so the record holds every key. Before the hook has seen the map
  empty, and after any insert on another thread, it answers nothing. The rehash moves entries itself and the insert
  then re-inserts its own key through the hook with the count above zero, so a grow never wipes the record.
- **The lookup** (the fifth loop's call, redirected): a fleet whose index is not in the record gets the engine's
  "absent" (the end slot the loop compares with) with no probe. Otherwise the engine probes; a fleet it finds is
  answered "absent" too, and its participants are kept for the next call.
- **The missile update** (its call, redirected through `combat_map_lean_relay.S`): the kept participants go in rdx in
  place of the empty set the loop built. Nothing reads the map after the loop visits a fleet until the next sub-tick
  empties it (the per-ship pass reads it before the loop; the loop's list is the micro update's own copy of the fleet
  ids, each once), so the update sees the same participants as with a copy, and whatever it does with them is never
  read, as with the copy it frees.
- **Checked.** The first 64 lookups and one in 64 take the engine's own path; the record's answer is compared with the
  probe, and a difference ends the feature for the session, with a log line.
- **Proof.** `tests/combat_map_lean_test.cpp` runs the engine's fifth loop and its lookup at their RVAs in a fake image,
  over a model map filled through the real hook: every missile update gets the engine's participants, a record that
  misses a key is caught by a checked lookup, and nothing is answered from the record before the map is seen empty or
  after another thread's insert. Source mutants: see the commit.
- **Expected.** Most of the probe and the copies, and part of the hook's cost: about 2 to 2.5 ms a game day.

### Row 5, built: the day's ship loop reads ahead (`daily_ship_prefetch`)

Feature `daily_ship_prefetch` (second word, bit 41; `src/daily_ship_prefetch.*`, `tools/daily_ship_prefetch.py`,
`tests/daily_ship_prefetch_test.cpp`). Off by default until its bench.
- **What it costs in run M.** The daily update's ship loop (`0xdb1310` for every ship, 4.8 ms a game day serial) waits
  on memory: `fleet_hibernate`'s sleep test 1.3 (the fleet's slot and line 0.4, its combat part 0.3, the owner country
  0.3, the day 0.1), the update's first look at the ship (its flags line, 0.4), and the repair's own reads.
- **Not moved, read ahead.** Each ship's update writes the ship, and its events may move any fleet, so the ships cannot
  go to the pool exactly, and a sleep decision taken ahead could be stale at its call. A cheaper sleep test is the same
  test without the waits: the loop's call goes through a relay that asks, one to six ships ahead, for the ship's slot,
  its flags and fleet id lines, the fleet's slot, the fleet's id, owner, flags and combat lines, the combat part's
  count line, the country's slot and its id line. Each stage resolves its ship, fleet and country through the tables
  at that moment, so it reads only live objects; nothing found in an earlier call is kept.
- **Proof.** `tests/daily_ship_prefetch_test.cpp` runs the engine's ship loop at its RVA in a fake image, alone and
  through the relay: the same calls with the same registers and stack, exactly the named lines asked for, nothing read
  past the list (it ends at a guard page) or from a stale slot. Source mutants: see the commit.
- **Expected.** Most of the sleep test's 1.3 ms and of the ship's first line: about 1.5 ms a game day.

## GUI and render preparation, decoded

What the main thread does for the interface and the draw on the canon save, what each part reads and writes, and which
shape fits. Source: the same captures (runs A and B, BENCH_2368, 4.6.1); every main-thread sample is placed by its
stack, with each unwind chunk folded into its parent routine. Figures are main-thread time per game day, serial only,
frames drawn inside the tick and between ticks added together. Addresses are 4.6.1.

**Result.** The frame's own work is **44.1 ms a day of serial main-thread time in run B, 146.1 in A**, plus 3.3 (11.2 in
A) of widget-tree walks whose stacks were cut. A draws many more frames: it has no `render_cap`. Of B's 44.1:
- **17.6 ms is the draw**, and it stays on the thread that owns the device: the scene, the widgets and Present.
- **7.0 ms is the GUI framework's widget update.** It writes widgets, so it stays.
- **15.5 ms is list building, in the GUI slot**: the map icons (8.1), the open windows (3.0), the ships' graphics (2.7),
  and small parts.
- The rest, about 4 ms, is the framework's pre-draw and the idler's own work.

Inside that list building, the one game read that is decoded and can leave the main thread is **the planet icons'
resource tables: 2.8 ms a day in B, 12.5 in A**. An offload frees about 2 ms a day in B (9 in A) on four threads.
Another icon kind calls game code for about 2 ms more and is not decoded yet. So the feasibility table's 10 to 20 ms for
this row is too high for this save: it read the whole frame as list building. **Revised: about 2 to 3.5 ms a day in B,
9 to 12 in A.**

### How a frame runs

- The game loop (`0x21e2860`) calls the framework frame `0x1c05f50` (`frame/draw`). That calls the in-game idler's frame
  `0x3ceca0` (`frame/idler`).
- The idler first runs the game-state update `0x1dcf50`, which runs `tick`. Then, in code order:
  - the idler's slot `+0x118`;
  - the GUI framework's widget update `0x1dc63c0`;
  - `0x1dfe100`;
  - the GUI slot `+0x110` (`0xa33b20`, `frame/gui`);
  - the framework's pre-draw `0x1c07520`;
  - last, the scene slot `+0xa8` (`0x3cff10` → `0xa363a0`), which draws and presents.
- Inside `tick`, `RenderFrame` (`0x2e7760`) enters `0x1c05f50` → `0x3ceca0` again when a frame is due. That nested
  frame does the same work, without the tick.
- Run B draws about 7 frames a game day: 5 or 6 nested (`render_cap`, 156 to 183 drawn per 30 days) and 2 between ticks
  (`frame_day_batch`, 2 GUI passes a day). So each frame costs about 6 ms of the main thread.
- The bench's camera is the default view after load: the capital's system. `galaxy_offscreen_skip` did no work in run
  B, so the galaxy map's own entries were not being prepared. The figures are the system view's.

### Where the time goes

| Part | Run B, ms a day | Run A, ms a day | What it is | Writes | Shape |
|---|---:|---:|---|---|---|
| Map icons `0x17739b0` | 8.1 | 32.2 | Twelve icon kinds, one sub-update each (`gui.cpp`); see below | icon widgets | see below |
| GUI framework update `0x1dc63c0` | 7.0 | 23.8 | Every frame it walks every window (`+0x168`, count `+0x174`) and calls the update `+0x38` of each active one (`containerwindow.cpp`). 2.3 ms is the walk itself (cache misses on `+8`) | widgets | stays |
| Scene draw `0xa36df0` | 5.8 | 17.7 | The scene's render passes (`graphics.cpp`: `0x1c30450`, `0x1c42b40`, `0x1c3cdb0`), ending in the driver | the device | stays |
| Widget draw `0x1c30860` | 5.6 | 15.9 | The GUI's draw (`0x1dc3160`, `guigraphics.cpp`), ending in the driver | the device | stays |
| Present `0x1c30c20` | 4.8 | 11.8 | `0x1eab7a0`, then the Steam overlay's hook, then DXGI's Present; part of it waits in the kernel | the swap chain | stays |
| Open windows: slot `+0x20` → `0x1188620` | 3.0 | 9.4 | The top bar (`button_topbar_government`), the situation view (`situation_progress_subview.cpp`), and other open windows | widgets | stays: small, and it writes widgets |
| Ships' graphics `0x107b200` → `0x10aec60` | 2.7 | 8.7 | The entities of the ships in view (`pdx_entity.cpp`, `ship_graphics.cpp`): transforms, effects, sounds | entities, sounds | not now: a split per entity needs its writes decoded |
| Pre-draw `0x1c07520` | 1.7 | 8.2 | Plus 5.0 (10.8) in its own parallel pass (`0x1e8a1a0`) | | already parallel |
| `0x1078c10` (GUI slot) | 0.9 | 2.3 | Not decoded | | |
| Idler overlay `0xa372e0` | 0.8 | 1.4 | Text drawn over the scene (`standard_font`) | the device | stays |
| The rest (`0x1dfe100`, `0xb809c0`, the idler's own, small calls) | 3.7 | 14.7 | | | |
| **The frame's own work** | **44.1** | **146.1** | 13.5 (29.8) between ticks, 30.6 (116.3) nested | | |
| Widget-tree walks with cut stacks | 3.3 | 11.2 | `0x1dc2d40` recurses through the widget tree (virtual `+0x78`, then `+0x2b8` per child) past the sampler's stack depth | | stays |
| Other cut stacks | 11.8 | 13.3 | Stacks with no root: some are tick work, some frame work | | cannot be placed |

### The map icons

`0x17739b0` runs twelve sub-updates, one per icon kind, then two passes of its own over its entry list (`+0x40`, count
`+0x4c`). Only the planet icons' sub-update is decoded: it makes or drops its entries, runs a job over them (the
prepare, slot 2), then updates every shown entry (`+0x8c`) serially (slot 3).

| Sub-update | Run B, ms a day | Run A, ms a day | What it is |
|---|---:|---:|---|
| `0x17752c0` → `0x1777fa0`: planet icons | 3.9 | 17.9 | One entry per planet of the shown system; decoded below |
| … of which the planet's resource tables `0xf1dae0` | 2.8 | 12.5 | The game read: every deposit, every country |
| `0x17776e0` | 2.2 | 4.8 | Another kind. It calls game code (`0xea0b60`; `0xea04e0` → `0xea8700`) and builds resource icon items (`0x17a6570`). Not decoded |
| `0x1775690` | 0.8 | 3.1 | Names |
| `0x1774a10` | 0.6 | 3.1 | Has its own parallel-for |
| `0x17742b0` and the manager's own passes | 0.2 | 2.6 | |

**The planet icons, decoded.**
- **The entries.** `0x17752c0` keeps one entry per planet of the shown system. The entry is `planet_map_icon`, 0x8c8
  bytes, vtable `0x2662078`, made by `0x179a220`. It then tail-calls `0x1777fa0`. That runs the prepare as a job
  (`0x177a660` → the job runner; slot 2 is a bare `ret` for this kind), then a serial loop that calls slot 3 (`0x179b730`)
  on each shown entry.
- **The update, slot 3.** It sets the planet's name (`0x179edb0`) and calls `0x179c9a0`, the resource icons.
  `0x179c9a0` does three things:
  - it calls the planet's virtual `+0xc8` on its subobject `+0x20` (`0xf1dae0`, `planet.cpp`), at `0x179cd78`, passing
    the viewing country and three tables it owns (`rbp+0xa8`, `+0x38`, `+0x70`);
  - it compares those tables, element by element, with the copies the entry keeps (`+0x718`, `+0x738`, …);
  - only when they differ, it rebuilds its icon items (`0x17a9b60`, `resource_icon_item`).
- **The game read.** `0xf1dae0` walks the planet's deposits. For each deposit of the shown category it calls `0x774210`
  (`deposit.cpp`). That builds a mask over every country (`[0x334a8b8]+0x58`, count `+0x64`): `0x4d9cd0` with a range
  of 100,000, then `0x9b3a60` per country. Then it adds the deposit's output to the three tables. The cost is
  planets × deposits × countries, every frame.
- **It reads** the planet, its deposits, every country and the galaxy's graph (`0x4d9cd0`). **It writes** only the
  three tables the caller passes.
- **Evidence for workers, not proof.** The engine runs `0x4d9cd0` and `0x9b3a60` on its own workers, in its parallel
  passes (under `0xeb1810`, reached from the AI's update among others): `0x4d9cd0` in 11 worker samples in A and 4 in
  B, `0x9b3a60` in 11 and 14. `0x774210` and `0xf1dae0` themselves ran only on the main thread in the captures.
- **Shape: parallel items, inside the frame.**
  - Before the serial loop starts, the workers compute the three tables of every shown planet.
  - The loop's call at `0x179cd78` then takes its planet's tables instead of computing them.
  - The check runs the engine's call on the same planet and compares the tables.
  - The tables are the only output, so the offload is exact.
- **What must be proven before building:**
  - the tables' type, how they are made, and how they are copied;
  - that no routine under `0x774210` writes shared state: the guard on checked passes, and the check;
  - that the call sees the same inputs on the workers as in the loop. Nothing between the fork and the loop writes the
    game: the loop only writes icons.
- **Gain.** About 2 of the 2.8 ms a day in B on four threads, 9 of 12.5 in A. More in any system with many planets and
  deposits, in a galaxy with many countries.

### The order of the offloads

| # | Part | Frees, ms a day, run B (A) | Exact | First proof |
|---|---|---:|---|---|
| 1 | The planet icons' resource tables | about 2 (9) | yes | **built:** `planet_icon_resources` (below) |
| — | The other icon kind (`0x17776e0`) | 0 | | its game call `0xea0b60` only turns an object's fixed-point position into the icon's floats: nothing to move |
| — | The ships' graphics | 0 for now | | it writes entities and sounds; decode first |
| — | The widget update, the draw, Present | 0 | | the device's thread, or widgets |

### The planet icons, built: `planet_icon_resources`

Second word, bit 51, off by default until its first bench (`planet_icon_resources = on` under `[features]`).

- **Four runs.** The fork (helper `+0x1b2`) computes, on the framework's items shape, the three tables of every planet
  whose icon reached the call in the previous loop; the serve run (resources `+0x3ca`) fills the routine's tables from
  that pass and skips the call; the check run (`+0x3de`) compares them on engine-checked passes; the end run
  (`+0x1d7`) ends the pass at the loop's last step. A pass needs four planets: below that the fork costs more than it
  saves, and the framework would step the site aside for the session.
- **What is served.** Only a result for the same planet object and id, the same viewing country and the same country
  count, into tables whose two counts are that count. Anything else is the engine's call.
- **The checks.** The framework's checked passes compare the workers with a serial run of the same compute. The
  feature's own engine-checked passes (the first 32, then one in 64) let the engine call and compare all three tables;
  a difference ends the feature for the session with a log line.
- **Proof.** `tools/planet_icon_resources.py` finds both routines from the `planet_map_icon` string on 4.6.0 and
  4.6.1 (the same shapes) and proves the four runs. `tests/planet_icon_resources_test.cpp` runs both routines for
  real in a fake image over a model system view (planets the viewer can and cannot see, icons hidden and shown, a new
  planet, an update outside the loop, a country born between passes and one inside a loop, a new viewing country).
  Every pass behind the hooks ends in the engine's state: serving, all engine-checked, one planet, and under
  sabotage, where the check ends the feature. Source mutants: see the commit.

**What this does not cover.** These are the system view's numbers. The galaxy view's own heavy work, its system entries,
already runs on the workers (`galaxy_offscreen_skip`). A capture with the camera on the galaxy map, and one with the
outliner open, would rank those views' lists. The stutters on view switches and fleet selection are loads and builds
(`research/Stutter Plan.md`), not this per-frame work.

### Frames drawn inside the tick, decoded (run I)

What the frames that `RenderFrame` draws from inside `tick` cost the main thread in run I (1.4.4, every offload on,
`engine_task_threads` on), what they read and write, and whether ranked item 3 can move them. Source: the run's
`sample.jsonl`, placed as above, with every routine that calls the job runner counted as a pass. The scripts are in
`research/private/m116/` (`nested_frames.py`, `frame_sites.py`, `spin.py`).

**Result.** `render_cap` lets about 3.7 frames a game day through inside the tick. Each costs the main thread about
5.3 ms: **19.7 ms a day**, 14.5 of it serial and 5.2 in the frame's own engine passes. Item 3 cannot be built as
ranked, and no other shape of it pays:
1. **No lane.** With `engine_task_threads` the engine's passes run on every hardware thread (the main thread and 7
   workers on the reference machine), so `offload_lane_count` is 0. A list built on a lane during a micro-update pass
   takes a thread from that pass.
2. **The lists read what those passes write.** The ships' graphics read ship and craft positions, which the ship
   update and the strike craft pass write. The list builders write widgets, graphics entities and sounds. The engine
   runs them on the main thread only: in runs A, C and I no other thread's sample holds the idler frame, the GUI slot,
   the widget update, the map icons, the open windows, the ships' graphics, the pre-draw or the scene slot.
3. **Little of the frame is list building.** The draw is 7.2 ms a day, the widget update 2.6 and the pre-draw 3.2
   (2.8 of it already an engine pass). The GUI slot's lists are 5.7. Their one decoded game read, the planet icons'
   tables, is already served by `planet_icon_resources`.
4. **The engine already overlaps frames with its passes where it judged that safe.** Its frame-smoothing loops (the AI
   dispatcher `0xc93990` and the templated parallel-for instances) and its in-body helper `0x2da7f0` draw a due frame
   between tasks while the workers go on. Feeding more frames into those loops does not pay while frames stay at most
   100 ms apart. In a model of run I's day (348 ms, one AI wait of about
   38 ms), serial frames go from 3.08 to 3.00 a day: about 0.4 ms.
5. **The micro update has no wait a frame fits in.** Its passes have no frame-smoothing loop, only the in-body helper of
   the ship update pass, which lasts about 0.2 ms a micro update. Its longest wait, in the strike craft pass, averages
   1 to 2 ms per pass, under a frame's 5.3. A frame drawn there would also read craft that the workers are moving,
   which the engine never does.

| Part of the nested frame | ms a day | Writes | Can it leave the main thread? |
|---|---:|---|---|
| Scene slot: scene draw 2.4, Present 2.0, widget draw 1.9, overlay 0.6, `0xfc7190` 0.4 | 7.2 | the device | no: the device's thread |
| GUI slot: map icons 1.9, open windows 1.8, ships' graphics 1.3, the rest 0.7 | 5.7 | widgets, entities, sounds | no: see 2 and 3 |
| Pre-draw `0x1c07520` | 3.2 | | 2.8 of it is already an engine pass |
| Widget update `0x1dc63c0` | 2.6 | widgets | no |
| `0x1dfe100` and the rest | 1.1 | | |
| **All** | **19.7** | | |

**Where the frames are drawn** (ms a day of frame work):
- 13.9 at serial points: 7.7 at the micro update's last step (after loop 5, `0x2efa45`), 1.4 at two other sites in
  it, 2.1 in the daily update's own body, 1.9 in the monthly update and 0.7 in `tick`.
- 3.8 inside engine passes: 1.5 in the AI dispatcher, 2.3 in the daily and monthly passes.

**The hook's turned-away calls cost nothing real.** `render_cap` turns away about 300,000 to 360,000 calls a day. A
frame comes due at the engine's own rate, and until the cap lets one through every site calls `RenderFrame`. The hook
spends 8.4 ms a day on them, but 8.3 of it is inside the AI dispatcher's and the daily passes' wait loops, where the
main thread would spin anyway.

### What the run shows instead: the main thread waits for the workers

In run I the main thread spends **84 ms a game day, about a quarter of its day, waiting for the last tasks of engine
passes**. In runs H and G (3 workers) it waits 48 and 46.
- **28.3 ms in the strike craft pass `0x91d7b0`** (4.1 in H, 4.8 in G). The main thread runs tasks through the job
  runner, then spins in the task wait `0x171bc0` on each task a worker holds. The pass gives the main thread 28.9 ms of
  tasks a day and 28.3 of waiting. In G it was 63.1 and 4.8.
- **24.8 ms in the AI dispatcher's loop** (19.5 in H), between its tasks and its frame checks.
- About 31 more, over many smaller passes, the largest 6.9 (`0x1d08480`).

`engine_task_threads` took 71 ms off the day while the strike craft pass's tail grew by 24. The pass splits its craft
through `0x1d0aa50` and waits for every task in order. Why its tail grew needs that split decoded: that is ranked item
10.

## The tick's own day, decoded

What `tick/day` (`CGameState::DailyUpdate`, 4.6.1 `0x2f8e00`) spends on the main thread on the canon save, and what can
leave it. Source: the captures of run G (1.4.3 with the strike craft offload) and run C (vanilla code paths, 1.4.2), on
BENCH_2368, 4.6.1. Each main-thread sample is placed by its stack, unwind chunks folded into their routines, and booked
to its innermost clock phase, as the clock books it. Figures are main-thread time per game day.

**Result.**
- **The three daily-update helpers are not serial work.** `0x348c00`, `0x349c40` and `0x34a300` each hand a body to an
  instance of the engine's templated parallel-for (`0x354400`, `0x354e80`, `0x3555a0`). In frame-smoothing mode, the
  default, the main thread does not wait in the job runner: it takes tasks itself in the template's own loop (`lock
  cmpxchg` on the task's state at `+0x4c`, then the task's virtual `+0x10`). Its stack then holds neither the job runner
  nor the parallel-for that the measurement above uses as markers.
- The bodies run on every engine thread. `0x39fbb0`, the first helper's, is 7.7 ms a day on the main thread and 13.9 on
  the three workers. It takes chunks of country indices with an atomic add, resolves each country, and calls `0x7be640`
  for it: a per-country pass of the daily update.
- **With every routine that calls the job runner counted as a marker** (195 routines, the template's instances among
  them), tick/day in run G is 44.5 ms a day of main-thread share in engine passes and only 15.2 ms serial. In run C it
  is 40.1 and 11.8.
- **The whole main thread, counted the same way:** 52.6% inside engine passes in run G (209 of 398 ms a day), and 47.9%
  in run C. *The measurement* above (41.6% in run B) leaves the template's instances out. The feasibility table and *The
  ceiling* rest on that figure, so the serial share they work from is smaller than they say.
- **So item 5 of the ranked list has nothing serial to move.** What holds the helpers' time on the main thread is its
  share of each pass, and that share shrinks only with more threads in the pass or less work per item.

| Phase (run G) | Parallel, the markers above | Parallel, every job-runner caller | Serial |
|---|---:|---:|---:|
| `tick/micro` | 92.8 | 103.4 | 77.2 |
| `tick/day` | 19.8 | 44.5 | 15.2 |
| `tick/ai` | 33.4 | 33.4 | 0.1 |
| `frame/gui` | 0.2 | 8.7 | 5.5 |
| `tick/month` | 5.9 | 7.8 | 6.0 |
| the rest | 9.4 | 11.6 | 84.5 |
| **All** | **161.5** | **209.4** | **188.5** |

### What is serial in tick/day (run G, 15.2 ms a day)

| Routine | ms a day | What it is |
|---|---:|---|
| `0xdb1310` | 4.2 | The ships' daily pass; 1.6 of it is the repair `0xdb36a0` under `fleet_hibernate`'s wrapper |
| `0xa11470` | 1.5 | Its `0xa105a0` (`0x89b910` below) |
| `0xf68370` | 1.5 | Before the daily job pass; `0xee3d00` below |
| `0x543ad0` | 1.1 | Reached through the clock's relay |
| `0xa53370` | 1.0 | `0xa535c0` below |
| `0x8ee280` | 0.8 | |
| The rest | 5.1 | Over thirty routines, none above 0.6 |

Nothing is above 4.2 ms, so no single item-sized offload is left in the serial part. In run C the same rows are 4.8
(`0xdb1310`), 0.2, 0.3, 0 and 0.5. Of the three that grew, 2.9 ms in run G sit under our own wrappers: the on-action
runner's script mark (`0xa11470` 1.0, `0xf68370` 0.8) and the clock's relay (`0x543ad0` 1.1).

**Our own DLL inside tick/day.** 17.9 ms a day of tick/day's samples in run G pass through `stellaris_mt.dll`. Most of it
is engine work under our wrappers: the scripted trigger cache's evaluations (5.5) and `fleet_hibernate`'s repair (2.1).
But 4.1 ms is the script watch's readable check (`readable` in `src/script_watch.cpp`, `VirtualQuery` in `ntdll`) before
it reads a marked object's name. That is the script watch's own cost, booked to its callers' phases rather than to
`script/events`. Run F measured the watch only by `script/events`, which is why it found 2 ms.

### Item 6: the country daily update (`day/countries`, 12.5 ms a day serial in run G)

- `0x8f9a70` → `0x8fe530`, 5.0 ms: the tech alternatives (`research/Script Time on BENCH_2368.md`). A scan of an area's
  techs with their triggers, then random draws. It writes the country's lists and draws from the shared generator.
- `0x7b47a0` → `0x7b4070` → `0x7e0310` and `0x7def60`, 5.3 ms: the AI ship designer (`0x7e0310` logs "Creating
  Military Ship Design! Random: %u"). It already runs for an AI only on its own day of the month and only when its
  designs are outdated (`research/Script Time on BENCH_2368.md`). Its samples end in the trigger evaluator (`0x3dda9b`,
  `0x3d800c`).
- `0x7c0e20`, 1.2 ms.

Both large parts evaluate script triggers, draw random numbers and write the country's own lists or designs. That is
item 9's shape (triggers at a call site, with a check per call site), or a snapshot, compute and apply on the country's
own random stream (`src/country_rng.*`). Run I splits it further: the scan's can-research checks only read, and are
built as `tech_scan` (*Item 6, decoded (run I)*); the draws and every write stay the engine's.

### Item 6, decoded (run I): the tech alternatives' scan, and `tech_scan`

What `day/countries` (`CCountry::DailyUpdate`, 4.6.1 `0x7bf460`) spends on the main thread with seven engine workers
(runs I, K and L), where each piece first writes, and the one piece that only reads. Each main-thread sample is placed by
its stack, every caller of the job runner counted as a parallel marker. Scripts: `research/private/c154/`
(`day_split.py --wide`, `on_workers.py`, `rdis154.py`, `twins.py`).

| Piece (serial, ms a game day) | I | K | L | First write |
|---|---:|---:|---:|---|
| `day/countries`, all of it | 12.0 | 14.4 | 11.3 | |
| The tech alternatives' scan `0x8fe530` (under the daily refresh `0x8f9a70`) | 3.8 | 4.7 | 3.2 | The draw: the shared random generator, then the area's list. The loop before it writes only its stack |
| of which the can-research check `0x85b090` | 3.3 | 4.4 | 2.8 | None, with no tooltip and the script profiler off |
| The refresh's component search (`0x8faa40` to `0xe56130`) | 1.4 | | | Item 9's `component_weights` serves the search |
| The AI ship designer `0x7b47a0` | 3.2 | 5.9 | 5.7 | Item 9's `component_weights` |
| `0x7c0e20`: every ship of the country's fleets | 1.2 | 1.5 | 1.2 | Its first ship: `0xdbabb0` resets a stale link |
| The leader pool `0x8da1f0` | 1.1 | 1.0 | 0 | Refresh messages and new leaders |
| `0x2d9ed0` | 0.7 | 0.2 | 0.3 | Under 1 ms |

**The scan** (4.6.1 `0x8fe530`, 4.6.0 `0x8fcf40`; `technology_status.cpp`). Each day the country's daily update calls
the daily refresh, which calls the scan once per area. When the area has enough alternatives the scan returns at once;
when it has too few, after research completes, it builds the area's tech list, marks the current alternatives on its
stack and loops. A tech that is already an alternative (unless the scan rerolls) or flagged never is passed over; every
other tech is asked the can-research check, and those that pass are weighed (`0x8fca50`, never sampled) and kept in two
stack arrays. Then the scan draws the new alternatives with the shared random generator and writes the area's list.

**The check** (4.6.1 `0x85b090`, 4.6.0 `0x8599f0`): the tech's `potential` trigger (`0x858730`), the research queue,
what is researched, the prerequisites (`0xb1caf0`) and the previous tier's count (`0x8fd9f0`, which builds a temporary
list on the heap). With no tooltip and the script profiler's flag clear, every instruction it can reach writes only its
stack. The engine's AI update already runs the same potentials and prerequisites on its workers (run I: 34 and 4 worker
samples, under the AI's research planner `0xca2e20`).

**Modifiers read on a worker.** A trigger that reads a modifier node the day left dirty rebuilds it on the spot
(`0x2d1a20`): under the node's lock (`+0x110`) the dirty byte is exchanged with 0, and the node is rebuilt only if it
was still dirty. Two workers that read one dirty node take turns, and the second finds it clean: the path the AI
update's workers already take.

**Built: `tech_scan`** (second word, bit 59; `src/tech_scan.hpp`, `tools/tech_scan.py`, `tests/tech_scan_test.cpp`). Off
until its bench.
- Three mid-routine hooks in the scan. The fork, before the loop, computes the check of every tech the loop will ask,
  on the worker pool, while the main thread waits. The serve, at the check's arguments, hands the loop a usable answer
  and skips the call. The check, after a real call, compares on engine-checked passes: the first 32, then one in 32.
- A pass forks only on the game's main thread, for the daily refresh's call (the scan's return address), with the
  profiler's flag clear and at least 16 techs. The daily refresh has one caller, `day/countries`, whose one caller is
  `tick/day`, and nothing else points at either, so a scan never forks inside an engine pass. Every path into the loop
  passes the fork, so a call that does not fork leaves nothing to serve from.
- Inside the loop the scan writes only its frame and its stack arrays, and calls only the check and the weight
  (`tools/tech_scan.py` proves both on 4.6.1 and 4.6.0). The weight reads; engine-checked passes watch that rule in the
  game, and a weight that changed a later check would end the feature for the session, with a log line.
- The weight, the marks, the draws and every write stay the engine's.
- **Proof.** `tests/tech_scan_test.cpp` runs the engine's scan, its stack probe and its flag test in a fake image over a
  model world (12 countries, 360 techs, 60 days, rerolls and rare slots). Every day equals the engine's in these cases:
  serving; engine-checked; left to the engine (another call site, another thread, the profiler on, too few techs). A
  weight that flips a later tech's check is caught and ends the feature; left unchecked, it changes the days. Fifteen
  source mutants, each making the feature act where the engine would not, are caught.
- **Gain.** For its bench. The check is 2.8 to 4.4 ms a game day in runs I, K and L. With eight hardware threads the
  main thread keeps about an eighth of it and waits for the last check: about 2 to 3.5 ms a day.

### Item 6 in run M: what is left of the country daily update

What `day/countries` holds in run M (1.4.6) beyond `tech_scan`'s checks and the designer's component search, and why
nothing of it is worth a feature. Source: run M's clock (every day of the year) and its capture, split into burst and
steady samples (a burst: four or more `day/countries` samples less than 120 ms apart). Scripts:
`research/private/c157/` (`countries_split.py`, `callsites.py`, `leaves.py`).

- **The clock: a steady 7 ms a day, and bursts.** The median day spends 7.1 ms in `day/countries` (7.3 to 7.4 in runs
  I, K and L); the mean is 23.6 (15.3 to 15.6). The top 5% of days hold 16.5 ms of the mean in run M (8.0 to 8.2), one
  day alone 5.6 s: a wave of about 8,000 designer searches (`component_weights`' activity line), served serially in
  run M because that feature had ended itself on its seventh pass (*Run M, and the repair*). The bursts are the
  designer's, in run M and in I, K and L alike (in the capture's burst samples the component search is 85 to 90% of
  the designer); `component_weights`, repaired, is their feature.
- **The steady part, in the capture (10 ms a day):** the tech alternatives' scan 5.2 (its check 5.0: `tech_scan`), the
  designer 1.1, `0x7c0e20` 1.8, the leader pool 0.7, everything else under 0.2 each.
- **`0x7c0e20` is two loops.** The first walks the country's leaders and checks each one's place (`0xac7960`, the
  location's class mask, which for a fleet walks its ships; `0xac5c20`, the assignment rules) and unassigns a leader
  whose place is no longer valid (`0xac6330`, `leader_location.cpp`): it only reads, almost always. The second walks
  every ship of the country's fleets and resets a stale link. Over runs G, I, K, L and M the whole routine is 1.2 to
  1.8 ms a day, the leaders' checks 0.3 to 1.5.
- **Why it is not built.** The leaders' checks are the largest piece left that only reads, and they come 48 times a
  day, about 20 microseconds a country. A pass on the worker pool per country pays its wake and join for each (the
  pool's workers sleep between passes, `parallel_pool.cpp`), which is the size of the work itself. One pass for all
  countries before the loop is not exact: a country's daily update and its events may move, kill or reassign another
  country's leaders and fleets before that country's turn. Under the 0.5 ms rule either way.

### Item 8, decoded (run I): the monthly colony job pass

`0xf686c0` (4.6.1), once a month: 3.7 ms a game day serial in run I (2.8 in L), and 1.9 inside engine passes.
- The engine already splits it. `0xf68b40` computes each colony's month on its workers, into a table of one entry per
  colony; the serial loop `0xf69380` then calls the colony's apply (`0xee44c0`, `colony.cpp`) with its entry, and may
  draw a frame every twentieth colony.
- The apply is a chain of monthly steps for one colony (`0xec9ee0`, `0xee2d20`, `0xedc560`, `0xee0cf0` with the
  colony's entry, `0xee1740`, `0xee1bc0`, then the armies), each writing the colony.
- The largest serial piece is the last step, the defense armies (`0xa516b0` to `0xa50e20`, `army.cpp`; 1.7 ms a day in
  I, 0.9 in L). It evaluates each army type's `potential` and `spawn_chance` for the colony and creates the armies. It
  reads the colony after its own month was applied, and after the colonies before it spawned theirs.
- **Nothing exact to move.** A pass before the loop would read every colony before its month; a serve checked against
  the engine would fail whenever an army spawns or a colony's month changes what the triggers read. Under 2 ms a day is
  at stake. Not built.

### The engine's worker count, and `engine_task_threads`

- **The engine sizes its job system once, at start-up.** The spawn routine (`0x1cf9d20` on 4.6.1, `0x1cf2620` on
  4.6.0; it logs "Spawning %d worker threads") takes a core count: the larger of the physical cores and half the hardware
  threads, at least 4. By default it uses that count less one. A `threads=` launch option is clamped to at most the core
  count.
- The pool has three priority groups: above normal (`+0x3c8`), normal (`+0x6c8`) and below normal (`+0x9c8`), each count
  after its group's 64 worker slots. The engine's parallel passes size their tasks from the normal group's count plus
  one: 13 instances of the templated parallel-for read it right after loading the pool, and so does the AI dispatcher.
- On the reference machine (4 cores, 8 threads) that gives 3 workers. Every engine pass runs on 4 threads while 8
  exist, so the passes hold 209 ms of the main thread's day with half the hardware idle.
- **The engine already has a resize.** Its console command `Threading.TaskThreadCount` sets a group's count at runtime
  through `0x1cfc3f0` (`0x1cf4cf0` on 4.6.0), with no clamp. Growing adds workers through the routine the spawn itself
  uses.
- **Built: `engine_task_threads`** (second word, bit 54; `src/engine_task_threads.cpp`, on by default since run I).
  - An entry hook on the spawn routine lets the engine build and publish its pool, then grows the normal group to the
    hardware threads less one, at most 31, through the engine's own resize.
  - It runs on the main thread, once, before any pass exists. It never shrinks the group, and an injected start leaves
    a running pool as it is.
  - It is exact: multiplayer games stay in sync between machines with different core counts, so the engine's passes
    must give the same results for any worker count.
  - `tools/engine_task_threads.py` proves every fact above on both builds. `tests/engine_task_threads_test.cpp` runs the
    engine's spawn, publish and resize bytes over a model pool, with the hook installed on the spawn's own bytes.
- **What it can give.** Unknown until its bench. Two things set it:
  - The second hardware thread of a core adds about 15 to 30% to work that waits on memory, which these passes do.
  - The main thread's share of a pass falls with more tasks: it took 36% of `0x39fbb0`'s work against about 21% per
    worker.
  - If the passes scale, 20 to 40 ms a day of run G's 209. If they are bound by memory bandwidth or by one long task,
    nothing, and the activity line still shows the workers added.
- The bench answers it with one run: `engine_task_threads = on` against run G.
- **What it gave (run I, 1.4.4 with the feature on, against run H without it).** 348.4 ms a game day against 420.7
  (-17%), and against run G, the best before, -13.9%: 1.96 times vanilla. The game used 406% of the CPU instead of
  278%, with 8 threads above 10% busy instead of 4. Every phase fell (the tick with its micro update most, -47 ms a
  day), and the AI's health stayed equal to vanilla's. It is on by default from there.
- **Small machines step aside by themselves.** The spawn floors the core count at 4 before it takes one off, so the
  engine never starts fewer than 3 workers, and the feature's target is the hardware threads less one. On a machine
  of four hardware threads or fewer the target is never above the engine's count, so nothing is added and the start-up
  line says so; the group is never shrunk. The first machines it grows are those with six threads or more and spare
  threads beyond the engine's count (3 cores and 6 threads: 3 to 5). `tests/engine_task_threads_test.cpp` runs the
  engine's spawn bytes for 17 machines from 1 to 64 threads: 7 grown, 10 kept, every one of four threads or fewer
  kept.

### Other pools sized from the cores (4.6.1)

- **The core query has three callers.** The routine the spawn asks (`0x1d017e0`: the larger of the physical cores and
  half the hardware threads, 4 when that is 0) is called by the job system's spawn, by the `Threading.TaskThreadCount`
  console command (`0xfd45c0`), and by the D3D11 device's creation (`0x1eaae50`, "Failed to create D3D11 device"). No
  other routine asks for the thread count: the hardware-thread query (`0x21df718`, `GetNativeSystemInfo`) has the core
  query as its only caller, and the processor-description routines it uses also serve the start-up log
  ("CPU Physical Cores"), telemetry (`cpucount`), the timer dump and the crash report.
- **The job pool's two other groups.** The pool's constructor (`0x1cfb830`) starts two normal and two below-normal
  workers (named "N" and "BN"; none above normal), and the spawn adds the same count less two to each of those two
  groups: 3 and 3 on the reference machine. The console command resizes the normal group and then the below-normal
  one, so the engine treats both as "the task thread count". `engine_task_threads` grows only the normal group, the
  one every parallel pass sizes its tasks from.
- **The below-normal group is not on the main thread's path (run I).** A worker takes tasks only from its own group's
  queue (`0x1cfcaa0`, the group's code at the worker's `+0x4c`), so the three below-normal threads of run I are
  told apart from the seven normal ones by what they run. They ran a task in 135 of about 7,700 samples (one thread
  5%, the other two almost never): the autosave writer (`0xb82260`, `save_game_task.cpp`), the map's SDF data
  textures (`0x1517980`) and `0x15f6740`. Of the main thread's waits, about 60 ms a day in task waits and kernel
  waits, two samples (0.7 ms a day) fall within 20 ms of a below-normal task, both inside normal-group passes that
  their own workers were finishing. The main thread does not wait for that group, so growing it gains nothing on
  this save, and it is not built. Script: `research/private/c152/bn_corr.py`.
- **The renderer's per-thread contexts.** The D3D11 device keeps one 0x2b0-byte context per count of the core query: 4
  on the reference machine. Context 0 holds the immediate context and the others each hold a deferred context the
  device creates. Only the device's creation indexes them by stride; the rest of the renderer reaches a context by
  pointer. Growing the job pool does not change that count, and run I's year with 7 workers drew without a device
  fault. It is not a lever for the simulation: drawing stays with the device (17.6 ms a day in run B).
- **Thread creation.** The job system's workers and the SDL audio thread are started through the engine's own thread
  routine (`0x1d01930`). Two more routines call `CreateThread` directly (`0x1d3ef20`, `0x1fa91d0`, the second from
  SDL's code). The one `GetSystemInfo` user is SDL's own processor count (`0x1f76fd0`), entered in SDL's function
  table; whether anything sizes a pool from it was not traced.

## The passes' tails, decoded (run I)

What the main thread's 84 ms a game day of waiting for the workers in run I is made of, how the engine's passes hand
out their items, and what can shorten the wait. Source: the captures of runs G, H (3 workers) and I (7 workers,
`engine_task_threads`), the instructions of 4.6.1 and 4.6.0, `strike_craft_speed`'s log lines of run I. The scripts
are in `research/private/m117/` (`tails.py`, `body_threads.py`, `capture_cost.py`, `proto2.py`).

**Result.**
- **Every pass already hands out its items from one shared counter.** No pass gives each thread a fixed share. So
  the wait is never a thread with a bigger share. It is the rest of the last claim a worker still holds when the
  counter runs out.
- **The strike craft pass's claims are large.** Each claim is 1,250 craft at 8 threads, against about 30,000 craft a
  pass, and each pass waits about 2.8 ms. A finer grain shortens that wait if the cause is one costly claim, not if it
  is a worker taken off its hardware thread. The capture cannot tell the two apart (below).
- **Built: `pass_grain`** (second word, bit 56, off until its bench). It hands out finer claims in every pass proven
  to allow it, and its log line answers the question above.

**The ranked tails** (run I, ms a game day on the main thread; "in the pass" is all its time inside the routine):

| Wait | In the pass | Routine | Phase | How it splits |
|---:|---:|---|---|---|
| 28.3 | 57.5 | `0x91d7b0`, the strike craft pass | tick/micro | the range split, mode 1 |
| 24.8 | 39.4 | `0xc93990`, the AI dispatcher | tick/ai | inline, one country per claim |
| 6.9 | 7.8 | `0x1d08480`, a task list's wait | modifiers/flush | a task list, no range |
| 3.3 | 8.9 | `0x354400`, a frame-smoothing loop | tick/day | the range split, by template |
| 2.0 | 4.0 | `0xf57dd0` | tick/micro | the range split, mode 2 |
| 1.6 | 4.0 | `0x354e80`, a frame-smoothing loop | tick/day | the range split, by template |
| 1.3 to 0.7 each | | `0x1e8a1a0`, `0xf6a5f0`, `0xbb3bb0`, `0x358320`, `0x361c80`, `0xf57b90`, `0x3476f0`, ... | | |

In run H (3 workers) the same rows were 4.1 (strike craft), 19.5 (AI), 7.9 (the task list) and 3.3: only the strike
craft pass's tail grew sharply with the workers.

**How a pass splits its items.** The engine's range split (4.6.1 `0x1d0aa50`, 4.6.0 `0x1d03350`, the same
instructions) fills a 0x20-byte descriptor:
- begin and end of the items (`+0xc`, `+0x10`);
- the threads (`+0x14`): the priority group's workers plus one, read from the pool;
- the grain (`+0x18`) and the mode (`+0x1c`). The mode sets the grain from the items per thread:
  - mode 0: one claim per thread;
  - mode 1: a third of that;
  - mode 2: a seventh;
  - mode 3: a grain of 1;
  - mode 4: serial.

The pass makes at most `threads` tasks. Each task claims `grain` items at a time with `lock xadd` on one counter
until the counter passes the end. Six bodies are decoded: the strike craft pass's `0x91e570`, the AI's `0xc953c0`,
and those of `0xf57dd0`, `0xf58010`, `0x3476f0` and `0xf57b90`. In every one the grain does two things only: it is
the size of each claim (`lock xadd`) and it sets where the claim ends (`research/private/m117/grain_uses.py`). The
calling thread runs tasks through the job runner, then waits for each task in order: `0x171b60` runs a task no
worker took, `0x171bc0` waits for one a worker holds. That wait spins with `pause` for 30 rounds (a backoff up to
512), then calls `SwitchToThread` until the task is done. The engine calls the split from 75 sites (40 in mode 1,
six each in modes 0 and 3, one in mode 2, 22 with the mode from a register).

**Why the strike craft pass's tail grew.**
- **Sizes.** `strike_craft_speed`'s log gives about 30,000 craft a pass, ten passes a day. The pass costs about 16
  core-ms. Mode 1 makes claims of 30,000 / 24 = 1,250 craft at 8 threads (2,500 at 4).
- **Run I, per pass.** The main thread ran 2.9 ms of claims, then waited 2.8 ms.
- **Run G, per pass.** It ran 6.3 ms and waited 0.5 ms.
- **Two causes fit.**
  1. **One costly claim.** The craft array keeps a carrier's craft together, and a craft's cost depends on its state.
     A claim averages about 1 ms of wall time at 8 threads (a hardware thread shared with a sibling runs slower), so
     one claim 2.5 times the average explains the wait. Finer claims cut it.
  2. **A preempted worker.** With 8 engine threads on 8 hardware threads, any other thread that wakes takes a
     hardware thread from one of them: the game's audio and streaming threads, or the capture's sampler. When the
     worker it displaces holds the last claim, the main thread waits until that worker runs again. With 3 workers
     four hardware threads stayed free, which fits the small tails of runs G and H. Finer claims do not help here;
     leaving a hardware thread free does.
- **The capture cannot tell them apart.**
  - The sampler visits the threads one at a time, about 45 ms a sweep, so it never sees the main thread and a worker
    at the same moment of a 6 ms pass.
  - It books a thread's cycles since its previous sample to the stack at the instant. A worker that ran a claim and
    then slept is booked to its sleep, so per-worker figures for a pass are not usable.
  - The sampler is itself a busy ninth thread. The captured days cost 16 ms more than the timed year in run I, and 37
    in run H.

**The other large tails have no grain to change.**
- **The AI dispatcher.** It builds its descriptor inline in mode 3, one country per claim. Its tail is the last
  countries' AI work. Only the order (the costliest country first) or splitting one country's planning could shorten
  it.
- **`0x1d08480`.** It waits on a task list (the modifier cascade's jobs, under `0x34e220`), not on a range.
- **The frame-smoothing loops.** Their split goes through the range split, so `pass_grain` reaches it. Their wait is
  the loop's own spin, which the activity line does not time.

### Finer claims: `pass_grain`

Feature `pass_grain` (second word, bit 56; `src/pass_grain.hpp`, `tools/pass_grain.py`,
`tests/pass_grain_test.cpp`). Off by default until its bench.

- **The hooks.** An entry hook on the range split, and one on the task wait.
- **Which sites.** `tools/pass_grain.py` proves which call sites hand their descriptor only to code that sizes its
  tasks from the descriptor's threads, never from the grain alone: 44 of the 75 sites on both builds. A site counts
  when the code after its call holds one of two shapes:
  - a runner that takes the smaller of the claims and the threads (the strike craft pass inline);
  - a frame-smoothing loop that takes the smaller of the group's count plus one and the threads (`0x354400`).
  A serial loop beside them, where the engine runs the pass alone, ignores the grain. The other 31 sites keep the
  engine's grain.
- **The policy.** From a proven site in modes 0 to 2, the grain becomes `(end - begin) / (threads * 16)`. It is at
  least 1 and never above the engine's grain. The items, the tasks and the bodies stay the same; each task gets about
  16 claims instead of one to seven. The strike craft pass's claims fall from 1,250 craft to 234.
- **Why the results equal the engine's.**
  - Which task runs which claim, and in which order, already varies from run to run with the threads' timing.
  - The claims' bounds already vary with the machine, since the grain divides by the thread count.
  - Multiplayer stays in sync across machines, so a pass's result depends on neither. Finer claims are claims of the
    same kind.
  - The task count is unchanged for every range, thread count and mode: `tests/pass_grain_test.cpp` runs the claim
    loop on real threads for both grains, and every item runs once with the same result.
- **The measurement.** One game day in four keeps the engine's grain. On the other days the claims are finer. The
  hook on the wait times the main thread's wait for each task a worker still holds, and books it to the routine the
  call returns into. Each
  30-day log line gives the wait per game day with the engine's chunks and with finer ones, in total and for the six
  largest passes.
- **What the bench decides.**
  - If the strike craft pass's wait falls on the finer days, cause 1 holds and the feature stays.
  - If it does not, cause 2 holds. The next lever is then a hardware thread left free (`engine_task_threads` at the
    hardware threads less two), and the same line measures it.
- **Estimate.** Up to about 25 ms a day: the strike craft pass's 28, plus 2 to 4 over the other passes it reaches
  (`0xf57dd0`, `0xf57b90`, `0x3476f0`). The control days keep a quarter of the old wait.

## The main thread's share of the passes, and the wakes (run N)

What the main thread spends in the engine's passes and in the extension's own pool in run N (1.4.7, 333.2 ms a game
day), and what of it an exact change can cut. Source: run N's `sample.jsonl` and year-long log lines, and the
instructions of 4.6.1. The scripts are in `research/private/c159/` (`pass_share.py`, `watch_cost.py`, `syscalls.py`,
`callers.py`, `dump.py`).

**Result.**
- **The script watch's readable check costs nothing now.** It became one `ReadProcessMemory` copy (`copy_out`, see
  *A cost of our own* above), and no main-thread sample of run N holds it. The whole watch is 1.14 ms a day on the
  main thread, most of it the triggers it wraps; its own bookkeeping is 0.39.
- **Wakes are the main thread's largest system-call cost.** Our pool's broadcast (`notify_all`) is 4.6 ms a day of
  thread-alert calls, one per sleeping worker. The engine's own submits are 5.6.
- **A wake costs the day less than it costs the main thread.** In a pass whose threads claim from one counter, the
  other threads take the chunks the main thread had no time for while it woke them. The day loses about an eighth
  of the main thread's wake calls (about 0.6 ms of the pool's 4.6), plus the time each worker takes to wake.
- **Built: `pool_wake_tree`** (second word, bit 39; `src/parallel_pool.cpp`, `tests/parallel_pool_test.cpp`; off
  until its bench). The pool's submitter wakes two workers, and each worker that wakes to unclaimed chunks wakes
  two more. Every index runs once and the join is unchanged, with the plain join and the lean one.
  - **The trade.** The main thread makes two wake calls a pass instead of seven, but the five workers woken by other
    workers start one or two wake latencies later. The tree pays when a wake call costs the main thread about as
    much as a wake latency (for instance when the woken thread takes the caller's hardware thread), or when a pass
    is too short for late workers to matter. It loses on long passes where wake latency is far above a call's
    cost. The capture can measure neither, so the bench decides, and the bit is retired if it loses.
- **The engine wakes half as many workers as it pushes tasks.** Its submits (279 inlined copies of one pattern, among
  them the frame-smoothing push `0x361830` and the batch push `0x35b740`) call the wake `0x1cfd500` in a loop: mode
  0 locks the first sleeping worker's mutex, marks it woken and signals its condition variable. The count is half
  the tasks, at least one. A worker that finds work while it is the last one searching (`0x1cfc500`) wakes one more.
  The engine already trades wake calls against latency on purpose. A tree there would touch 279 sites for the
  trade above, so it waits for `pool_wake_tree`'s bench to say which way the trade goes on this machine.

**The main thread's share of each pass.** Counted by sampled instants: each sample is one sweep of its thread's wall
time. A worker's `cycles_since_previous` is booked to where it sleeps at the instant, so weighing by cycles
understates the workers and overstates the main thread's share. With eight engine threads a fair share is one
eighth.

| Task | Main thread, ms a day | Every thread | Main share | Over its eighth | Threads | Called from |
|---|---:|---:|---:|---:|---:|---|
| `0x91e570`, the strike craft body | 31.1 | 223.4 | 14% | 3.1 | 8 | `0x91d7b0` |
| `0xc953c0`, the AI dispatcher's item | 6.9 | 69.4 | 10% | -1.7 | 8 | `0xc93650` |
| `0x39fbb0`, the country daily pass | 4.1 | 19.9 | 20% | 1.6 | 8 | `0x348c00` |
| `0x39cf80`, the per-ship pass's body | 2.2 | 33.2 | 7% | -1.9 | 8 | `0x2ee790` |
| `0xeb0360`, auras | 2.1 | 15.2 | 14% | 0.2 | 8 | `0xeaea00` |
| `0x39f8c0` | 1.8 | 14.0 | 13% | 0.1 | 8 | `0x349c40` |
| `0xf5d860` | 1.7 | 27.1 | 6% | -1.7 | 8 | `0xf57dd0` |
| `0xf5d5a0`, fleet movement | 1.6 | 5.6 | 28% | 0.9 | 8 | `0xf58010` |
| `0xf6fcb0` | 1.2 | 11.1 | 11% | -0.2 | 8 | `0xf6a5f0` |
| `0x3a0750` | 1.0 | 29.6 | 4% | -2.7 | 8 | `0x358320` |
| `0x39e2a0` | 1.0 | 10.5 | 10% | -0.3 | 8 | `0x361ab0` |
| `0x39ddc0` | 1.0 | 9.0 | 12% | -0.1 | 8 | `0x361e50` |
| `0x1848490`, not decoded | 1.0 | 3.3 | 32% | 0.6 | 8 | `0x17e11d0` |
| `0x39e050` | 0.9 | 12.3 | 7% | -0.6 | 8 | `0x361c80` |
| `0x39d960` | 0.9 | 6.2 | 15% | 0.1 | 7 | `0x3621e0` |

Rows of 0.8 ms or more on the main thread. Two main-thread-only rows are left out: the AI dispatcher's frame check
`0xa3fb80` (7.9) and frame `0x2e7760` (2.2), which run inside its wait loop and are not pass work.

**Little is over the eighths, and each pass over has its fix or is too small for one.** Counted by instants, the
main thread is close to its eighth in most passes. It is under its eighth in the AI dispatcher (`ai_item_order`
starts the costliest countries first) and in the per-ship pass.
- **The strike craft body, 3.1 ms over.** It has its own lane (`strike_craft_speed`, `strike_craft_skip`,
  `strike_angle_wrap`).
- **The country daily pass `0x39fbb0`, 1.6 over.** Its helper `0x348c00` hands it to a frame-smoothing loop
  (`0x354400`). The loop pushes the tasks, waking half as many workers as tasks. Then the main thread runs any task
  no worker has taken, scanning the list from its end, and draws a due frame between tasks. Every task claims
  countries from one counter, and the helper's split is one of `pass_grain`'s proven sites, so the claims are
  already finer. What the main thread does over its eighth fits the time it works alone while the workers it woke
  are still waking. That is the wake, not the order, grain or claim.
- **Fleet movement's `0xf5d5a0`, 0.9 over, and `0x1848490`, 0.6 over** (not decoded). The first splits at a proven
  `pass_grain` site (`0xf58010`).
- **The modifier flush's task list** is not in the table, because the main thread waits there rather than works:
  6.2 ms a day on `pass_grain`'s finer days. It has nothing to order, since its nodes are themselves parallel passes
  (*The modifier flush's task graph, decoded*).
- So no order, grain or claim change pays for a pass where the main thread takes more than its share: outside the
  strike craft lane the excess is 3 ms a day over three passes. What is left is the wake, and `pool_wake_tree`
  measures that trade first.

**What the capture cannot show.** A sample's `ms` stamp moves in steps of 15.6 ms (the system tick), and a sweep
visits the threads one after another, so two threads' samples under one stamp are not simultaneous. "What the
workers do while the main thread runs a pass" cannot be read from it.

## The strike craft pass's lookups, read ahead (run O)

What the strike craft pass's per-item loop waits on in run O (1.4.8), and the read-ahead built for it. Source: run O's
`sample.jsonl` (the split of the pass's worker samples is in `research/private/b80/split_O.md`), the instructions of
4.6.1 and 4.6.0. The scripts are in `research/private/c160/` (`leaves.py`, `callee_leaves.py`, `explore.py`).

**Result.**
- **The loop stalls on six loads.** Each task claims a run of the pass's craft ids from one counter and, per id, looks
  the craft up in the craft table, then the craft's ship (its id at +0xc0) in the ship table, before it calls the
  craft's update. Of 1,303 worker samples under the loop, 114 sit right after one of six loads, and 27 of the main
  thread's 240:
  - the craft table's slot;
  - the craft's id line (+8);
  - the craft's ship id (+0xc0);
  - the ship table's slot;
  - the ship's id line (+0x18);
  - the craft's +0x130.
  That is about 17 ms a game day of the threads' time, 1 to 2 ms of the day's wall time across eight threads.
- **The lookup's user is not on those lines.** `0xbb26d0`, called with the craft and ship the loop found, holds 363
  samples spread over a dozen routines (math, tables, allocation), none on the craft's or ship's lines above.
- **Built: `strike_craft_prefetch`** (second word, bit 38; `src/strike_craft_prefetch.cpp`,
  `tools/strike_craft_prefetch.py`, `tests/strike_craft_prefetch_test.cpp`; off until its bench). The loop's first
  call per item (the engine's per-item routine, 4.6.1 `0x91e616` to `0x1d01d90`) goes through a relay that asks for:
  - item i + 4: the craft's slot;
  - i + 3: the craft's three lines;
  - i + 2: the ship's slot;
  - i + 1: the ship's id line.
  It stays inside the thread's claim, resolves each stage through the tables with the loop's own id checks, and
  jumps to the engine's routine.
- **Why it is exact and safe on eight threads.** Prefetches change no memory. Every value a stage loads is one the
  engine loads for the same craft in the same pass, from every engine thread at once and without a lock: the
  tables' slot arrays and capacities, the craft's id and ship id, the ship's id. So none of them is written while
  the pass runs. The counters are per thread shard, without a locked instruction.
- **The proof.** `tools/strike_craft_prefetch.py` finds the loop from the null craft that `strike_craft_speed`'s
  section names. The loop is one chunk of the pass's task body, the same shape on both builds; a task thunk reaches
  its root. The tool hashes the body through its thread-safe static's initialisation, and proves that nothing in
  the loop body, or in the initialisation it may branch to and back, writes the place, the claim's end or the list
  holder but the step. The test runs the real body at its RVA, as a task calls it, over a model of crafts and ships,
  alone and through the relay.
- **The trade.** The relay costs tens of nanoseconds an item against about 57 ns of waiting it can hide, so its
  bench decides; under 0.5 ms a day it is cut.

## Two unclaimed blocks of run O: tick/day's remainder and the idler

What the two largest blocks of run O (1.4.8, 305.8 ms a game day) that no item held are made of, and which exact
pathways (skip, cache, read-ahead, offload) they leave. The blocks: `tick/day`'s own share, 44.4 ms a day after its
named sub-phases, and `frame/idler`, 35.2 ms in 5 calls a day (with `frame/gui` 13.1). Source: run O's
`sample.jsonl` (main-thread samples placed by their innermost clock phase; every caller of the job runner counted as a
parallel marker), its year-long `pass_grain` lines, and the instructions of 4.6.1. The scripts are in
`research/private/c161/` (`split_O.py`, `dll_in_phase.py`, `names.py`), with run O's DLL for our own frames.

**Result: neither block holds an exact pathway worth building.** Each part is one of three things:
- the main thread's fair share of an eight-way pass;
- a wait the capture inflates;
- per-frame work the player sees;
- or a tail of routines each below what the capture can tell from noise.
The 2.5x bar's remaining 34 ms a day has to come from outside these blocks.

**`tick/day`'s remainder** (49.6 ms a day in the capture against the clock's 44.4):

| Part | ms a day | What it is | Exact pathway |
|---|---:|---|---|
| The main thread's share of the daily helpers' passes | about 24 | The country pass `0x348c00` 6.5, `0x349c40` 3.7, the job pass `0xf68240` 2.8, `0x348d00` 2.6, `0x3490e0` 2.5, `0x348dd0` 2.3, and smaller ones. Eight threads run each pass; the main thread takes its part. | Only cheaper bodies or more threads shrink it. Every eighth of a body's saving reaches the main thread, and each body is a decode of its own. |
| The task wait on those passes' last tasks | 8.5 in the capture, under 1 year-long | Spread over five passes, each under 2 ms in the capture. The year-long `pass_grain` lines on the finer days put every daily pass in "the rest", 0.85 ms a day in all. | None needed: the capture's sampler inflates it. |
| The serial ship update `0xdb1310` | 5.4 | Each ship's daily update. | Taken already: `fleet_hibernate` skips sleeping ships, `daily_ship_prefetch` reads ahead. Its writes and events keep it serial. |
| Our DLL's hooks | 4.8 | The scripted trigger cache's entry 2.4 (the triggers it wraps), `fleet_hibernate`'s sleep test and repair 2.4. | Their own work, already measured by their activity lines. |
| The serial tail | about 6 | The game state accessor `0xa53370` 1.0, the pop groups' ethics `0x73ae00` 0.8 (pop.cpp), the archaeological sites manager `0xa730d0` 0.6, and dozens below 0.5. | None proven. Each is 5 to 8 samples spread over many callees, under the 0.5 ms a day a feature must give. |

**`frame/idler`** (24.1 ms a day in the capture; the clock's 35.2 includes what the frame calls into the driver):

| Part | ms a day | What it is |
|---|---:|---|
| `0xa363a0` (holds `SCREENSHOT_TAKEN`) | 9.3 | The frame's scene render and present: `0xa36df0` 3.3, `0x1c30c20` 2.8, `0x1c30860` 2.6 |
| `0x1dc63c0` | 4.7 | The widget update |
| `0x1c13520` (session.cpp) | 2.4, and 1.3 in its passes | The session's update |
| `0x1c07520` | 2.4 | The pre-draw (1.9 of it already an engine pass) |

The idler is the frame the player sees, five times a game day at the bench's speed. *Frames drawn inside the tick,
decoded* (run I) found its parts write the device, the widgets, the entities and the sounds, and the engine runs them
on the main thread only. Fewer frames would change what the player sees, and so would a stale widget. No pathway here
is exact and invisible.

## Script triggers at a call site that only reads (run I)

Where the main thread's script time goes in run I, which call site's triggers can leave it, and the offload built for
the hottest one. Source: the captures of runs G, H, I and L (every thread), the instructions of 4.6.1 and 4.6.0. The
scripts are in `research/private/m119/` (`classes461.py`, `sites.py`, `owners.py`, `subtree.py`, `workers.py`).

**Result.**
- **Script is 28.6 ms a game day of run I's main thread (8.4%), and the serial trigger time is 12.7 of it.** Effects
  outside every engine pass are 6.7, triggers already inside engine passes 7.2, and stacks cut before their asker 1.6.
  So this item can free at most about 12 ms a day, the low end of its estimate.
- **No call site holds much of it.** Booked to the engine work that asks (through the trigger machinery: the evaluate
  wrapper, composite triggers, weight blocks, script values), the largest owners are each 1 to 3 ms a day.
- **The hottest single call site is the ship designer's best-component search** (4.6.1 `0xe56130`): 4.0 ms a day in
  run I, 4.1 in G and 13.6 in L, all serial, 88% of it at one call, each candidate's `ai_weight`. Its cost comes in
  bursts: AIs redesign ships on their own day of the month, and every finished research re-ranks a country's
  components.
- **Its triggers only read, and the engine already runs them on its workers.** The AI update calls the same designer,
  search and weight on the engine's workers (runs I and L: `0xe56130` under `0xcc5780`, under the AI dispatcher). With the
  script profiler off, the weight and the weight block write nothing but their result.
- **Built: `component_weights`** (second word, bit 58, off until its bench). The weights of the search's candidates
  are computed on the worker pool before its loop, and the loop takes them from that pass.

**Serial trigger time by owner** (ms a game day on the main thread; run I, with G and L for comparison):

| Owner | I | G | L |
|---|---:|---:|---:|
| Tech alternatives: `technology.potential`, the tech weights, the swaps (`0x8f9a70`) | 2.75 | 2.58 | 1.89 |
| The ship designer's component weights (`0x7e0310`) | 2.27 | 2.68 | 3.04 |
| The country pulse events' triggers (`0xa77770`) | 1.52 | 0.89 | 0.28 |
| The monthly colony job pass: `army_type.potential` and others (`0xf686c0`) | 1.20 | 0.59 | 0.94 |
| Opinion modifiers (`0x77af00`) | 0.76 | 0.10 | 0.28 |
| Event triggers (script/events) | 0.71 | 0.72 | 0.55 |
| Game rules (`CGameRules::Evaluate`, `0x627f70`) | 0.63 | 1.63 | 1.27 |
| Everything else | under 0.6 each | | |

The tech alternatives' row includes the component weights asked when research completes (`0x811890` calls the same
search), so the search's own figures above are the cleaner measure of that call site.

### The search, decoded

- **The weight** (4.6.1 `0x722980`, 4.6.0 `0x7214e0`) takes a component template, an out value and a scope. When the
  script profiler's flag (`0x338e1e3`, `0x3382023`) is clear, it goes straight to the template's `ai_weight` block (`+0x860`)
  and evaluates it with the weight block routine the AI weight cache already hooks: the block writes its base into the
  out value and lets each modifier (a trigger and a factor) scale it. Only the profiler's path writes anything else.
- **The search** (`0xe56130`, `0xe54680`) takes a list of candidates (`+0x50`, `+0x5c` of them) and the designer's scope.
  For each candidate it asks the weight into its frame (`[rbp + 0x20]`), skips the candidate when the weight is not
  positive, checks the rest (valid for the country, not forbidden, its power and cost) and keeps the best score. Nothing
  in the loop writes the list, the candidates or the scope.
- Both routines are the same instruction for instruction on 4.6.0 and 4.6.1.

### The offload: `component_weights`

Feature `component_weights` (second word, bit 58; `src/component_weights.hpp`, `tools/component_weights.py`,
`tests/component_weights_test.cpp`). Off by default until its bench.

- **The runs.** Three mid-routine hooks in the search:
  - the fork, before the loop: one offloaded pass computes the weight of each distinct candidate on the workers, with the
    search's scope, while the main thread waits;
  - the serve, before the weight's call: a candidate with a usable result takes it and skips the call;
  - the check, after the call: on engine-checked passes the engine's weight is compared with the pass's.
- **The rule that keeps a pass valid.** The workers run while the main thread waits. Between the fork and the loop's last
  call the main thread runs only the search's own checks of earlier candidates. A served candidate must be the one the
  pass computed at that index of the same list, in the same call of the search. `tools/component_weights.py` proves that
  every call reaches the loop through the fork.
- **What keeps the workers' evaluation to reads.**
  - A pass is forked only on the game's main thread, and never on a stack that holds the engine's parallel-for. The AI
    update and the ship passes run there, and the engine's workers would be busy beside it.
  - The feature finds the parallel-for by unwinding the stack frame by frame. `RtlCaptureStackBackTrace` stops at the
    mid-routine hook's own stub, whose unwind data is registered at runtime, so it never sees the engine's frames above
    it. The test found this. A frame without unwind data, or a stack deeper than the walk, counts as inside.
  - Never with the profiler's flag set.
  - Each distinct candidate is one item, so no two workers evaluate the same weight block at once.
  - The workers share the search's scope object: its header (the bytes the AI weight cache's key reads) is compared after
    every pass, and a change ends the feature.
- **The checks.** The framework computes checked passes both ways and compares them. On engine-checked passes (the first
  32, then one in 32) nothing is served: the engine computes every weight and each is compared with the pass's. A
  difference ends the feature for the session, with a log line.
- **What the log shows.** The activity line counts the weights served, the passes, the weights computed, the engine
  weights checked equal, and the searches left to the engine: on another thread, inside an engine pass, or not offloaded
  (the profiler on, fewer than eight distinct candidates, or the framework's refusal). The offload line gives the main
  thread's time in the passes per game day.
- **Proof.** `tests/component_weights_test.cpp` runs the engine's search and weight, with their own unwind data, over a
  model designer, alone and behind the hooks. Every search must be the same in these cases:
  - serving every pass, and every pass engine-checked;
  - duplicates, a short list that keeps the last search's candidates while their weights change, and a list
    reordered inside the loop;
  - the search on another thread, inside a stand-in for the parallel-for, and with the profiler on;
  - under sabotage: a check that changes a later candidate's weight inside the loop, and a weight that writes the scope.
- **Gain.** For its bench. The weights are 88% of the search: on run I's capture that is 3.5 ms a day, on run L's 12.2.
  With eight hardware threads the main thread keeps its own share of a pass and waits for the last weight, so the
  estimate is 3 to 10 ms a game day. The bench year replaces it.

### Run M, and the repair

- **What happened.** Run M (1.4.6) forked 7 passes in its first 30 days, 10,311 weights. On one checked pass the
  framework's comparison found candidate 342's weight on the pool different from the main thread's serial run, and the
  site ended itself for the session: nothing it computed was served. The engine-checked comparisons (10,311 weights)
  were all equal: the main thread's serial run equals the engine, and a worker's did not.
- **Where the fork ran.** The search also runs on the main thread inside the AI dispatcher (`0xc93990`): the main
  thread takes some countries' AI items while the engine's workers run the others (run M's capture: the search under
  the dispatcher, with the country AI update's hook on the stack). The fork refused only the parallel-for, not the
  dispatcher's own loop. There, two things break the rule that the workers only read what nothing writes:
  - the engine's workers are running other countries' AI updates beside the pool;
  - inside a country's AI update the AI weight cache, the rule cache and the scripted trigger cache answer repeats on
    the main thread, and the pool's threads are outside every update, so the two sides need not agree.
- **The repair.** A search inside a country's AI update (`ai_update_open`) is the engine's, counted with the searches
  inside an engine pass. The AI update's window (the country-update hook) is installed whenever `component_weights` is
  on, not only with the caches. `tests/component_weights_test.cpp` runs the search inside the production hook on the
  update and requires the engine's searches and no fork.
- **If a worker still differs.** Then the cause is in what the triggers read, not where the fork runs: a lazily rebuilt
  value that one country's candidates all reach at once (the engine's AI pass evaluates one country per thread; the
  pool evaluates one country's candidates on every thread). The framework still catches it and hands the search back;
  the next step would be a capture of the differing candidate's weight block.

### What is next for scripts

- The tech alternatives (`0x8fe530`) are the next largest: a scan of an area's techs with their `potential` triggers,
  then random draws and writes to the country's lists. The scan's triggers are the same kind of work as the weights. They
  need the scan split from the draws: the draws use the shared random generator, and the lists are the country's own.
- The other owners are each under about 1.5 ms a day of serial trigger time on this save.
