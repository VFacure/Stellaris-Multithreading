# Plan

Feature work stopped at 1.4.9, and 1.0 ships those features. Keeping it running comes first now:
[`MAINTENANCE.md`](MAINTENANCE.md). This page is for the day feature work starts again. It says where the time still
goes, what's already written and parked, and the rules every offload follows. [`DIRECTION.md`](../DIRECTION.md) has
the goals and the rules for deciding.

## Where we stopped

1.4.9 runs the canon save at 299.2 ms a game day against vanilla's 681.5 (2.28x), with the game using 455% of the CPU.
The 1.0 target was 2.5x (about 272 ms a day) or 500% CPU, whichever came first, and we didn't reach it. The last
versions each bought 10 to 20 ms, and going further needs overlapping whole phases, which isn't exact.
[`VERSIONING.md`](VERSIONING.md) has every version's figure.

The main thread is the wall. At the fastest speed it runs flat out, about 98% busy whatever we do, so that number isn't
a target. Every millisecond of main-thread work per game day is.

## Where the time still goes

From the last captures. [`research/Offload Framework.md`](../../research/Offload%20Framework.md) has the detail of each.

- The AI dispatcher's long item. About 27 ms a day of the AI phase is the main thread waiting while one worker finishes
  the last AI item: one large empire's weekly planning, 113 to 189 ms on its own. Starting the costliest item first
  gained nothing (`ai_item_order`, off), because it already starts first. Splitting one empire's planning isn't exact on
  what we know. Its biggest piece, the construction-currency guard's job values, is parked (below).
- The micro update (fleets, movement, combat). It was over half the main thread. Its movement apply and micro step
  can't hand fleets to the workers exactly, because an arrival fires on_actions inside the loop and combat moves
  against engaged fleets. We read their memory ahead instead (`fleet_prefetch`, `micro_prefetch`).
- The modifier flush. Its nodes are already parallel passes, so there's nothing to reorder.
- Stutters the player feels: selecting fleets, fleets coming into view, switching views. Not started.

## Parked work

Written after 1.4.9 and kept on its own branch. None of it has been benched, and some of it has never been compiled.

| Branch | What it holds |
|---|---|
| `post-1.0/job-values` | The AI's construction-currency guard values its jobs on the worker pool (`job_values`). Never compiled. |
| `post-1.0/modifier-fleet-prefetch` | The micro update's fifth fleet loop reads ahead (`fleet_loop5_prefetch`), and the modifier definitions' "in use" mark is stored only when unset (`modifier_mark_once`). Never built. |
| `post-1.0/strike-craft` | Strike craft searching for a target share their candidate lists (`strike_target_lists`), and the engine's inlined id searches compare four ids at a time (`inline_id_scan`). |

## How offloading works

Two levers make the game faster. Doing less on the main thread (running something less often for the AI, reusing a
result that hasn't changed, skipping what nobody sees) was most of the work up to 1.4. Moving work off the main thread
onto idle cores is where the headroom is. Every offload follows these rules.

- Move whole processes, not slivers. One offload of a phase worth 20% beats ten half-millisecond tweaks.
- Never assume a core count. Offloaded work goes to a pool sized from the machine (logical cores, minus one for the
  main thread, minus what the engine's own workers use) or to the engine's own job system, and the OS places the
  threads. On a 4-thread machine the plan must still gain, or the feature steps aside.
- The engine isn't thread-safe, so every offload takes one of three shapes:
  1. Independent items in parallel. The work splits into items that touch only their own object (one fleet's movement
     step, one planet's job allocation). Run them on the workers inside the same phase, then merge on the main thread
     in a fixed order so the result is deterministic.
  2. Snapshot, compute, apply. Copy what the work reads, compute on a worker while the main thread carries on, then
     apply the result on the main thread at a fixed point. This suits work whose input changes slowly: path searches,
     AI estimates, trade values, the interface's lists.
  3. Overlap with a read-only stretch. Run a service beside a part of the main thread's frame that only reads the game
     (drawing, the interface), with a hard barrier before the next tick writes.
- Prove there's no race. An early attempt (`research/Work Ahead.md`) raced because the AI read objects the main thread
  was changing. Every offload proves, with a test, that it avoids that before it ships.
- Results equal the engine's, or are an approximation `DIRECTION.md` allows (AI only, never flat modifiers). Each
  offload ships behind its own feature bit, with a replay test against the engine's own path.
- Not the GPU. Game logic is branchy C++ over linked objects, and copying it to the graphics card would cost more than
  it saves. The idle CPU cores are the target.

The shared framework (the pool, the three shapes, a checking mode that runs each offload both ways and compares, a
guard against touching what the main thread writes, and a fallback to the serial path) is described in
`research/Offload Framework.md`, with its feasibility table per subsystem. Work that must stay serial (the tick's
ordering, script effects, creating objects) sets the ceiling.

## How we keep ourselves honest

- Report milliseconds per game day, and beside them the game's CPU use and the per-thread figures.
- One canon save, one year per run, a quiet machine and the same settings, by the rules in
  [`DIRECTION.md`, How we test](../DIRECTION.md#how-we-test). One-year runs on this save vary by about 4%, so a step
  has to beat that.
- The subsystem clock shows where every main-thread millisecond went, for vanilla and for us. A step whose subsystem
  didn't move didn't work, whatever the total says.
- The latency budget ([`research/Latency Budget.md`](../../research/Latency%20Budget.md)) shows how far each subsystem
  is from its floor. The biggest gap goes first.
- Each step is benched as its own version and kept only if it beats the best result so far, with the AI's economy,
  pops, systems, wars, fleets and battles unchanged within noise. Write its row in [`VERSIONING.md`](VERSIONING.md).
