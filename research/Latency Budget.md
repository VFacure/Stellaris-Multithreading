# Latency budget (owner, 2026-12-04)

**The question.** How long should a late-game day take if every per-day operation cost O(1) in the size of the
galaxy? The gap between that and what we measure is the work still worth attacking. A budget is set before the work,
per save, so every run shows how far we are from the goal. It is not a law: we only get as close to it as we can
without changing the game's results.

## Definition
1. **The day's fixed cost (F).** The main thread's work that does not grow with the game: the frame, the tick runner,
   the GUI refresh, the daily pulse dispatch, the save timer. Measured as the main-thread CPU per day of the same
   playset and galaxy size in its first game year, with the extension, observer mode, the bench environment. Early
   in a game almost every system has a handful of objects, so its cost is close to O(1).
2. **Growth per subsystem.** A main-thread profile (`smt_sample.exe`, 120 s mid-burst) splits the late day into
   subsystems:
   - AI planning;
   - pops and jobs;
   - modifiers and their cascade;
   - fleets, movement and pathing;
   - scripts, triggers and events;
   - economy and markets;
   - combat;
   - GUI and outliner;
   - saving;
   - texture loads;
   - other.

   Each has a late cost L_i and an early cost E_i. L_i - E_i is that subsystem's complexity tax.
3. **The budget (T).** T = F + the sum of each subsystem's irreducible share. Where work truly scales with the
   entities that changed today, its share is (entities changed today) x (cost per entity). Everything else counts at
   its early cost E_i. Work done for entities that did not change, and work repeated every day that the game only
   needs weekly or monthly, are the targets. Off the main thread, work counts as zero as long as it finishes inside
   the day.
4. **The scoreboard.** Every bench run reports measured ms/day, vanilla ms/day on the same save, and T. It also shows
   the top five subsystems by (L_i - E_i), with what each would save if brought to E_i.

## Budget per task, and the feature audit
- Each subsystem's share of T becomes the budget for that task. Every feature is booked against the subsystem it
  works on, with its measured late-game saving in ms/day.
- A feature that buys under about 0.5 ms/day late, or does no work, is a cut candidate. Each of the 70 features is
  surgery on the engine, re-signed at every game update, so a feature must pay for its maintenance in latency.
- The audit was a development note (not in the repository). Cuts are confirmed by short-burst ablation on the bench
  save before any code is removed.

## Acceptance (owner)
- The late game reaches at least 1.5x vanilla. Our ms/day must be no more than 2/3 of vanilla's on the same save
  (for example, 300 ms vanilla means 200 ms for us).
- Never below the best result reached so far.
- Effort goes to the big items, the subsystems with the largest growth: cut their complexity, move them off the main
  thread, or both. Not dozens of half-millisecond savings.

## Known facts that frame it
- At the fastest speed there is no per-day floor and no frame pacing (research `Main Thread GUI.md` §4). The main
  thread is about 95% busy with and without the extension. The cap is the main thread's own work per day, so the
  budget is measured in main-thread milliseconds.
- In the late game, wars return the weekly features (weekly_ai, weekly_jobs, ship regeneration, hibernation) to daily
  work. In run C, AI planning at war rose from 5% to 25% between 2250 and 2262. The war-front rule (in progress) aims
  at that tax.

## Numbers
To be filled from runs E (vanilla) and F (the mod) on BENCH_2377, then per save in `private/bench/RUNS.md`.
