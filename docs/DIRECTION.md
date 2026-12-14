# Direction

What the project is for, and the decisions that stand. Read this before you decide anything. If it doesn't cover your
choice, pick what serves these goals and say which line you followed. The order of work and the rules for moving work
off the main thread are in [docs/dev/PLAN.md](dev/PLAN.md).

## The mission

- A drop-in speed-up for single-player Stellaris that costs the player nothing. It has to work with well-maintained
  mods, sometimes hundreds of them. I never ask players to drop mods.
- Engine only:
  - the mod is the `winmm.dll` loader and `stellaris_mt.dll` (development builds add `stellaris_mt.ini`), nothing else;
  - no scripts, events, defines, localisation or mod files;
  - define tuning happens in memory, after the game loads.
- Single player only. Multiplayer is refused, so desyncs are not my problem.

## What success means (2026-12-04)

- Late game at least 1.5x vanilla. On the same save, the mod's ms per game day must be at most 2/3 of vanilla's: 300
  ms vanilla means 200 ms with the mod. The early game doesn't count, because vanilla is already fast there. Gains of 8-12%
  aren't success; aim for 50% and more.
- Never fall below the best result already reached. Going back to an older build is not an answer.
- Two things matter more than speed:
  1. Difficulty. The AI keeps a strong military and a strong economy. Every change to the simulation must leave the
     AI's economy, pops, fleets and wars unchanged within noise. Every run records the AI-health figures (economy,
     pops, planets and systems, wars and diplomacy, fleet sizes and ship classes, battle outcomes) and compares them
     with the vanilla run; the checklist and tools are in `research/private/night_2026-12-04/AI_HEALTH_KPIS.md`.
     Slightly fewer alliance breakups and somewhat smaller fleets are an acceptable price for the speed.
  2. The player's experience. No stutter, smooth play. The known pains are hitches when selecting fleets, when fleets
     come into view (or clicking any fleet in the outliner), when switching between the system, planet and galaxy
     views (worst from planet to galaxy), and when clicking a planet from inside the system view. A hitch of about
     10 seconds at a yearly or big event is acceptable. What the player sees is never made to look worse for speed.

## The finish line for 1.0 (2026-12-05)

- The bar for 1.0 is 2.5x vanilla in the late game, or 500% whole-process CPU on the canon save, whichever comes
  first. Reaching it doesn't end the work: every feature already planned by then still gets built and benched, to see
  how far it goes, and the best build after the last of them is the stable version. If the bar is never reached, keep
  finding new features until it is. Until then, run as many short benches and try as many paths as the work needs.
- Then one full run of the stable version: a whole game from its first year to the last year the benches cover,
  timing every year, to check it runs to the end and how long it takes. It starts without asking.
- Then the stable release, on GitHub, for each game version and hash I support (see [All or nothing](#all-or-nothing)).
- Then maintainability comes first: documentation, inline comments where the engine surgery isn't obvious, and
  anything that makes the next game update cheaper to port.

## Feature work is closed (2026-12-06)

- I closed feature work on 2026-12-06, with the feature set 1.0 ships: 299.2 ms a game day on the canon save,
  2.28x vanilla, 455% process CPU. The last development builds were each buying 10 to 20 ms, and the rest of the bar
  needed a different kind of change (overlapping phases, which isn't exact). Features written after that stay on their
  own branches for later.
- Next, in order: the stable package (the fixed feature set, no settings file), one unattended full run of it from the
  first year to the last year the benches cover, the stable release on GitHub, then maintainability (documentation,
  inline comments, and a guide and tools for porting to a new game build).
- The release waits for self-location (2026-12-06): "Let's hold on the release because this would be the
  release. We need to figure out ways to make porting for newer versions and hashes to be easier." Self-location
  means: on a game build whose hash it doesn't know, the mod finds every routine it needs by its reviewed bytes, which
  must match exactly apart from the parts that change when code moves. If every stable feature is found, it starts
  them all. If any one isn't, the whole mod stays off with the launch warning, so all or nothing still holds. No fuzzy
  matching, and the executable on disk is never changed.

## How the mod may change the simulation

- AI empires may think less often (weekly or monthly). The player's empire stays daily. An empire that's really
  fighting reacts daily.
- AI approximations are fine where they estimate what the exact calculation would give: trade, pop migration, pop
  growth, job allocation.
- Never replace simulation with flat modifiers or resource grants. That's mod work, not engine work.

## How to find speed

- Take whole chunks off the main thread. The other cores sit half idle while the main thread is pinned near 98%.
  Beyond cutting work, move entire processes to worker threads, using the safe shapes in
  [docs/dev/PLAN.md](dev/PLAN.md). Never assume a core count.
- The main thread is the cap. At the fastest speed there's no frame or tick floor, and the main thread is about 95%
  busy with or without the mod. Every millisecond of main-thread work per game day counts.
- Work to a latency budget ([research/Latency Budget.md](../research/Latency%20Budget.md)). Each save has one: what a
  day would cost if every operation were O(1) in the size of the game, split by subsystem. Close the gap with the big
  levers: cut complexity, move work off the main thread, or both. Don't hunt dozens of half-millisecond wins.
- Measure everything the engine does. Every test reports where the main thread's time went, per subsystem, with and
  without the mod. Decisions follow the numbers, not hunches.
- Every feature must pay for itself. Each one is surgery on the engine, redone at every game update. A feature that
  saves under 0.5 ms per late-game day is cut (safety guards are judged on what they prevent). Confirm a removal with
  a short test first. Fewer, bigger features beat many small ones.
- Draw only what's seen. What the GPU draws in observer mode hardly changes between 2201 and 2377. If low graphics
  saves far more time late than early, the engine is preparing off-screen objects, and cutting that is engine work.
  The bench's low/high, early/late graphics matrix answers this.
- On isn't the same as working. A feature that's on must show its work in the engine log. A feature that's on and
  does nothing is a bug.

## How to test

- One canon save for everything: `BENCH_2368.sav`, the 4.6.1 observer game United Nations of Earth 25 at 2368.01.01
  (sha256 `9cfec2b53faf5325`). My own game (BENCH_2377) was the first choice, but it was saved on 4.3.4 and
  4.6.1 won't load it.
- One game year per run (2368.01.01 to 2369.01.01), dropping 60 days of warm-up. Many short runs, never long ones.
- One fixed setup:
  - low graphics, windowed 1600x900, vsync off;
  - visual-only mods off, so the GPU is ruled out;
  - observer mode, fastest speed;
  - a quiet machine: nothing compiles or runs test suites during a timed run.
- Every run gets a letter and a row in the run index. The baseline is the mod in profile-only mode (every behaviour
  feature off, measurement on), so both sides pay the same measuring cost.
- The measurement itself must cost almost nothing (under 0.5% of a late-game day), and that has to be proven, or it
  skews every test.

## Versions

- Every build that reaches the game gets a patch number (`1.0.N`), its own tag, and a line with its bench result in
  [docs/dev/VERSIONING.md](dev/VERSIONING.md). Nothing between releases gets lost.

## All or nothing

Decided 2026-12-05.

- The whole mod works, or none of it does. All the features together are the product, and I never offer a partial set.
  If the game executable's hash isn't one a build was made for, or any feature fails to install or verify at start-up,
  the player gets a warning at launch and the whole mod stays off. Players must never think they're playing with it
  when they aren't.
- No settings file in the stable release. Its feature set is fixed, with nothing to switch on or off. Feature switches
  exist only in development builds, for testing.
- No automatic updates. When a game update changes the hash, I see the warning and decide whether to revert or
  port. Nothing watches for updates on its own.
- Stable releases come after 1.0. Once the late game is close to 2.5x vanilla (true 1.0), every game version and hash
  I support gets its own stable GitHub release. No public release before that.

## How to work

- Deploy builds and push to the repository without asking. Never force-push, never rewrite history.
- Nothing may open a window on my screen except the game during a test. Run everything hidden.
- Keep every claim honest: if a test was contaminated, or a number came from a different game, say so.
