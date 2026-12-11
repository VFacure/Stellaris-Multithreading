# Direction

The owner's vision and standing decisions for this project. Read this before you decide anything on the ground. When a
choice is not covered here, pick what serves these goals, and say which line you followed. The order of work and the
offload rules are in `docs/dev/PLAN.md`.

## The mission
- A drop-in speed-up for single-player Stellaris that costs the player nothing. It works with any well-maintained
  mods, sometimes hundreds of them. Never ask players to drop mods.
- Engine-only:
  - ship the `winmm.dll` loader, `stellaris_mt.dll` and `stellaris_mt.ini`, nothing else;
  - no script, events, defines, localisation or mod files;
  - define-like tuning happens in memory, after load.
- Single-player only: multiplayer is refused, so there are no desync constraints.

## What success means (2026-12-04)
- **Late game at least 1.5x vanilla.** Measured on the same save, our ms per game day must be no more than 2/3 of
  vanilla's (300 ms vanilla means 200 ms for us). The early game does not count, because vanilla is already fast
  there. 8-12% gains are not success; aim at 50% and beyond.
- **Never below the best result already reached.** Going back to an older build is not an answer.
- **The two concerns above speed:**
  1. **Difficulty.** The AI keeps a powerful military and a powerful economy. Every simulation change shows the AI's
     economy, pops, fleets and wars unchanged within noise.
  2. **The player's experience.** No stutter, smooth play. The known pains are the hitches on fleet selection, on
     fleets coming into view, and on switching between system, planet and galaxy views.

## The finish line for 1.0 (2026-12-05)
- **The bar for 1.0 is 2.5x vanilla on the late game, or 500% whole-process CPU on the canon save, whichever comes
  first.** Reaching it does not end the work: every feature already planned at that point is still built and benched,
  to see how much further it goes, and the best build after the last of them is the stable version. If we never reach
  the bar, we keep finding new features until we do. Until then: as many short benches and pathways as the work needs.
- **Then one full run of the stable version:** a whole game from its first year to the last year our
  benches cover, timing every year, to see that it runs to the end and how long it takes. It starts without asking.
- **Then the stable release**: published on GitHub for each version and hash we support (see *All or nothing*).
- **Then maintainability comes first:** documentation, inline comments where the engine surgery is not obvious, and
  any future-proofing that makes the next game update cheaper to port.

## 1.4.9 is the stable version (2026-12-06)
- **The owner closed the feature work at 1.4.9:** 299.2 ms a game day on the canon save, 2.28x vanilla, 455% process CPU. The last versions were each buying 10 to 20 ms, and the rest of the bar needed a different kind of change (overlapping phases, which is not exact). Features already written after 1.4.9 stay on their own branches for later.
- **Next, in order:** the stable package (the fixed feature set, no settings file), one unattended full run of it from the first year to the last year our benches cover, the stable release on GitHub, then maintainability (documentation, inline comments, a guide and tools for porting to a new game build).
- **The release waits for self-location (owner, 2026-12-06).** "Let's hold on the release because this would be the release. We need to figure out ways to make porting for newer versions and hashes to be easier." On a game build whose hash we do not know, the extension finds every routine it needs by its reviewed bytes, identical apart from the parts that move when code is relocated. If every stable feature is found that way it starts them all; if any one is not, the whole extension stays off with the launch warning (all or nothing still holds). No fuzzy matching, and the executable on disk is never changed.

## How we may change the simulation
- AI empires may think less often (weekly or monthly). The player's empire stays daily. An empire that is really
  fighting reacts daily.
- Approximations for the AI are fine where they estimate what the exact calculation would give: trade, pop
  migration, pop growth, job allocation.
- **Never** replace simulation with flat modifiers or resource grants. That is mod work, not engine work.

## How we find speed
- **Take whole chunks off the main thread.** The other cores sit half idle while the main thread is pinned near 98%.
  Beyond cutting work, move entire processes to worker threads by the safe shapes in `docs/dev/PLAN.md`; never assume a
  core count.
- **The cap is the main thread.** At the fastest speed there is no frame or tick floor, and the main thread is about
  95% busy with or without us. Every millisecond of main-thread work per game day is the ceiling.
- **Latency budget** (`research/Latency Budget.md`). Each save has a budget: what a day would cost if every
  operation were O(1) in the size of the game, split by subsystem. Work towards the budget with the big levers: cut
  complexity, move work off the main thread, or both. Do not hunt dozens of half-millisecond wins.
- **Measure everything the engine does.** Every test reports where the main thread's time went, per subsystem, with
  and without us. Decisions follow the numbers, not hunches.
- **Every feature must pay for itself.** Each feature is surgery on the engine, redone at every game update. A
  feature that saves under 0.5 ms per game day in the late game is cut (safety guards are judged on what they
  prevent). Removal is confirmed with a short-burst test first. Fewer, bigger features beat many small ones.
- **Draw only what is seen.** What the GPU must draw in observer mode hardly changes between 2201 and 2377. If low
  graphics saves far more time late than early, the engine is preparing off-screen objects, and that is engine work to
  cut. The low/high, early/late graphics matrix in the bench answers this.
- **Enabled is not the same as working.** A feature that is on must show its work in the engine log. A feature that
  is on and does nothing is a defect.

## How we test
- **One canon save:** `BENCH_2368.sav`, the 4.6.1 observer game United Nations of Earth 25 at 2368.01.01 (sha256
  `9cfec2b53faf5325`), for everything. The owner's own game (BENCH_2377) was the first choice, but it was saved on 4.3.4 and
  4.6.1 refuses to load it.
- **One game year per run** (2368.01.01 to 2369.01.01), with 60 days of warm-up dropped. Many short runs, never long
  ones.
- **One fixed environment:**
  - low graphics, windowed 1600x900, vsync off;
  - the visual-only mods off, so the GPU is ruled out;
  - observer mode, fastest speed;
  - a quiet machine: nothing compiles or runs test suites during a timed run.
- **Every run gets a letter** and a row in the run index. The baseline is the extension in profile-only mode (every
  behaviour feature off, the measurement on), so both sides carry the same measuring cost.
- The measurement itself must cost almost nothing (under 0.5% of a late-game day), proven, or it skews every test.

## Versions
- Every build that reaches the game gets a patch number (`1.4.N`), its own tag, and a line in `docs/dev/VERSIONING.md`
  with its bench result. Nothing between releases is lost.

## All or nothing (2026-12-05)
- **The whole extension works, or none of it does.** Every feature together is the product; a partial set is never
  offered. If the game executable's hash is not one a build was made for, or any feature fails to install or verify
  at start-up, the player gets a warning at launch and the entire extension stays off. Players must never believe they
  are playing with it when they are not.
- **No settings file in the stable release.** The stable build ships with its full feature set fixed; there is
  nothing to switch on or off. Feature switches exist only in development builds, for testing.
- **No automatic updates.** When a game update changes the hash, the owner sees the warning and decides whether we
  revert or port. Nothing watches for updates on its own.
- **Stable releases come after 1.0.** Once the late game is close to 2.5x vanilla (true 1.0), every game version and
  hash we support gets its own stable GitHub release. No public release before that.

## How we work
- Deploy builds and push to the repository without asking. Never force-push, never rewrite history.
- Nothing may open a window on the owner's screen except the game during a test. Run everything hidden.
- Keep every claim honest: if a test was contaminated, or a number came from a different game, say so.
