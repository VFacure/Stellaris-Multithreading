# Backlog: the optimization plan

Owner's decisions, 2026-11-25:
- **Single-player only.** The mod refuses multiplayer. Cross-machine determinism and desync are not constraints.
  Within one game, results must still be correct: no races, no corruption, no crashes.
- **Every idea below is adopted.** Each row is one task. The Star assigns tasks to Caspar, Balthazar and Melchior
  (Opus) and fires the next unblocked task the moment a worker finishes, non-stop, until the list is done.
- **The AI runs on weekly updates.** Every AI empire updates weekly as a rule; monthly is fine where it fits.
  Only the player's own empire needs day-by-day precision. Owner: "The player doesn't care about if the
  calculations for the AI are correct down to a cent". What the player wants is a challenging AI, not exact AI
  arithmetic.
- **Engine side first; don't touch mod-editable files.** Never add or change files under `events/`, and stay out of
  `common/` and other script, `.txt` or `.yml` content that mods can edit, so game updates and other mods stay
  compatible. The only exception is `common/defines`, and only where an engine hook can't do the same job. Do
  everything else in the DLL. Task I3 at the end measures every non-engine file change and moves as many as
  possible into the engine.
- **No agent launches Stellaris or injects into it.** The owner live-tests. Each worker builds into its own folder,
  `build-<role>\`, and never into `build\` (the owner's test build) or `build-m51\`.

How a task is done: recover the routines on the installed 4.6.0 (`6b23d65a…`) into the build manifest, implement
behind its own feature bit, then write fixtures, differential or behavioural tests, and deliberate mutations that are
caught. Record the result in `SESSION_STATE.md` and in the task's research note. A research task is done when its note
in `research/` ranks the fixes by expected gain and risk.

Feature bits: Caspar 128–1024, Balthazar 2048–16384, Melchior 32768–262144. Later tasks take the next free bit in
their worker's range.

Status legend: **running** / **queued** / **blocked by X** / **done** / **owner** (waits for the owner).

## Line A: parallelising the engine (Caspar)

| ID | Task | Depends on | Status |
|---|---|---|---|
| A1 | Multiplayer refusal (DLL/injector), and the single-player decision recorded in `DECISIONS.md` and `Project Conception.md` | none | running (C-91) |
| A2 | Map the largest serial stretches of the daily and monthly tick; ranked list in `research/` | none | running (C-91) |
| A3 | Parallelise the top one or two serial stretches from A2 | A2 | running (C-91) |
| A4 | One AI empire per thread for daily and monthly country work | A2 | queued |
| A5 | Work ahead: compute the next day's independent work while today finishes | A3 | queued |
| A6 | Parallelise the next targets from A2's list, one task per target | A3 | queued |

## Line B: fleets and pathfinding (Balthazar)

| ID | Task | Depends on | Status |
|---|---|---|---|
| B1 | Fleet research: everything that scales with ship or fleet count, incl. logistics upkeep, the galaxy-changed flag, idle stationary fleets; `research/Fleet Performance.md` | none | running (B-23) |
| B2 | Implement the top fleet fixes from B1 | B1 | running (B-23) |
| B3 | Implement the remaining fleet fixes from B1, one task per fix | B2 | queued |
| B4 | Pathfinding table: incremental rebuild, or coalesce rebuilds to once per day | B1 | queued |
| B5 | Pathfinding off the main thread: a fleet waits a tick for its path | B4 | queued |

## Line C: less work, done less often (Melchior)

| ID | Task | Depends on | Status |
|---|---|---|---|
| C1 | Profiling kit for the owner: a step-by-step late-game session with feature 16 and `smt_sample.exe`, plus the analysis script that turns the capture into a hotspot list | none | queued |
| C2 | Defines-only quick wins: a plain companion mod that changes the game's tuning values (update intervals and similar), with no injection | none | queued |
| C3 | Weekly AI: every AI empire's planet economy, job reshuffles and country updates settle weekly (monthly where it fits) on cached values; the player stays daily | none | queued |
| C4 | Coalesce modifier recalculation: a planet or empire marked dirty many times in one day recalculates once | none | queued |
| C5 | Spread AI thinking: each AI empire evaluates on its own day | none | queued |
| C6 | Even coarser updates for empires the player has not met (monthly, scaled results), on top of C3's weekly AI | C3 | queued |
| C7 | Scripted events and triggers, engine side only (no event or script files edited): spread the periodic pulses across days and cache repeated trigger results within a day | none | queued |
| C8 | Cheaper approximate maths where exactness doesn't matter (AI scoring, threat, fleet power estimates) | none | queued |
| C9 | UI and rendering: throttle outliner, planet-view and tooltip refresh, and skip preparing off-screen systems (ghosting is acceptable) | none | queued |
| C10 | Autosave off the main thread | none | queued |
| C11 | Memory: reuse hot short-lived allocations through pools | none | queued |

## Integration (Star)

| ID | Task | Depends on | Status |
|---|---|---|---|
| I1 | Swap `build-m51\` in as `build\` after the owner's current test (details below) | owner's test | owner |
| I2 | Merge each finished line's build into one build for the owner's next live test, with one validation report | finished tasks | queued |
| I3 | Final audit: list every non-engine file the project changes (`.txt`, `.yml`, defines, companion mod) with what it does, then move as many as possible into the DLL | all other tasks | queued |

### I1 details (from M-51)

`build-m51\` carries all seven 4.6.0 features. Features 16 and 32 were added and pass standalone; the report is
`research\private\4_6_0_6b23d65a\validation_build-m51.json`. `build\` holds the binaries the owner is live-testing for
features 1, 2, 4, 8 and 64, so it was not touched. Once that test ends and no Stellaris process is running:

1. Back up `build\` as the one rollback, then make `build-m51\` the new `build\`.
2. Rename the report to `validation.json`, keeping the old one with the rollback.
3. Rewrite TESTING.md's "Features 16 and 32" section and the README's 4.6.0 row so they no longer mention `build-m51\`.

Done when `build\stellaris_mt.dll` hashes to the DLL named in `validation.json`, and the docs name one build folder.
