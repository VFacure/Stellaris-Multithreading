# Long-term plan

The road from where we are to the owner's goal and past it. `docs/DIRECTION.md` says what we want and the rules; this
file says what we do next, in order. Keep it current: when a step lands, write its bench result beside it; when the
numbers change the order, change the order here and say why.

## The finish line (2026-12-05)
- **Target for 1.0:** 2.5x vanilla on the canon save (about 272 ms per game day) or 500% whole-process CPU, whichever
  comes first. Today: 1.96x and 406%.
- **When reached:** finish and bench every feature still planned; the best build after the last one is the stable
  version. If the bar is never reached, keep finding features. Then one full run of the stable version from the game's first year to the last year our benches cover; then the
  stable release on GitHub; then maintainability first (docs, inline comments, future-proofing for game updates).

## Where we stand (2026-12-05)
- Canon bench (BENCH_2368, one year): vanilla 681.5 ms per game day, 1.4.2 443 (1.54x), 1.4.3 with the strike craft
  offload 404 (1.69x), 1.4.4 with the engine's task group at every hardware thread 348 (1.96x; the game
  uses 406% of the CPU, up from 277%), 1.4.6 with pass_grain, fleet_prefetch, component_weights and the whole-pass
  strike craft skip 343 corrected (1.99x, 410% CPU). 1.4.7 327 (2.08x, 444% CPU): the countries' daily update halved; the micro update did not move. 1.4.8 306 (2.23x, 428% CPU): the micro update 12 ms a day lower; ordering the AI items gained nothing (the longest item already starts first). 1.4.9 299 (2.28x, 455% CPU): the micro update 8 ms lower again; the worker pool's tree wake gained nothing. The 1.5x floor is met; now as
  far past it as the engine allows. One-year bursts on this save vary by about 4% run to run, so a step must beat that.
- **What is left in 1.4.6 (run M), ranked:** `research/Offload Framework.md`, *What is left in 1.4.6*. First the framework's own cost on the main thread: about 40 ms a day of run M's capture is the offload sites' applies, result buffers and joins, 35 of it the strike craft site's. Built: `offload_lean` (the workers apply, the join is lean), with the strike craft site opted in; off until its bench. Then the AI dispatcher's long item: about 27 ms a day of `tick/ai` is the main thread spinning while one worker finishes the last AI item. Decoded: it is one large empire's weekly planning (the phase is 61 and 88 ms on two weekdays, 19 to 27 on the others); built: `ai_item_order` (the items start costliest first; bench O showed the long item already starts first, so it stays off); a split of one empire's planning is not exact on what is known (*The AI dispatcher's long item*), but its placement searches' system scores split exactly inside the update: built as `mega_scores` (off until its bench; *The megastructure placement search, decoded*). Row 4, the modifier flush's task graph, has nothing to order: its nodes are parallel passes themselves. Then `component_weights`, repaired after it served nothing in run M (it had forked inside the AI dispatcher).
- 1.4.2 clock split (ms per game day, vanilla then ours): fleets and movement 291 / 232 (the micro update 286 / 227),
  GUI and outliner 211 / 58, other (the tick's own day) 74 / 73, AI 72 / 45, countries 19 / 18, modifiers 12 / 14,
  scripts 2 / 4. The micro update is now over half the main thread: the offload pilot's target.
- **The main thread waits for the workers.** In run I it spends 84 ms a game day waiting for the last tasks of engine
  passes (46 in run G). The strike craft pass's tail alone grew from 4 to 28 ms with `engine_task_threads`. That
  idle time is the next lever for the cores (`research/Offload Framework.md`, ranked item 10). **Decoded:** every
  pass already hands out its items from one shared counter; the strike craft pass's claims are 1,250 craft at 8
  threads, and the wait is the rest of the last claim a worker holds. `pass_grain` (off until its bench) makes the
  claims 16 a task in every pass proven to allow it and measures the wait per pass against the engine's own claims
  on one day in four (*The passes' tails, decoded*).
- **The main thread is the wall.** It is about 98% busy in both runs. The next three threads sit near half a core
  each, mostly waiting on it, and the game uses about 2.5 of 8 logical cores. Our 1.38x came from removing main-thread
  work, not from using more cores. To go much further we must take whole chunks of work off the main thread and run
  them on the idle cores, as well as keep cutting the work itself.
- On the canon save (BENCH_2368, 1.4.1 full, stack capture): the tick's micro update (fleets, movement, pathing) is
  about 55% of the main thread (about 270 ms of 491 a day), scripts about 10% (48 ms). The micro update is the first
  target for the offload pilot. The clock in 1.4.2 gives exact figures.
- Older late-game main thread by subsystem (2260 split, a different galaxy): fleets and movement 29%, scripts and
  events 23%, the tick's own loop 15%, AI 10%, GUI 10%, countries 8%, pops 2%.

## The two levers, and how they combine
1. **Do less on the main thread** (lower complexity): run a computation less often for the AI, reuse a result that
   has not changed, skip what nobody sees, replace a scan of everything with a list of what changed. Most of 1.0 to
   1.4 was this. There is more of it in the tick's own loop and in the path and pulse features that do no work today.
2. **Move work off the main thread** (offload): the owner's emphasis, and where the remaining headroom is. There are
   5 or more idle logical cores on the reference machine. This is now the main line of work.

## How offloading works in this engine (the rules every offload follows)
- **Whole processes, not slivers.** Prefer moving an entire phase or service (all path searches, all pop job
  allocation, all trade evaluation) over parallelising one loop at a time. One offload of a 20% phase beats ten
  half-millisecond tweaks.
- **No fixed core numbers.** Players do not all have 8 cores. Offloaded work goes to a pool sized from the machine
  (logical cores minus one for the main thread, minus what the engine's own workers use), or to the engine's own job
  system. The OS places the threads. On a 4-thread machine the plan must still be a gain, or the feature steps aside.
- **The engine is not thread-safe, so every offload uses one of three safe shapes:**
  1. *Independent items in parallel:* the work splits into items that touch only their own object (one fleet's
     movement step, one planet's job allocation). Run them on the workers inside the same phase, and merge on the main
     thread in a fixed order so the result is deterministic.
  2. *Snapshot, compute, apply:* copy what the work reads, compute on a worker while the main thread goes on, then
     apply the result on the main thread at a fixed point. For work whose input changes slowly (path searches,
     AI-side estimates, trade values, the GUI's lists).
  3. *Overlap with a read-only stretch:* run a service beside a part of the main thread's frame that only reads the
     game (drawing, the GUI), with a hard barrier before the next tick writes.
  An earlier attempt (`research/Work Ahead.md`) raced because the AI read objects the main thread was changing. That is
  the failure every offload must prove it avoids, with a test, before it ships.
- **Results must equal the engine's**, or be an approximation the direction allows (AI only; never flat modifiers).
  Each offload ships behind its own feature bit and a replay test against the engine's own path.
- **The GPU is not a target.** Game logic is branchy C++ over linked objects, and moving it to the graphics card would
  cost more in copying than it saves. The idle CPU cores are the target.

## The offload framework comes first (owner, 2026-12-05)
The goal now is to use the idle cores fully, not a few percent of them. One role, on Fable (medium effort), first
judges for each subsystem whether its work can leave the main thread. "Impossible" needs concrete proof from the code;
the presumption is that it can. That role then builds the shared framework: a pool sized to the machine, the
three shapes, a checking mode that runs each offload both ways and compares, a guard against touching what the main
thread writes, and fallback to the serial path. It proves the framework with one pilot. The other roles then do the
per-subsystem offloads, in the order its ranked list gives. Everything lands in `research/Offload Framework.md`.
A realistic ceiling: work that must stay serial (the tick's ordering, script effects, object creation) bounds the gain,
so the framework's feasibility table also estimates how far each subsystem can go.

## The order of work
Each step is benched on the canon save as its own 1.4.N and kept only if it beats the best result so far, with the AI
health figures (economy, pops, systems, wars, fleets, battles) unchanged within noise.

| # | Step | Lever | Why now |
|---|---|---|---|
| 1 | Fix the subsystem clock (1.4.2) and re-bench A and B with the split. **Done: 1.54x, split above** | measure | Every later choice needs the per-subsystem numbers |
| 2 | War front: "at war" means a live front, so wars stop returning the weekly savings to daily work | less work | The biggest late-game regression we know of |
| 3 | Features that are on and do nothing: fix the broken, cut the worthless (under 0.5 ms/day). Bench: the 11-feature cut list off is 17 ms/day faster, within noise: cut them | less work + upkeep | About 400 idle activity lines in run B |
| 4 | Graphics test: early and late × low and high, plus our build on the owner's real settings | measure | Decides whether off-screen preparation is a lever |
| 5 | **Fleets and movement offload** (29%): per-fleet movement steps in parallel (shape 1); path searches as a service on a worker with a per-day cache (shape 2). **Decoded (ranked item 4):** the movement apply and the micro step cannot hand fleets to the workers exactly (an arrival fires on-actions inside the loop; combat moves against engaged fleets); their memory waits are prefetched instead (`fleet_prefetch`, its bench next). **Built (ranked item 7):** `hangar_refill`, the out-of-combat hangar refills on the ship walk's workers (2.2 to 3.3 ms a day in runs I, K and L; its bench next). **Built:** `micro_prefetch`, the engagement loop, the alive ship list and the ship loop read ahead (their memory waits about 10 ms a day in run M; its bench next) | offload | The largest phase |
| 6 | **Scripts and events** (23% in 2260; 10% on BENCH_2368): cache trigger results within a day; spread pulses; then evaluate independent per-country or per-planet pulses in parallel where the scripts only read (shape 1, guarded by a script-effects check). First lever built: `ai_decisions_weekly`, the AI's decision planner on its planning days (est. 8 ms/day on the bench); no other asker has an exact cache (`research/Script Time on BENCH_2368.md`). **Offload built:** serial triggers are 12.7 ms a day in run I, spread over askers of 1 to 3 ms; the hottest call site, the ship designer's component weights (4 to 14 ms a day in its search), is computed on the workers: `component_weights`, off until its bench (`research/Offload Framework.md`, *Script triggers at a call site that only reads*) | less work, then offload | Works for every mod, not just ours |
| 7 | **The tick's own loop** (15%): open it with the clock, find the per-object bookkeeping, turn "every object every day" into "what changed". **Opened (2026-12-05):** on the canon save 44.5 of its ms a day are the main thread's share of engine parallel passes and 15 are serial, spread thinly (`research/Offload Framework.md`, *The tick's own day, decoded*). Built for its bench: `engine_task_threads`, the engine's passes on every hardware thread | less work, then offload | Unexplained cost; usually hides galaxy-sized scans |
| 8 | **Pops, jobs and the economy**: per-planet job allocation and per-country budget in parallel (shape 1); trade and market values computed on a worker and applied at the day boundary (shape 2). **Decoded (ranked item 8):** the monthly job pass already computes each colony on the engine's workers, and its serial apply writes from its first step: nothing exact is left to move (`research/Offload Framework.md`, *Item 8, decoded*) | offload | Independent per planet and per country |
| 9 | **GUI and render preparation** (10%): build the outliner and map lists on a worker from a snapshot (shape 2/3); update what is on screen only, on a cadence. **Decoded:** the planet icons' tables are served on the workers; the frames drawn inside the tick (19.7 ms a day in run I) cannot leave the main thread (`research/Offload Framework.md`) | offload + less work | It is not zero in observer mode and grows with the galaxy |
| 10 | **AI and countries** (18%): the AI's thinking already runs on the engine's workers; what remains is its commands and per-country daily work. Keep the AI weekly/monthly where the direction allows; move country daily maths that only reads into shape 1. **Built (ranked item 6):** `tech_scan`, the research alternatives' can-research checks on the worker pool (2.8 to 4.4 ms a day in runs I, K and L; its bench next) | less work + offload | After the war front lands |
| 11 | Player experience: the stutters on fleet selection, fleets coming into view and view switches | smoothness | After 1.5x, per the direction |
| 12 | Trim and harden: fewer, bigger features; each one maintainable at the next game update | upkeep | Continuous |

## How we keep ourselves honest
- At the fastest speed the game runs its main thread flat out, so it reads about 98% busy whatever we do; that figure is
  not a target (owner, 2026-12-05). The targets are milliseconds per game day and how much of the work runs on the
  other cores: report the game's CPU use and the per-thread figures beside ms per day in every bench.
- One canon save, one year per run, a quiet machine, the same settings: `research/private/bench/RUNS.md`.
- The clock shows where every main-thread millisecond went, for vanilla and for us. A step whose subsystem did not
  move did not work, whatever the total says.
- The latency budget (`research/Latency Budget.md`) shows how far each subsystem is from its floor; the biggest gap
  goes first.
- Results are written here and in `docs/dev/VERSIONING.md` as they land.
