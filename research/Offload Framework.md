# Offload framework

How work leaves the main thread in this project: the verdict per subsystem, the ceiling, the shared machinery and the
order of the offloads. `docs/PLAN.md` holds the rules every offload follows; this file holds the evidence and the guide.

## Verdict

**Offloading is possible, and no subsystem is impossible.** Three facts from the canon save shape what it can give:

1. **Two fifths of the main thread is already inside the engine's own parallel passes.** The engine runs them on the
   main thread plus three workers. On a 4-core, 8-thread machine those passes already hold every physical core, so
   they gain only from the second hardware thread of each core.
2. **Three fifths is serial, and one routine holds a third of that.** The strike craft manager's serial loop is about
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
  engine's job runner (4.6.1 `0x1cf9f80`), its parallel-for (`0x1d02390`) or the AI dispatcher (`0xc93990`); otherwise
  it is *serial*. A sample belongs to the innermost tick phase on its stack (`research/Phase Clock.md`).
- **Scale.** Run B is 491 ms per game day with the main thread 98% busy: 1% of the main thread is about 4.8 ms a day.
- **Limit.** One 120 s capture per run. The phase clock replaces these shares with measured milliseconds when it runs.

### The main thread on the canon save

| Phase | Run A: parallel | Run A: serial | Run B: parallel | Run B: serial |
|---|---:|---:|---:|---:|
| Micro update (movement, combat rounds, strike craft) | 22.5% | 31.9% | 17.5% | 37.5% |
| AI update | 14.0% | 0.0% | 14.5% | 0.1% |
| Daily update | 4.0% | 13.2% | 4.8% | 13.1% |
| Monthly update | 1.6% | 2.5% | 1.5% | 2.6% |
| Frame (GUI, draw, the game loop) | 0.8% | 9.5% | 1.1% | 7.3% |
| **All** | **42.8%** | **57.2%** | **39.4%** | **60.6%** |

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
| 2.3% | 11 | `0x2ee790` in the micro update | The ship update's set-up: it draws one random value per ship, serially |
| 2.2% | 10 | `0xf4ea20` in the micro update | Fleet movement's serial part |
| 1.6% | 8 | `0xdb578c` in the micro update | A per-ship target check, not yet named |
| 1.4% | 7 | `0xf686c0` in the monthly update | The monthly colony job pass |
| 1.3% | 6 | `0xd774e0` in the micro update | The per-fleet micro step (`fleet.cpp`, `fleet_combat.cpp`) |
| 1.0% | 5 | `0xeac510` in the micro update | The aura dispatcher: its serial apply |
| 0.7% | 3 | `0xbb01b0` in the micro update | The per-fleet combat step |

About 14% more is spread over routines below 1% each.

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
times as fast as it holds the main thread now, a day costs `0.39 + 0.61 × (1 − m) + 0.61 × m / 3` of today's.

| Share of the serial work moved | Day's cost | Gain |
|---:|---:|---:|
| 25% | 0.90 | 1.11x |
| 50% | 0.80 | 1.25x |
| 75% | 0.69 | 1.44x |
| 100% (not reachable: object creation and script effects stay) | 0.59 | 1.69x |

The second hardware thread of each core adds about a fifth to a pass that scales. The engine starts three workers on
this machine, not seven; a pool that fills the other four hardware threads during the engine's own passes would cut
the parallel 39% by about a sixth, another 1.07x. That needs the engine's passes to hand work to our pool, which is a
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
| Fleets and movement: the rest of the micro update | about 11% | **Possible, piece by piece** | Parallel items with a merge | 15 to 25 | The ship update's random draws are serial by the engine's design (`0x2ee790`: one draw per ship, in order); a split draws them per ship stream (`src/country_rng.*` shows the method). Combat is not provable statically: about 220 virtual calls in the step (`research/Combat Threads.md`); it needs the checking mode on a live battle |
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
