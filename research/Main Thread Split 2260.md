# Main thread split, late game (2260 to 2265)

Where the main thread's time went in a late game at the fastest speed, by subsystem. This is the first whole-engine
read. It sets the order of the next round's work; the bench's per-subsystem clock will replace it with measured
phases on the canon save.

## The capture
- **File.** `research/private/4_6_1_9b78ebc2/captures_2026-12-02/split_p.jsonl`, taken by the owner's sitting kit.
- **Build.** Stellaris 4.6.1 with build 1.3 (`4f2b6a48`), all its features on.
- **Game.** 2260.02.30 to about 2265.05.16 at the fastest speed: about 1,876 game days in 300 s.
- **Sampler.** `smt_sample.exe` every 20 ms, every thread that used CPU, 137,751 samples. The main thread has 6,407.
- **Main thread.** About 148 ms of CPU per game day, of about 160 ms of wall time: 93% busy.

## The split

Each share is of the main thread's CPU. The ms per day are estimates (see *Limits*).

| Subsystem | Share | Of which in the tick | About ms per game day |
|---|---:|---:|---:|
| Fleets, movement and pathing | 28.8% | 27.8% | 43 |
| Scripts and events (triggers, effects, events, on_actions) | 22.8% | 18.4% | 34 |
| Game state and tick (the tick's own code) | 14.6% | 12.7% | 22 |
| AI | 10.0% | 9.8% | 15 |
| GUI and render | 9.5% | 5.3% | 14 |
| Countries and diplomacy | 7.9% | 7.2% | 12 |
| Other (classed by a path no rule names) | 2.5% | 0.5% | 4 |
| Pops and jobs | 2.1% | 1.2% | 3 |
| Combat and war | 1.1% | 1.1% | 2 |
| Audio, texture loads, saving, planets and galaxy | 0.9% | 0.4% | 1 |

- **Tick and frame.** About 85% of the main thread's CPU is in the tick (the simulation) and 15% in the frame.
- **The workers.** They used about 1.4 cores. Most of their stacks have no classed routine (80.6% `other`), because the
  job system reaches the task bodies through virtual calls. The classed part: scripts and events 11.6%, AI 1.7%,
  countries 1.3%, saving 1.1%, fleets 0.9%.

## What it says for the next round
- Fleets, movement and pathing, and scripts and events, together hold about half of the main thread. They are the
  big levers that `docs/DIRECTION.md` asks for.
- The tick's own code is 15%. That is work in the tick runner and the daily update between the subsystems'
  routines, and it deserves a phase-level look.
- AI planning on the main thread is 10% even with the weekly features. The rest of the AI runs on the workers.
- Pops and jobs, combat and the economy are small on the main thread in this game.

## Method
- **Weighting.** Each sample carries the thread's CPU cycles since its previous sample. The subsystems therefore add
  up to the thread's CPU, and only the subsystem each interval goes to is sampled.
- **Classing routines.**
  - Each engine routine is classed by the source files its asserts and logs name
    (`augustus/source/pop.cpp` is pops and jobs, `source/ai/` is AI, `effect_impl/` is scripts, and so on).
  - Headers inlined everywhere (the game state accessor, containers, parsers) class nothing.
  - A routine that names no file takes the class most of the routines it calls directly have, up to three calls up.
  - On 4.6.1, 10,352 of 142,343 routines are classed.
- **Classing samples.** A sample goes to the innermost classed routine on its stack. It is tick time when
  `CGameState::HandleTurnTick` is on its stack.

## Limits
- **The ms per day are estimates.** This capture predates the sampler's per-thread CPU totals. Cycles are read at the
  i7-7700's 3.6 GHz timestamp rate.
- **The capture ran build 1.3, not the current build.** The extension's own code is booked to the subsystem it works
  for.
- **The classes are a heuristic.** "GUI and render" inside the tick (5.3%) is probably notification and message code,
  or classes that propagated from graphics helpers. Treat it as unsure.
- **One capture, one game.** The bench's runs on the canon save are the measurement of record.
