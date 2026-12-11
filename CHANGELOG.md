# Changelog

Every version's number, commit and bench result, and the numbering rule, are in `docs/dev/VERSIONING.md`.

## 1.0 (2026-12-11): the stable release

**In short.** 1.0 is the stable release: the 82 features of 1.4.9, unchanged (a game day 2.28 times faster than
vanilla on the project's benchmark), in one package for Stellaris 4.6.1 and 4.6.0, with no settings file. New since
1.4.9: every start writes a report the player can send us; on a game build no release knows, the stable set starts
when it finds every routine it needs, byte for byte; one command ports the extension to a new game build; and the
repository takes ports from contributors and their coding agents. Code that never shipped is removed.
It is a new build with new files: the earlier 1.0 of 2026-12-01, further down, is a different release, and the
loader starts only a DLL of its own version, so always replace both DLLs together.

- **The features of 1.4.9, unchanged.** The same fixed set of 82 features (`FEATURES.md`, the Stable column), each
  described in 1.4.9's entry and the ones before it. Either all of them start or none does, and the release's
  loader reads no `stellaris_mt.ini`. The speed is 1.4.9's: 299.2 ms a game day against vanilla's 681.5 on
  BENCH_2368.
- **Ports from contributors.** `CONTRIBUTING.md` says how anyone ports the extension to their own Stellaris version,
  by hand or with a coding agent, and opens a pull request; `docs/PORTING_FOR_AGENTS.md` is the brief an agent reads
  first. A pull request checklist and two issue forms (an unsupported version, a bug) ask for
  `stellaris_mt_start.txt`. We verify every port on its game version before a release covers it.
- **The repository's front page.** `README.md` is a short page: what it does, the speed, the supported builds by
  store and platform, how to port your own version, install and reporting. The maintainers' guides moved to
  `docs/dev/`, indexed in `docs/README.md`, and the player's guide is `docs/RELEASE_README.md`. `AI_DISCLOSURE.md`
  says how the project uses AI.
- **The start report.** At every start the loader writes `stellaris_mt_start.txt` in the game folder and shows it in
  a console window of its own: closing it never closes the game, and it does not take the focus. It names
  - the game's version and `stellaris.exe`'s SHA-256, the mod's version and `stellaris_mt.dll`'s SHA-256;
  - every feature with its state: located (by the release or found by itself) and injected, or not, with the
    routine and the reason;
  - the verdict: ON with every feature, or OFF.

  When the game version is not covered yet, or a supported version did not start whole, it asks the player to send
  the file through the project's GitHub issue forms, and it points an AI agent to `docs/PORTING_FOR_AGENTS.md` and
  `CONTRIBUTING.md`. It holds no path and no user name.
- **Self-location.** On a `stellaris.exe` no release knows (a game patch), the stable set no longer turns off at
  once. The DLL looks for every routine, call site and global the stable features need, and starts them only when
  every one is found with the reviewed build's bytes:
  - only the parts that say where something is may differ, and two proven ones: a thread-local slot offset, and a
    source line passed to the engine's own diagnostics;
  - if any one is not found, nothing starts: the player sees the usual "this version of the game is not supported"
    warning, and the start report names each feature not found, its routine and why;
  - no fuzzy matching, no partial set, nothing downloaded and nothing written beside the game; the search takes
    under a second at start.
- **One command ports to a new game build.** `tools\port.py <stellaris.exe>` writes the new build's manifest and
  adapter for every feature it can port (by self-location; with `--old-exe`, the porter as well), runs the
  fixtures, and lists every other feature in `PORT_REPORT.md` as NEEDS REVIEW, with the routine, the first changed
  offset and the old and new code side by side. It never copies the executable and writes nothing outside the
  repository.
  - A feature it cannot port is left off with every feature that needs it, and the manifest keeps only the
    sections the remaining features read (the adapter generator's own rules, `trim` in
    `tools\generate_build_adapters.py`), so a partial port still ends with adapters and fixtures; the whole draft
    is kept in `research\private\<id>\draft_manifest.json` for the review.
  - It applies the build's `review.json` and can be run again after each review decision.
- **The suite's whole-start test needs no private files.** `smt_settings <id> <file> --bench` writes the
  benchmark's settings (the release set and the features held back for evidence or profiling) for any build, and
  the test starts them from there, so a contributor's suite runs it too.
- **One stable package for every supported build.** `tools\package_release.ps1 -Stable` makes one set of files for
  every game build with a stable set (Stellaris 4.6.1 and 4.6.0 today), read from the build adapters; the extension
  tells the builds apart by the game's SHA-256. It packages only a DLL that passed the suite on each of them, and the
  package's readme names them all.
- **Features removed.** Each one was never on in a release, and its bit and name are retired. A settings file that
  names one still reads; the name is ignored.
  - `ai_item_order`: the bench measured no gain.
  - `combat_capture`: a logging diagnostic, and the most work to port at each game update (316 call sites per build).
  - `pool_wake_tree`: the bench measured no gain.
  - `lod_cold_regions`: never on; its A/B never ran.
  - The country split: `research_split`, `piece_research`, `piece_projects`, `piece_diplomacy`, `piece_detection`
    and `ships_monthly`, with the safety net, the per-country random streams and the split enablers they ran on.
- **What else goes with them.**
  - The settings file's pre-1.4 reset, and the installer's line about it: they only ever covered three of these.
  - The DLL's three profile exports for the removed counts.
- **What stays.**
  - The write watch (`country_write_watch`), because its save mode is the evidence for the save split's parallel
    sections.
  - The sitting's go, which now judges only the save sections.

## 1.4.9 (2026-12-06): the stable set

**In short.** 1.4.9 is the last good build of the 1.4 line, with one fixed set of 82 features and no settings file.
1.0 releases that set.

- **Speed.** On the project's benchmark (BENCH_2368: a 400-star observer game on Stellaris 4.6.1 at 2368, 52 gameplay
  mods, one game year at the fastest speed), a game day takes 299.2 ms against vanilla's 681.5: **2.28x faster**. The
  game keeps 455% of the CPU busy. On the same window as 1.4.8 it is 4.1% faster, with the micro update 8 ms a day
  lower. The AI empires' health is unchanged. Every version's figure is in `docs/dev/VERSIONING.md`.
- **One fixed set of 82 features**, the set that benchmark ran, for Stellaris 4.6.1 and 4.6.0 (`FEATURES.md`, the
  Stable column). The measuring and logging tools (`phase_clock`, `script_watch`) are not in it, nor the features the
  benchmark left off (`research_split`, `piece_projects`, `piece_diplomacy`, `ai_item_order`, `pool_wake_tree`).
- **No settings file.** The release holds `winmm.dll`, `stellaris_mt.dll`, `RELEASE_README.md` and `SHA256SUMS`. Its
  loader reads no `stellaris_mt.ini`; one left by an earlier version can be deleted. The fleet ceiling (4,000 naval
  capacity), the map's 10 frames a second while the game runs and the three tuned engine settings are fixed in it.
- **All or nothing**, as since 1.4.6: either all 82 start or none does, and a warning at launch says why.
- **What 1.4.9 adds to 1.4.8** (each has its entry below): strike craft sines in a fixed-point series (`fixed_sine`);
  the AI's megastructure placement scores on the worker pool (`mega_scores`); read-ahead in the strike craft and ship
  loops (`strike_craft_prefetch`, `daily_ship_prefetch`); the micro update's combat map without empty probes or copies
  (`combat_map_lean`); and a failed start now names the feature that failed. Tested and left off: the worker pool
  waking as a tree (`pool_wake_tree`), which gained nothing.
- **Player pages rewritten for the stable release** (`README.md`, `RELEASE_README.md`): install, update and uninstall,
  what the launch warning means, how to report a problem on the project's GitHub Issues, and what the fixed settings
  change.

## 1.4 (2026-12-02)

**In short.** 1.4 makes big modded games cheaper to run without changing what the game computes:
- modifier lookups check four modifiers at a time (`modifier_scan`);
- the integer square roots in ship movement come from the processor (`isqrt_exact`);
- each ship's upkeep tables reuse their result when the inputs repeat (`resource_table_memo`).

All three are exact: the numbers are the engine's.
- **Defaults.** 1.4 adds to 1.3: everything 1.3 ran stays on, and 1.4's own additions start on. Only the three
  split pieces `piece_projects`, `research_split` and `piece_diplomacy` start off (below).
- **The fleet ceiling stays on at 4,000 naval capacity.** It binds the player too. `naval_capacity = 0` under
  `[fleet_ceiling]` in `stellaris_mt.ini` turns it off.
- **Any feature can be turned off with one line** under `[features]` in `stellaris_mt.ini`, for example
  `fleet_hibernate = off`. Restart the game after a change.

- **AI empires at war weigh their decisions on their planning days (`ai_decisions_weekly`, on by default).** The AI's
  decision planner scores every decision on every planet of the empire and enacts at most one; an empire at war ran it
  every day. It now runs on the days an empire at peace plans: its weekday, or its day of the month when it has not
  met a human (every AI in observer play). It was the largest script cost on the canon save's main thread, about 9 ms
  of a 491 ms day; the estimated saving there is about 8 ms a day, and about 5 ms in a player's game. Your empire is
  unchanged. Where script time goes on that save, and why the other script costs have no exact cache:
  `research/Script Time on BENCH_2368.md`.

- **Work can leave the main thread through one framework (`src/offload.hpp`).** It runs a piece of work on the idle
  cores by one of three shapes, checks it against the serial run, and falls back to the engine's own path, with a
  log line, when a check fails or the machine gains nothing. `research/Offload Framework.md` holds the guide and the
  ranked list of what to move next.
- **The first use: strike craft and missile speeds (`strike_craft_speed`, on by default).** On the canon late-game
  save one serial loop over every strike craft and missile is about a fifth of the main thread. Each craft's top
  speed is now computed on the worker threads before that loop, and the loop reads it from a table. The speeds are
  the engine's own: the first passes, and one in 64 after them, let the engine compute and compare. On its bench
  year the game day fell from 443 ms to 404 ms, and no speed differed. `strike_craft_speed = off` under `[features]`
  turns it off.
- **Strike craft speeds stay on the workers through a battle.** Once one craft had hit its target, or one had been
  removed, the engine computed every speed for the rest of that pass, in case the hit had changed a ship: about 8% of
  the bench year's speeds, and up to a third of them in a month of battles. All 22 million of those equalled the workers'
  speeds, so they come from the table now. One such craft in 16 is still left to the engine and compared. The first
  one that differs brings the old rule back for the rest of the session, with a line in the log.
- **Ships out of combat without a hangar skip a step that does nothing (`ship_step_skip`, off by default).** Every
  sub-tick the game visits every ship in one serial loop and walks its parts, to fire weapons and refill hangars.
  For a ship that is not fighting and carries no hangar that walk changes nothing, but each part it reads is a
  memory wait: about 6 ms of the day on the canon late-game save. The worker threads now make the walk before the
  loop, and the loop skips those ships; a fleet that enters combat during the loop is read again first. The first
  passes, and one in 64 after them, let the engine run every step and compare. It starts off until its first bench;
  `ship_step_skip = on` under `[features]` turns it on.
- **Fleets whose auras did not change skip the aura apply (`aura_apply_skip`, off by default).** After the engine
  computes every fleet's auras on its workers, a serial loop hashes each fleet's aura lists and stores the result,
  and does more only when something changed; most sub-ticks nothing has. The worker threads now make that
  comparison before the loop, with the engine's own hash, and the loop skips the fleets that match: about 3 ms of
  the day on the canon late-game save. The first passes, and one in 64 after them, let the engine run every apply
  and compare. It starts off until its first bench; `aura_apply_skip = on` under `[features]` turns it on.
- **Strike craft with nothing to do skip their update (`strike_craft_skip`, on by default).** The strike craft loop
  looks each craft up, tests its flags and calls its update: three memory waits on the main thread, about 28 ms of
  the day on the canon late-game save with 1.4.4. For most craft the update only adds a step of speed and returns:
  the target is gone, the craft is still speeding up, or the target is out of range. The worker threads now decide
  that for every craft beside its top speed, and the loop skips those craft after storing their new speed. A craft
  is decided only when every piece of code its update would run is proven to change nothing, and from the first
  craft the engine handles in a pass, the rest of that pass is the engine's. The first passes, and one in 64 after
  them, let the engine run every update and compare. It needs `strike_craft_speed`. On its bench year (1.4.6) it
  skipped 294 million craft, 8,036 passes of them whole, and none differed; `strike_craft_skip = off` under
  `[features]` turns it off.

- **A pass of strike craft that all have nothing to do is skipped whole.** On its bench the skip took 11.7 million craft a
  month with none differing, but saved under 1 ms a day: the check at the head of the loop, made for each craft,
  cost about what a skipped craft saved. When every craft of a pass has nothing to do, as in most passes of that
  bench, their new speeds are now stored in one short loop and the manager's loop is not entered at all.

- **Strike craft turn without counting their turns (`strike_angle_wrap`, off by default).** Each micro update, every
  strike craft's movement opens by wrapping the angle to its new direction into half a turn either way, and the engine
  does it by taking away or adding a whole turn in a loop, once per turn the craft's heading holds. Headings are never
  wrapped back, so on the canon late-game save those loops were about a third of the strike craft pass on the worker
  threads, which the main thread waits for. The number of turns is now found with one multiplication, written over the
  loops' own bytes at start-up. The result is the engine's for every value: the test runs the engine's loop and the new
  code side by side on every value within four turns of zero, at every turn boundary up to 2,000 turns and on millions
  of random values. It starts off until its first bench; `strike_angle_wrap = on` under `[features]` turns it on.

- **The engine's sine no longer divides (`fixed_sine`, off by default).** The game's fixed-point sine and cosine, used
  by strike craft and ship movement among others, add up three terms of a series, and the engine divides each term by
  its factorial with a 64-bit division: 40 to 90 cycles on the processors of the Skylake family, three times a call. On
  the canon late-game save the sine was about as large as the strike craft angle wrap on the worker threads. Its body
  is now written again with the divisions by 6 and 120 done by a multiplication, keeping the engine's own
  multiplications, so everything it leaves behind, down to the processor's registers and flags, is the engine's. The
  test runs the engine's routine and the new one side by side on more than seven million values and compares all of
  it. It starts off until its first bench; `fixed_sine = on` under `[features]` turns it on.

- **`strike_angle_wrap = on` no longer stops the whole extension.** Its install checked the strike craft body against
  the reviewed bytes after `isqrt_exact` had already rewritten a square root loop inside that body, found it changed,
  and the extension started with nothing on (status 4, hook error). The check now reads the body beneath the
  extension's own patches, as the subsystem clock does, and the feature's test writes the square root's jump into
  the body first, as the game has it.

- **The micro update's two fleet loops ask for each fleet's memory ahead (`fleet_prefetch`, on by default).** Ten
  times a game day, the movement loop and the loop that steps every fleet visit each of the 2,634 fleets of the
  canon late-game save in turn on the main thread, and mostly wait for its memory: about 5 ms of the day in the
  movement loop alone, most of it on fleets that are not moving. Their calls now pass through a small relay that asks
  for the memory the engine will read a few fleets later and then hands the call over unchanged, so both loops
  compute exactly what they did. Handing these fleets to the worker threads would not be exact: a fleet arriving in
  a system runs the game's on-actions in the middle of the loop, and those can change any later fleet. On its bench
  year (1.4.6) it read 41 million fleets ahead; `fleet_prefetch = off` under `[features]` turns it off.
- **The research options are checked on the worker threads (`tech_scan`, off by default).** When research
  completes, an empire draws new research options: the game walks every tech of the area and checks whether the
  empire may research it (its `potential` script, the queue, the prerequisites and the previous tier), one tech after
  another on the main thread, about 3 to 4 ms of the day on the canon late-game save. Those checks only read the game,
  and the engine's own AI already runs them on its worker threads. They are now computed on the worker threads before
  the walk, and the walk takes each answer. The weights and the draw of the new options stay the game's, with its own
  random numbers. The first walks, and one in 32 after them, let the engine check every tech itself and compare. It
  starts off until its first bench; `tech_scan = on` under `[features]` turns it on.
- **The monthly colony pass stays as it is.** The engine already computes each colony's month on its worker threads;
  what is left on the main thread applies it, colony after colony, and each step reads what the step before it wrote
  (`research/Offload Framework.md`, *Item 8, decoded*).
- **The engine's low-priority workers stay as they are.** They write autosaves and build the map's border textures,
  and on the canon save the main thread never waits for them, so growing them as `engine_task_threads` grows the
  main group would gain nothing (`research/Offload Framework.md`, *Other pools sized from the cores*).

- **Carriers out of combat refill their hangars from the worker threads (`hangar_refill`, off by default).** Ten
  times a game day every ship with hangars refills them on the main thread: for each hangar the game reads the
  ship's modifiers twice, about 2 to 3 ms of the day on the canon late-game save. For a ship out of combat that
  refill is all its update does, so the worker threads now run the game's own refill on a copy of each hangar
  while they check the ships for `ship_step_skip`, and the main thread stores the two values. A fleet that enters
  combat keeps the game's own update. The first passes, and one in 64 after them, let the game refill and compare.
  It needs `ship_step_skip` and starts off until its first bench; `hangar_refill = on` under `[features]` turns it on.

- **The fleet and ship loops wait less on memory (`micro_prefetch`, off by default).** Ten times a game day the
  game walks every fleet to update its engagements, every ship id to list the ships alive, and every ship to count
  its timers and run its step, on the main thread. Most of that time is spent waiting for each fleet's and ship's
  data to arrive from memory: about 10 ms of a 343 ms day on the canon late-game save. The extension now asks for
  the data of the fleets and ships a few places ahead, so it has arrived when the game reads it, as
  `fleet_prefetch` does for two other loops. Nothing the game computes changes. The ship loop's part needs
  `ship_step_skip`. It starts off until its first bench; `micro_prefetch = on` under `[features]` turns it on.
- **A start that fails says why.** When the extension cannot start (a hook it cannot place, game code that differs
  from the version it was made for), `stellaris_mt.log` now names what failed (a hook, a patch or a code check),
  where in the game's code, why, and the features whose code it is, before the line that gives the status. The
  test suites also start every feature of the latest bench settings at once on each supported game version's own
  executable, so two features that clash fail the tests instead of the game; 1.4.7's first bench met one such clash
  in the game (`strike_angle_wrap` checked the strike craft code after `isqrt_exact` had written into it).
- **Fleets in combat hand their missiles the combat map's own data (`combat_map_lean`, off by default).** Ten times a
  game day the game looks every fleet up in a map of the fleets in combat, then copies what it finds before its
  missiles use it. The extension now answers "not in combat" from its own record of what went into the map, without
  searching, and lets a fleet in combat read the map's data in place instead of a copy: about 2 ms of a 343 ms day on
  the canon late-game save. Nothing the game computes changes. It needs `combat_skip_empty`; `combat_map_lean = on`
  under `[features]` turns it on.
- **The daily ship update waits less on memory (`daily_ship_prefetch`, off by default).** Once a game day the game
  walks every ship and updates it; most of that time is spent waiting for the ship's, its fleet's and its empire's
  data. The extension now asks for that data a few ships ahead: about 1.5 ms of the day. Nothing the game computes
  changes. `daily_ship_prefetch = on` under `[features]` turns it on.
- **The main thread can wake two helper threads instead of all of them (`pool_wake_tree`, off by default).** Each
  time the extension hands work to its helper threads, the main thread wakes every sleeping helper one by one:
  about 4.6 ms of a 333 ms day on the canon late-game save, though the helpers already awake take on most of the
  work it could not do meanwhile. With this on it wakes two, and each helper that wakes to work still waiting wakes
  two more, so the main thread makes two wake calls a pass instead of one per helper (seven on an eight-thread
  machine). The helpers woken second-hand start a little later, so whether it saves time overall is for the
  benchmark to show. Nothing the game computes changes: every piece of work runs exactly once, and the main thread
  still waits for all of it. `pool_wake_tree = on` under `[features]` turns it on.
- **The strike craft pass waits less on memory (`strike_craft_prefetch`, off by default).** Ten times a game day every
  engine thread looks each strike craft and its ship up before updating it. Those lookups waited about 17 ms of the
  threads' time a game day on the canon late-game save, about 1 to 2 ms of the day. The extension now asks for that
  data a few craft ahead. Nothing the game computes changes. `strike_craft_prefetch = on` under `[features]` turns it
  on.
- **A rule asked inside another rule stays remembered.** The AI's caches for game rules, weights and scripted
  triggers lost one of the two answers when the inner one landed in the same slot as the outer one; both are now
  kept. Two tests that failed now and then for reasons of their own (this, and a path cache count that depended on
  where memory was placed) now fail only on a real fault.

- **All or nothing: the extension runs whole, or not at all, and says so.** On a game version it was not made for, or
  when any feature it was asked to start cannot start (a prerequisite off, a processor without the instructions one
  needs, the clock unable to place its spans), nothing of it stays on: every patch already written goes back before
  any hook is enabled, and the player sees one warning at launch saying the extension is off and why. A missing or
  mismatched file, or a settings file that cannot be read, warns the same way. Before, the game ran with whatever
  subset started, and a player could believe the extension was on when it was not.
- **A stable build reads no settings file.** `tools/build.ps1 -Stable` builds the loader that starts the fixed set
  of the game's build (each build manifest's `stable` list: the canon bench's settings of run I, less the features cut
  since) and ignores any `stellaris_mt.ini`; development builds keep the file for benches and tests.

- **The engine's own parallel passes can use every hardware thread (`engine_task_threads`, on by default).** The
  engine sizes its worker pool from the processor's physical cores, so on a processor with two threads per core half
  of them never take part in its parallel passes: 4 of 8 threads on the reference machine. More than half of the
  main thread's day on the canon late-game save is its share of those passes. With this on, right after the engine
  starts its pool, its worker group grows to the hardware threads less one, through the engine's own resize (the
  one its `Threading.TaskThreadCount` console command uses). The passes split the same work into more tasks and
  give the same results, as multiplayer between machines with different processors requires. On its bench year the
  game day fell from 421 ms to 348 ms (1.96 times vanilla's speed), every part of the day was cheaper, and the AI
  stayed as strong as in vanilla, so it is on by default. A machine with four hardware threads or fewer keeps the
  engine's own count, because the engine already starts at least three workers there. `engine_task_threads = off`
  under `[features]` turns it off.

- **The ship designer's component weights can be computed on the idle cores (`component_weights`, off until its
  bench).** When an AI designs ships, and when any country finishes a research, the game ranks every candidate
  component for each slot by its `ai_weight`: script triggers and factors from the game and its mods. On the canon
  save that search holds 4 to 14 ms of the main thread a game day, in bursts. With this on, the weights are computed
  on the worker pool right before the search's loop, and the loop takes them from there. The choices stay the
  engine's: the first searches, and one in 32 after them, let the engine compute every weight and compare, and any
  difference turns the feature off for the session with a line in `stellaris_mt.log`. On its bench year (1.4.6) it
  took no weight from its workers: 7 searches ran on them, all equal to the engine's, and the other 24,367 ran on
  another thread or were not offloaded. So it stays off; `component_weights = on` under `[features]` turns it on.
- **A strike craft pass skipped whole stores its craft's new speeds on the worker pool.** On the 1.4.7 bench the
  lean passes moved the strike craft results' writes to the workers, and the one loop that then stored every craft's
  new speed on the main thread found none of those lines in its cache: about 19 ms of the main thread a game day.
  The stores now run on the worker pool; each still goes to its own craft, and the pass ends only after all of them.
- **The AI's items can start costliest first (`ai_item_order`, off until its bench).** Once a tick the engine
  runs every country's AI on the worker threads, one country per claim, in the list's order, and the phase ends
  when the last one ends. On the canon save that was 38 ms a game day, and the main thread spent about 27 of it
  waiting for one long item: a large empire planning on its own weekday (twice a week the phase took 61 and 88 ms,
  the other days 19 to 27). With this on, the engine gets a copy of the list ordered by each country's cost on the
  same weekday of an earlier week, so the long items start first. Every country's AI runs exactly once, as before;
  only the order the threads start them in changes. One day in four keeps the engine's order, and the log compares
  the two and names the longest items by country. `ai_item_order = on` under `[features]` turns it on.
- **The AI's megastructure placement searches can score their systems on the idle cores (`mega_scores`, off
  until its bench).** When an empire plans a megastructure for a construction ship, the game scores every system
  the ship can reach: is the megastructure possible there, can it be queued, and its `ai_weight`, all script from
  the game and its mods. That search is part of a large empire's weekly planning, the AI phase's longest item. With
  this on, every system's three answers are computed on the worker pool right before the search's loop, inside
  the empire's AI update, and the loop takes them from there. The random part and the choice stay the engine's,
  in the engine's order. The first 256 searches, and one in 32 after them, let the engine answer every ask and
  compare; any difference turns the feature off for the session with a line in `stellaris_mt.log` that says
  which answer differed and whether the AI caches explain it. `mega_scores = on` under `[features]` turns it on.
- **The component weights stay out of the AI's own update.** On their first bench (run M, 1.4.6) a weight computed
  on the worker pool differed from the main thread's on the seventh pass, and the feature turned itself off as
  designed: nothing it computed was used. The search had also run on the main thread inside the AI dispatcher,
  where the main thread takes some countries' AI while the engine's workers run the others, and where the AI
  caches answer on the main thread but not on the pool. A search inside a country's AI update is now the engine's,
  and the AI update's window is marked whenever the feature is on.
- **Offloaded passes cost the main thread less (`offload_lean`, off until its bench).** On the canon save the
  framework itself held about 40 ms of the main thread a game day: each pass zeroed a buffer of every result,
  then copied each result into place, one by one, on the main thread, and was woken once per finishing worker.
  With this on, a site whose results each belong to one slot (the strike craft speeds and the designer's weights)
  lets the workers put them in place, and the main thread waits for the last worker by spinning briefly before it
  sleeps, woken once. The results are the same; checked passes run as before. `offload_lean = on` under
  `[features]` turns it on.
- **The engine's parallel passes can hand out their items in finer chunks (`pass_grain`, on by default).**
  Each pass hands out its items to the threads from one shared counter, in claims of one to seven per thread.
  In the strike craft pass that is 1,250 craft at a time, and on the canon save the main thread waited 28 ms a
  game day for the last claims. With this on, every pass proven to allow it gives each thread about 16 claims,
  234 craft each there. The items, the tasks and the results stay the engine's. One game day in four keeps the
  engine's own claims, and every 30 game days `stellaris_mt.log` shows the main thread's wait per pass on both
  kinds of day. That answers whether finer claims shorten the wait, or whether a busy machine taking a worker away
  is the cause. On its bench year (1.4.6) it made 50,254 passes finer; `pass_grain = off` under `[features]`
  turns it off.

- **The subsystem clock times the micro update with its offloads on.** The clock checks every routine it times
  against the reviewed code before it places a span. `ship_step_skip` writes two runs inside the micro update, so
  with it on the clock refused that routine and timed 19 of its 21 phases, leaving out half of the main thread.
  The clock now reads a routine beneath the bytes this extension wrote itself, whichever feature wrote them and in
  whatever order, and still refuses any byte it did not write. With every offload on it arms 20 of its 21 phases
  (`save` has no place for a span), and the start-up line counts the routines it read beneath our own patches.

- **Where the tick's own day goes.** The three daily helpers ranked next for an offload are the engine's own
  parallel passes, already on every engine thread; counting them right, the daily update holds about 15 ms a day of
  serial work on the canon save, spread thinly, and the main thread spends more than half its day inside engine
  passes. `research/Offload Framework.md`, *The tick's own day, decoded*.

- **The system view's planet icons (`planet_icon_resources`, off by default).** Every drawn frame, each planet icon
  of the shown system asks its planet for three tables: what each deposit yields, for every country. That is every
  deposit times every country, every frame: about 3 ms a game day on the canon save's system view, 12 ms with no
  frame cap. The tables are now computed on the worker threads before the icons' update loop, and each icon takes
  its planet's. They are the engine's own: the first passes, and one in 64 after them, let the engine compute and
  compare. Where the rest of the frame's time goes, and why the draw stays on the main thread:
  `research/Offload Framework.md`. It starts off until its first bench; `planet_icon_resources = on` under
  `[features]` turns it on.

- **Features that bought nothing are cut.** A bench year on the canon save with eleven features off ran as fast as
  with them on (427 against 443 ms a game day, inside the run-to-run noise), and each feature is work to redo at
  every game update. Eight are cut: `fleet_intel_cache` (it had no work on 4.6), `income_target_rounds`,
  `pop_jobs_single_pass`, `alloc_cache`, `pop_jobs_node_batch`, `flag_expiry_skip`, `opinion_cache` and
  `frame_day_batch`. The other three, `economic_batch`, `path_keep_days` and `research_cadence`, share code with
  features that stay, and remain until it is untangled. A settings file that still names a cut feature keeps
  working: the name is read and ignored, and the rest of the file is unchanged.

- **The log keeps the extension's start-up lines.** While the game started, the loader held `stellaris_mt.log` so
  that nothing else could write to it, and every line the extension wrote as it started was lost: which features
  installed or stayed off and why, the guards, the clock's phases, the first activity line. The loader now shares
  the file and only appends to it, so those lines are in the log again, between its settings and status lines.

- **Features see their real engine caller while the subsystem clock runs (`phase_clock`).** The clock times a
  routine a feature hooks by sending each of its engine calls through the clock's relay. The features that act only
  for chosen engine callers then saw the relay instead, and in every run with `phase_clock = on`:
  - `pulse_spread` moved AI empires' monthly and yearly pulses off the first of the month, then never fired them on
    the empire's own day, so those pulses were lost;
  - `path_day_cache` did nothing, nor did the player's `cursor_eta_throttle` and `route_line_throttle`.
  The relay now records the engine caller for its thread, and every feature reads its caller through
  `engine_caller`. With the clock off (the default) nothing changes.

- **Wars no longer switch off the weekly AI (`war_front_cadence`, on by default).**
  - **What the big-galaxy run showed.** With 1.4, an 800-star game with 63 mods ran about 32% faster per game day than
    without the extension from 2201 to 2249, and only 2% to 10% faster from 2255 to 2262. Wars spread, and every AI
    empire in any war went back to daily planning, daily job passes and daily ship updates. From 2250 to 2262, the
    planning days taken for a war grew from 5% to 25%.
  - **Now.** An AI empire at war stays daily only while the war reaches it: one of its fleets is in combat, one of its
    fleets is in the space of another empire at war (or such a fleet is in its space), either within the last 30
    days, or it joined a war in the last 30 days. Otherwise it keeps the rhythm of an empire at peace. One pass
    over the fleets a day decides it, for the planner, the job pass, the ship regen, idle fleets sleeping and the
    research cadence alike.
  - **The AI fights as before.** An empire whose fleet fights, or that meets another empire at war across a border,
    is daily from the next day; a war joined during the day makes it daily at once. A loaded game counts every
    war as just joined.
  - It changes the simulation, so it is its own setting: `war_front_cadence = off` keeps every empire at war daily.
  - Proof: `tests/war_front_test.cpp` (130 days of scripted wars, eight threads asking at once). Not yet run in the
    game.

- **The script watch names events, and sees past them (`script_watch`).**
  - Every report named its events "(unnamed)" on 4.6: the event's id is the engine's own string type, and the watch
    read it at the wrong place. Each event, and its mod, is named again.
  - Events are about 1% of a modded game's script time, so the report can add a sampled section: every millisecond a
    hidden thread notes which event, scripted trigger or on_action the main thread is in, and the report lists those
    with the most time per game day and the mods that define them (for an on_action, every mod that adds to it).
    Scripted effects still count inside their caller.
  - The sampled section is off by default (`sampled = 1` under `[script_watch]` turns it on): a test game with it on
    crashed with heap corruption under the Windows heap. A stress test of 13 threads under that heap found no damage
    from the sampler, and the watch now reads every name it reports through a guard, but it stays opt-in until a
    live game confirms it. Off, the watch is the events-only watch of 1.3.

- **A name the script watch reports is read from a copy.** To name a marked event, scripted trigger or on_action, the
  report checked that the object's memory was readable and then read the name in place. An object freed by another
  thread between the check and the read faulted: the stress test that frees its objects on 13 threads ended in an
  access violation about 1 run in 20, reading address 0 through a name pointer just cleared. The report now copies
  the name and its characters with a call that fails instead of faulting, and reads only the copies; it makes the
  same number of system calls as the check did.

- **Release defaults reviewed for risk.**
  - `piece_projects` is off by default: a race with the engine during new games. Run on our worker threads, the
    projects piece can end a situation, whose modifier changes reach a set the engine writes from other threads at
    the same time. Under the Windows heap that showed as heap corruption in new games (3 crashes in 6 starts with it
    on). It can still be turned on.
  - `research_split` and `piece_diplomacy` are off by default too:
    - **`research_split`:** no measurable gain. The game computes the research modifier only once a month, on one day
      for every empire, so there is little to split. It now runs only on that day (below).
    - **`piece_diplomacy`:** unproven against a race with the engine. Federation law votes reach the same engine path
      as the projects piece, and it showed no measurable gain either.

    Both can still be turned on.
  - **An upgrade applies these defaults too.** The installer keeps your earlier choices, but a settings file from
    before 1.4 named `piece_projects`, `piece_diplomacy` and `research_split` on. Upgrading from such a file now sets
    those three to their 1.4 default (off) and says so; turn one back on by hand if you want it.
  - **Everything else of 1.3 stays on.** `render_cap`, `define_tuning` and `mimalloc_heap` were on in 1.3 and stay on
    in 1.4, and `asset_read_ahead`, new in 1.4, starts on as well. An upgrade from 1.3 keeps them as your file had them.
  - **What happened to them during 1.4 testing.** Builds of 1.4 before its release turned these four off by default:
    `render_cap` because you see the capped frame rate, `define_tuning` because it changes the game for your empire too,
    for a gain that was estimated and never measured, and `asset_read_ahead` because its gain was not measured. That
    took away part of 1.3, which 1.4 is meant to build on, so all four are on again.
    - `mimalloc_heap` was turned off after one measurement on a 61-mod save from 2275: about 11% slower with it (376.5
      against 334.0 ms per game day, one run each). The engine bugs behind every load crash found so far had also
      shown up under it.
    - A large-galaxy test of that build (800 stars, 15 AI empires, 63 mods, 2200 to 2275) then ran only about 1.2
      times as fast as the game without the extension. An earlier test of 1.0, on another save, had measured about 1.7
      times.
    - `mimalloc_heap` is back on. The race guards below no longer depend on it either way.
  - **The engine race guards no longer depend on `mimalloc_heap`.** The trigger instance lock and the modifier link
    fix used to be installed only with it, so turning the allocator off also dropped them. A new modded game then
    corrupted the Windows heap (a double free in one of the engine's id sets). Both now install whatever the heap, and
    a test checks it.
    `stellaris_mt.log` shows them: a `race guards: installed` line at start, then a line every 30 game days with what
    they did (trigger instances built under the lock, modifier links cleared, id set end markers repaired).
  - The developer tools and the features still waiting for in-game evidence are no longer listed in the settings file
    (they stay available to testers who add them by hand).
  - `stellaris_mt_script.log` is rotated at 5 MB into `stellaris_mt_script.previous.log`, so it no longer grows without
    limit across sessions.
  - `fleet_ceiling` stays on: it only binds when a mod inflates AI economies.

- **Every feature shows its work in `stellaris_mt.log`.** A feature switched on is not proof that it does anything,
  so every 30 game days the log now has one `activity` line per active feature. Each line lists:
  - what the feature did: hits, skips, answers from memory, batches, items held;
  - what it saved nothing on: a cache miss, for example;
  - each chance it left to the engine, with the reason and its share.

  A window with no work reads `NO WORK`. A start line counts the active features, and a line names any active feature
  without a counter, so nothing can be silently idle.
  - **Hot paths stay fast.** On paths the engine calls millions of times a day, each thread counts in its own cache
    line, without a lock. The comparator, the string equality, the resource scaler, the two getters and the heap detours
    answer every call, so they are not counted per call. Each window checks instead that the game's routine still jumps
    to the extension.
  - **Code patches and defines.** Code patches report how many of their sites are in place, and `define_tuning` how many
    defines hold their tuned value.
  - **When the lines appear.** They ride on the race guards' 30-day clock (`map_end_guard`, on by default). With that
    guard off, the log says so once.
  - **Proof.** `tests/feature_activity_test.cpp`; three source mutations of the line writer are caught.
  - **The second word too.** Every second-word feature that is on by default has a line. Most read the totals the
    feature already kept: the fleet hibernation, the spam guard, the script watch, the scripted trigger and threat
    caches, the pulse spread, the fleet ceiling, the galaxy map skip, the save split and the resource memo. The frame
    batch, the map end guard and the texture read-ahead count their own work. The square root and the resource-amount
    fix report their patched sites in place, and the two modifier lookups that each window still jumps to the
    extension.

- **Two 1.3 features found idle on Stellaris 4.6, and the research split fixed.** In an 800-star test of 62 game years,
  two features showed no work in any 30-day window. The game's own code shows why
  (`research/Research Monthly and Fleet Intel.md`):
  - **`research_cadence`** holds an AI empire's research speed for up to a week. Stellaris 4.6 computes research only
    once a month, on one day for every empire, so a kept value is always a month old and is never reused.
  - **`fleet_intel_cache`** tables an intel lookup inside fleet automation searches. On 4.6 those searches use the
    game's own per-country map of known systems, and never call that lookup.
  - Both stay on as 1.3 had them. They change no result and cost nothing measurable.
  - **`research_split`** (off by default) ran its parallel pass every game day, though the game asks for research on
    one day a month. It now runs only on that day, for every AI empire, and has its own `activity` line.
    `tools/verify_research_cadence.py` reads that day from the game's instructions.

- **The save split says when it turns itself off (`save_split`).** The first save of each game session writes the
  parallel sections both ways and compares them. On any difference the split turns off until the game restarts, and
  until now it did so without a word. Now:
  - that first save always leaves a line: `save_split: verified: ...` or `save_split: OFF until the game restarts: ...`,
    with the number of sections that differed and the first one's name;
  - each kind of save the split cannot take (a binary writer, the save token table not yet built and so on) is logged
    once, with the reason;
  - the activity line counts the saves split, the sections written on the workers, and the saves it left alone.

- **The GUI caches count only their own chances (`fleet_power_cache`, `cursor_path_cache`).**
  - **What was wrong.** Their activity lines counted the AI's and the simulation's calls as chances left to the
    engine. In a large late game a working cache therefore read as 97 to 100% declined.
  - **Why those calls stay with the engine.** They were never the caches' to answer. The AI asks for fleet power with
    each ship's kept value, so the routine is a walk over the ship array. In a late-game capture it took about 0.1%
    of the busiest threads, and an exact answer would need the same walk.
  - **Now.** The lines count only the reviewed GUI sites' calls: answers kept, answers computed, and GUI calls the
    cache could not take (another thread, an unusual argument, no game date). With no fleet panel or cursor path on
    screen, as in observer play, a line reads `NO WORK` with nothing declined.

- **`ai_unmet_monthly` works in observer play.**
  - **What was wrong.** With no human-controlled country in the game, every AI counted as having met a human. In
    observer play the feature therefore never held a planning day: a large observer run logged 100% "met a human" in
    every 30-day window for 62 years.
  - **Now.** With nobody to meet, every AI counts as unmet, so an AI at peace plans on one day a month.
  - **A player's game is unchanged.** An AI with communications with a human plans weekly, one without plans monthly.
    `tests/ai_cadence_test.cpp` proves both through the engine's own relation routine.
  - **Observer timings.** An observer run now saves more on AI planning than a player's game, where empires that have
    met the player keep the week.

- **A per-subsystem clock for the bench (`phase_clock`, off by default).** Where the main thread's time goes, per game
  day and per phase of the engine's day.
  - **How.** Spans time each phase of the build's phase map: the tick, the AI, the daily update and its parts, the
    month, the year, the parallel jobs, the frame, the GUI and the draw. A span sits on the phase's entry, or on its
    call sites when a feature owns the entry.
  - **What it writes.** `stellaris_mt_clock.csv` beside the log: one row per game day with each phase's microseconds
    and calls, the time outside every phase, the main thread's wall and CPU time, its waiting, and the clock's own
    cost. A line every 30 days goes in `stellaris_mt.log`.
  - **Exact and cheap.** A day's phases, outside time and clock time add up to its wall time exactly. A span costs
    about 41 ns, about 0.1% of a 300 ms late-game day.
  - **Turning it on.** `phase_clock = on` under `[features]`, or `profile_only = on` for the bench baseline.
  - **The reader.** `tools/subsystem_clock.py`, which the bench reader `tools/bench_report.py` uses.
  - **In the game, the 1.4.1 clock timed nothing.** Its entry detours were created while their code page was not yet
    executable, and the detour library refuses that. Every phase timed at its entry was left out, `tick` included,
    so no day ever closed. The pages are executable first now. Without `tick` the clock turns itself off and says
    so, and a test installs it through the real detour library on each build's own routines.

- **Faster modifier lookups (`modifier_scan`, on by default, exact).** Ships, planets, pops and countries look up their
  modifiers' values through two engine routines that check one modifier per step. Heavily modded games carry long
  modifier lists, and fleet upkeep alone looks them up for every ship on every economy update. Both routines now check
  four modifiers per step, then read, cap and add the value exactly as the engine does. A test runs the engine's own
  routines against them on both supported builds. Details: `research/Plan 1.4.md`, item 2.

- **The resource table memo (`resource_table_memo`, on by default).** Every economy update applies each ship's upkeep
  and second tables to its owner's budget. 85% of that time is one step, which reads the economic category's modifiers
  from the ship's modifier list. Ships of one design in one fleet usually repeat that step exactly.
  - **What changes.** The step's result is now remembered per input. Every input the step reads is compared in full.
  - **Which categories.** All of them, ship categories with triggered modifiers included. A triggered modifier's
    trigger reads the ship, but the engine runs it only when the ship's modifier list holds one of that rule's
    modifier ids. So the first time a category is used, the ids its triggered rules wait for are read once and logged.
    A ship whose list holds one of them runs the engine. Any other is answered from memory. A category whose rules
    cannot be read runs the engine every time.
    - **Why.** The first version refused every category with a triggered modifier. In a 63-mod, 800-star test that
      left 92% of the steps to the engine: the `ships`, `ship_components` and `ship_sections` categories each carry 4
      or 5 such rules, and the memo answered only 0.5% to 8% of the steps. No mod in that playset grants the modifiers
      those rules wait for. The test runs every trigger-running call behind the hooks and checks it is never answered
      from memory.
  - **A safety floor.** A category answered from memory under 40% of the time stops being remembered.
  - **The numbers.** A hit costs about a tenth of the step even after `modifier_scan`. On the 61-mod save at 2260,
    the two together save about 0.37 s a month at an 80% hit rate.
  - Details: `research/Resource Table Memo.md`.

- **Texture read-ahead (`asset_read_ahead`, off by default since the release defaults above), a first stutter fix.**
  - The textures the game loads on demand once a game is running (ships, planets, portraits, effects) are listed beside
    the DLL in `stellaris_mt_textures.log`.
  - At the next start, a background thread at low priority reads them through the game's own file calls, at most 2 GB.
    Loading them later then comes from memory instead of the disk. The game's decoding, textures and drawing are
    unchanged.
  - `stellaris_mt.log` gets a line a minute with the time the main thread spent loading textures, so a capture can tell
    loading apart from the fleet view's own work. Details: `research/Stutter Fixes.md`.
- **The exact integer square root (`isqrt_exact`, on by default).** The engine computes floor(√n) inline, mostly in
  per-ship movement, as a Newton loop with a 64-bit division per step. Each of its 62 loops (45 routines, the same on
  4.6.1 and 4.6.0) now jumps to a generated thunk: the processor's square root, an exact integer correction, then the
  loop's own last step run once, so every register and flag ends as the loop leaves them. Details and the measurements:
  `research/Exact Square Root.md`.

## 1.3 (unreleased)

- **The fleet ceiling no longer leaks.** In a 75-year test game, 11 AI empires ended above 4,000 naval capacity (up to
  6,091), and two causes were found in the saves.
  - An empire just below 4,000 could queue 15 to 22 warships at once. Every order passed, because the engine's used
    capacity counts finished ships only, and the ships then finished far above the ceiling. The ceiling now adds the
    military ships the empire already has in its construction queues.
  - Fleet templates queue their reinforcements without the order the ceiling watched. The ceiling now sits on the one
    routine every way of queueing ends in: the player's shipyard, the AI's orders and the templates' reinforcements alike.
  - A refused order is still never queued or paid for. Ships already built or already queued stay, and ships that
    events create still pass.

- **Idle AI fleets sleep (`fleet_hibernate`, on by default).** A ship of an AI fleet skips its daily self-update and its
  repair on the off days of its empire's week, and runs them on the empire's weekday, the day the weekly AI plans. It
  sleeps only while all of these hold:
  - its empire is at peace;
  - its fleet has nothing to move (the engine's own test) and is not in combat;
  - the ship is at full hull, armor and shields.

  Anything that breaks one of these wakes the ship that same day. The player's ships never sleep.
  - Measured on a 61-mod late-game save with about 14,700 warships: 45% of them sat idle with no orders.
  - This changes the simulation slightly, so it is its own setting (`fleet_hibernate = off` turns it off). On a sleeping
    AI ship, a drive cooldown or a timed effect that ends on an off day ends on the empire's weekday, up to six days
    later.
- **A crash fix: the engine's id sets keep their end marker (`map_end_guard`, on by default).**
  - A new modded game crashed about 2 s after the first unpause, now and then: an engine task walked one of its small
    hash sets past its end, through zeroed memory, into an unmapped page.
  - These sets end in a marker slot that the engine writes itself, and its walks stop only there. That set's marker
    had been overwritten. The memory allocator hands freed memory back faster than Windows does, so a late write into
    freed memory is the likely cause.
  - Before the task walks a set, a cleared marker is put back to the value the engine wrote. Nothing else changes, and
    each repair gets a line in `stellaris_mt.log`. Details: `research/Map End Guard.md`.
- **Researched and not built, on the evidence** (`research/Fleet Plan 1.3.md`):
  - battles on worker threads, and shared target lists: combat reaches about 220 routines through virtual calls and
    saves and restores global state, and each weapon's candidates depend on the firing ship;
  - skipping the fleet combat check out of combat, and moving ship auras to the workers: the engine already does both;
  - a same-design ship stat cache: about 0.07 s a game month to gain;
  - a no-op fast path in the serial per-ship update: about 3,000 instructions to prove for a full-strength ship;
  - merging idle AI fleets: the AI keeps its ships in fleet templates, so a merge from outside would be undone.

## 1.2 (unreleased)

- **A fleet ceiling: no country can start a new warship once it uses 4,000 naval capacity or more** (`fleet_ceiling`,
  on by default).
  - It applies to everyone: the AI empires, the player, Fallen Empires, crises and the rest. Ships already built are
    never removed, and ships already in a queue finish. Science, construction and colony ships are never stopped.
  - The engine starts every ship order, the player's and the AI's, through one command. The extension refuses that
    command for a military ship when the country is at the ceiling, before the ship is queued or paid for. The player's
    order simply does not appear in the queue, and nothing is spent.
  - Ships that events create (crisis fleets, Fallen Empire awakenings, guardians) do not go through a queue and are
    never stopped, so no event waits for a fleet that never comes.
  - Why: a mod setting that gives AI empires a hundredfold economy (one mod's "hard" AI difficulty) let nine AIs build
    14,000 to 22,000 naval capacity each, about 6 of 14 seconds per game month. Normal play stays far below 4,000.
  - `stellaris_mt.ini` has a `[fleet_ceiling]` section with `naval_capacity = 4000`; 0 turns it off. `stellaris_mt.log`
    gets a line the first time each country is stopped, and a count every 30 game days.

- **The spam guard now also covers the engine's four "try again" loops, before any mod is seen making them spin.**
  - They are the loops that draw a name from a name list, draw a name nothing else has, draw a species name not yet in
    use, and draw a valid set of species traits. Each tries up to 100 times and then takes its own fallback.
  - A call site whose calls use all 100 tries ten times in one game day is cut: its later calls get 2 tries, then the
    engine's own fallback, the same result the engine gives when every try fails. A call that succeeds lifts the cut.
    Every other call site is untouched.
  - `CColonyCarrier::RandomizeDeposits`, the fifth loop the scan found, places a deposit on every pass and needs no
    guard. Details: `research/Spam Guard.md`, section 7.
- **The spam detector.** Every guarded operation is counted per empire, planet or call site, per game day. One found
  spamming gets a plain line in `stellaris_mt.log`: what, where, how many passes, and whether it was cut or only
  observed (at most eight lines per operation every 30 game days).
  - `[spam_guard]` has two new switches: `detect = on` writes those lines, and `cut = on` lets the guard cut.
    With `cut = off` the guard only watches, and the game runs exactly as without it.
  - If your modded game is slow, send `stellaris_mt.log` (README.md, *If your modded game is slow*).
- **The script watch (`script_watch`, on): which events cost your game the most.**
  - Every event's trigger checks and runs are counted and timed in the game, without the engine's script profiler
    (which can make the game look frozen and turns achievements off). An event started inside another counts once,
    in itself.
  - Every 30 game days `stellaris_mt_script.log` lists the 10 costliest events per day by time and by runs, each with
    the mod that defines it and its Workshop id. Nothing else is needed to read it.
  - To name the mods it reads, and never writes, the playset's event files once at start-up, on a background thread
    the game never waits for (about a quarter of a second for 61 mods). It reads them in the game's own order, the
    same as the profiler, and names the same owner for every event of a 61-mod capture.
  - It only watches, at 15 to 30 ns per event call. `[script_watch]` in `stellaris_mt.ini` sets `top` and
    `every_days`. It cannot see decisions, technologies or AI weights, nor tell whether a run changed anything.
    Details: `research/Script Watch.md`.
- **The mod profiler ships in this repository** (`profiler/`): it runs the game's script profiler and ranks mods, and
  their scripts, by the time they cost. Standard-library Python, run with `python -m msp` from `profiler/`.
- **Updating guide for forks** (`docs/dev/UPDATING.md`): porting to a new Stellaris build works from a fresh clone.
- The profiler charged an event or script to the wrong mod when one mod defined it both before and after another mod
  in the game's read order. It now charges the definition the game keeps.
- The test suite no longer opens console windows: every process it starts runs hidden.

## 1.1 (2026-12-01)

- **Stellaris 4.6.1 is supported**, beside 4.6.0, with every feature of 1.0.
  - Steam updated the game to 4.6.1 (Corona Borealis, 419c) on 2026-12-01. 1.0 recognized the new executable as unknown
    and switched itself off, as designed.
  - 97% of the game's routines are the same code at new addresses.
  - The changes that matter to the extension:
    - the per-thread context grew 16 bytes, so three layout values moved;
    - the economic pass now skips items whose id is no longer live, and `economic_batch` makes the same check on 4.6.1;
    - a dozen routines changed only in the source line numbers they pass to the engine's logging and random calls.
  - Every change was diffed and reviewed, and every feature tool re-derived its facts on 4.6.1.
  - Details: `research/builds/4_6_1_9b78ebc2/RECOVERY.md`.
- **Porting to the next game update is one command:** `tools/port_new_build.py`.
  - It maps the previous build onto the new one, translates the reviewed manifest, and diffs every changed routine.
  - It runs every feature tool against the result, and reports per feature what is unchanged, what needs review, and
    what changed.
  - Reviewed decisions live in `review.json` beside the manifest, so a re-run keeps them.
  - `docs/dev/VERSION_MAINTENANCE.md` opens with the short checklist.
- **The installer keeps a copy of each supported game build.** It goes in
  `Documents\Paradox Interactive\Stellaris\stellaris_mt_exe_archive`, so the next update always has the previous
  executable to port from. Today's 4.6.0 copy had to be recovered from Steam's download cache. Each build's manifest
  also records its Steam depot manifests, for re-downloading.

## 1.0 (2026-12-01)

The first stable public release. Every feature below and in the earlier entries is in it, on by default, for
Stellaris 4.6.0 (3d1a). Measured from about 1.2x faster in a vanilla late game to about 3.4x faster in a heavily modded
one (README.md, *Speed*). The repository's text no longer carries internal work names, and the internal planning notes
left the public tree.

- **A general guard against engine work that repeats without getting anywhere: `spam_guard`**, on by default.
  - When a guarded operation runs more than 64 passes in a game day for one empire (or planet, or fleet) without
    reaching its goal, that empire's operation is cut to 2 passes a day. The passes it still runs are the engine's own,
    in the engine's order, so it keeps moving toward its goal, only slower. The cut lifts when the goal is reached,
    when something else changes what the operation reads, or when a save is loaded or a game started. Multiplayer runs
    the engine alone.
  - The first guarded operation is the engine's ethics repair. A mod whose ethics make the engine's ethos repair spin
    runs its full 1,000 passes every day, which was 64% of the main thread in a 61-mod game.
    A repair that converges, as every valid one does well under 64 passes, is
    untouched.
  - `stellaris_mt.ini` has a `[spam_guard]` section with the three numbers (`threshold`, `budget`, `every_days`).
    `stellaris_mt.log` gets one line per guarded operation every 30 game days, plus a line for each trip and each lift.
  - The other candidates were looked for in both modded sittings and in a scan of the game's loops; none qualifies
    yet. Details: `research/Spam Guard.md`.
- **The modded load crash's cause is found and fixed at the root**. When a script names a
  modifier that isn't defined yet, the game leaves itself a note to fill in that modifier's number once everything has
  loaded. When a mod replaces a definition, the game deletes the old one but keeps its note, so at "Init Game" it wrote
  the number into memory that was no longer the definition's. With mimalloc that memory already belonged to another
  object, and with the 61 mods the load crashed.
  - `mimalloc_heap` now crosses out the note of every definition the game deletes, so the game skips it, as it already
    does for a note with nothing to fill. Every other note is filled as before. Each game start writes one line,
    `stellaris_mt_modifier_links.jsonl` beside the DLL, saying how many notes there were and how many were crossed out.
  - The stopgap from earlier today (a memory page of its own for every block of about 2 KB) is gone with its cost
    (about 2.4 µs per such block). It never covered every kind of definition, which is why one boot in six still
    crashed.
  - The crash was reproduced in a test: without the fix, the game's late writes change up to 32 live objects per
    replay, and with it none. Details: `research/Modifier Links.md`.
- **A diagnostic switch for the modded load crash: `freed_block_guard`**. It is off in a
  fresh install and needs `mimalloc_heap` on. Every block freed while it is on is watched until long after its free:
  - blocks of 3,585 bytes up to 1 GiB get memory pages of their own, never reused, so a write into one after its free
    stops at the very instruction that makes it, and `stellaris_mt_guard.log` names that instruction, its stack, where
    the block was allocated and freed, and the value written;
  - smaller blocks are cleared and held back from reuse for millions of frees, and a write into one while it is held is
    logged with where in the block it landed, the value, the block's size and kind of object, and where it was freed.
  - The game goes on either way. The first version gave each 216-byte block a whole page, ran out of its 3 GiB
    partway through the modded load, and then watched nothing, which is why the tester's four guarded boots logged no
    writer. Details: `research/Guard Blind Spot.md`.
- **The crash dump keeps the game's data again**. A module's data counted as hundreds of small
  pieces, so the dump ran out of room partway through the extension's data and left out the game's entirely. Pieces
  that follow each other are now kept as one.
- **A race in the game's own script loading is closed; the modded load crash is not yet fixed**.
  With the 61 mods, three boots in five died before the main menu, in the engine's check of whether a trigger
  is safe on a worker thread. The engine builds the scripted trigger instances that call sites share on several
  threads at once, through a cache nothing locks: a new instance is shared before it is read in. The Win32 heap hid the
  stale reads that followed; mimalloc reuses a freed block at once. `mimalloc_heap` now builds and releases those
  instances under one lock, with a 5-second bound so a load can slow but never hang.
  - All three crashes show a 32-bit value written over the low half of a trigger node's list pointer, which this race
    does not explain. That writer is not found yet. Details: `research/Modded Boot Crash.md`.
- **The crash dump is written by the mod itself, and holds every thread**. After the first modded crash the game
  froze, with Windows' dump writer half done. The dump is now written without it and without stopping any thread: a
  standard minidump with the faulting thread, every other thread's stack, the modules and the data the old one held.

- **A heap corruption report now names where the block was freed**. Each thread remembers its
  last 1,024 frees of mimalloc blocks and the game routine that made each one. When mimalloc reports a block written
  after it was freed, a second line in `stellaris_mt_crash.log` names that routine and the block's first 32 bytes.
  It costs about 6 to 10 ns per allocation and free in a pure allocator loop.
  - The writer is still not named. The same build ran 50 years with `mimalloc_heap` off, and the earlier build ran 10
    years with no corruption reported. No default-on feature was found writing through a freed address. Details:
    `research/I13 Writer.md`.

- **A write into freed memory no longer crashes the game inside mimalloc, and every crash now leaves evidence**. The tester's player-install run died after 1,539 days in `mi_malloc`: a freed block's first word, mimalloc's link to the next free block, had been overwritten, and mimalloc followed it.
  - mimalloc is built with checked free lists (`src/mimalloc_build.c`). A broken link is reported and dropped, and the game goes on. It costs about 30 ns per allocation and free in a pure allocator loop.
  - New files beside `stellaris_mt.dll` when something goes wrong: `stellaris_mt_crash.log` (one line per event), `stellaris_mt_heap.dmp` (the first heap corruption) and `stellaris_mt_crash.dmp` (the first fault in the game or the DLL). The handler never changes how the game handles a fault.
  - Step P of the sitting kit keeps those files with the step and puts back any older ones.
  - The writer itself is not named yet; the next report will show it. Details: `research/Heap Corruption.md`.

- **The sitting kit tests the player install, and a release folder can be built**.
  - Step P of `tools/owner_sitting.ps1` puts `winmm.dll`, `stellaris_mt.dll` and `stellaris_mt.ini` beside
    `stellaris.exe` and injects nothing, so the loader starts the mod, then times the same warm-up and days as step B.
    It fails unless the loader's log says `status 0 (ok)` and the game has loaded both files. A game that exits while it
    starts fails the step with its exit code and Windows' crash report. The files are removed afterwards, and anything
    they replaced is put back and checked by hash.
  - The injection pause of steps B and C no longer waits for Enter. The step's first instruction names it, the kit
    beeps until the game is paused, and a pause more than 90 game days late fails the step with nothing injected.
  - The kit only looks at the `stellaris.exe` it was given, so a dry run never reads the real game while it runs.
  - `tools/package_release.ps1` writes `release\` from a build with a passing suite record: the three files as tested,
    `SHA256SUMS`, and `RELEASE_README.md` with the version and each file's hash. It neither zips nor publishes.
  - Windows Defender's machine-learning check quarantined our `winmm.dll` in a folder it does not exclude
    (`Trojan:Win32/Bearfoos.A!ml`), as `RELEASE_README.md` warns players it may.

- **The game no longer crashes at startup with the three files beside it**. The `winmm.dll` loader
  started the extension at the game's entry point, before the game's C runtime had created its heap. Two release
  defaults call the game as they start: `alloc_cache` allocates a probe block, and `save_fast_format` runs the game's
  `sprintf`. That made `HeapAlloc` run on a null heap and fault in `RtlAllocateHeap` (`ntdll +0x31267`).
  - The loader now finds the game's `WinMain` from its entry point and starts the extension there, after the runtime.
    If the game's start has any other shape, it starts nothing and says so in `stellaris_mt.log`.
  - `SMT_Initialize` itself refuses an earlier start with the new status 9, `runtime_not_started`, instead of
    crashing.
  - Details: `research/I10 Loader Start.md`.

- **The in-game crash of the release defaults is fixed**. In the 2026-11-28 sitting the modded
  game crashed at about 2361.10, in the AI's valuation of a ship design. The crash was in the engine's merge of the
  `SMALL_ARMOR_4` component's modifier, whose first 32 bytes had been overwritten with two modifier entries. The writer
  was the colony monthly batch (`colony_monthly_batch`). It put each new pop group's node rebuild off to the end of the
  colony's monthly pass and named the node by address then, so a group freed inside the pass was rebuilt from freed
  memory. Pop group nodes are now rebuilt where the engine asks for them. The batch keeps its frozen colony node, its
  cached values left to the end of the pass, and its held flush (`research/I11 Crash.md`).

- **The save split is on by default** (A8; the go from the sitting of 2026-11-27). Second word,
  bit 46 `save_split`, now starts on in a fresh install. The sitting's save watch, with the world stop, saw 134 section
  windows and refused none, and read 62 of the 71 save sections clean; the 4.6.0 manifest now marks those 62 parallel
  and keeps `country`, `ships`, `fleet`, `message`, `player_event`, `ship_design`, `natural_wormholes`, `sectors` and
  `lawsuit` serial. The first save of each game session still writes every split section both ways and compares them;
  any difference turns the split off for that session. Roll back by setting `save_split` to `off` in `stellaris_mt.ini`.

- **Projects and diplomacy run on worker threads by default** (A7; the go from the sitting of
  2026-11-27). Second word, bits 3 `piece_projects` and 4 `piece_diplomacy`, now start on in a fresh install. In the
  narrow re-verify, diplomacy wrote nothing outside its own empire and projects nothing but its own random stream, and
  two game years with both on ran without a crash, with flat memory (`research/Sitting 2026-11-27.md`). Research,
  detection, ships monthly and the save split stay off until their own verdicts read clean. Roll back by setting either
  bit to `off` in `stellaris_mt.ini`.

- **The save watch no longer crashes the game**. In the first sitting, the save under the full
  watch killed the game in Windows' CoreMessaging.dll: with the heap fence on, another thread's system call wrote a
  fenced page and failed. Now every other thread of the process is stopped for each save section's window. The stop waits
  until each thread has really stopped, lets every thread go and tries again if one holds a heap or the loader lock, and
  has a watchdog that resumes the world if the saving thread stops making progress. The analyser now tells the
  allocator's own bookkeeping apart from shared state. Read that way, every section the first save watch saw is clean
  (`research/Save Watch Crash.md`). The kit gains `-SaveOnly` for the short re-run.
- **CPU time per game day in the sitting**. Each profile also gives the main thread's CPU time per game
  day, beside the wall time, and the comparison gives it vanilla against modded. The first sitting showed no floor per
  day at the fastest speed: the main thread was about 95 % busy in both runs.

- **One GUI pass a game day at the fastest speed**. The sitting's profile shows the modded main thread
  spending about half its time on the frame's GUI pass and draw, which ran twice a game day. Second word, bit 24
  `frame_day_batch`, on by default: a frame now runs the rest of the day's ticks before its one GUI pass, in the order
  two frames would, so the AI's and the player's commands still run before the next ticks. A day that takes longer than
  100 ms keeps two passes. `research/Modded Hotspots.md` ranks what the modded build still spends its time on, and
  `tools/hotspot_compare.py` makes that comparison from any sitting's two captures.

- **Projects and diplomacy write only what is theirs**. The sitting's diagnostic found five shared
  heap writes in those two pieces. Each one writes a special project or a situation of the empire's own, or the calling
  thread's own scratch pool, which the game keeps per thread. The write watch now reports these as `owned` instead of
  `heap`, and the projects piece checks each day that no two empires name the same project or situation before it runs
  them on workers. The watch's 50,060 protection failures were regions the system will not protect: each is now named
  once in the log and skipped. A watch bug that let a run's allocations count as "own" in later windows is fixed. Both
  pieces stay off until the short re-run reads them clean.
- **No cache survives a load**. Loading another save, or starting a new game, in the same session
  can reuse the old game's addresses, ids and day count. Seven features could have answered from the old game in that
  case: the threat day cache, the modifier coalescer, the idle-fleet counts, research cadence, research split, the
  country pieces and ships monthly. They now all forget the old game. The DLL notices a load (the save reader's key
  handler), a new game (galaxy generation), and a date going backwards. `research/Cache Invalidation.md` has a verdict
  for every feature.
- **The go in minutes**. `tools/sitting_go.py` turns the sitting's diagnostic into
  `sitting_go.json`: the country pieces and save sections it shows clean, and nothing else. The write watch's totals line
  now counts each candidate's windows, so a piece whose hook never ran cannot pass for clean.
- **Whole country pieces on worker threads, waiting for the sitting**. Second word, bits
  2 to 5: `piece_research`, `piece_projects`, `piece_diplomacy` and `piece_detection` each run one piece of an AI
  empire's daily update for every AI empire on the worker threads at the start of the day. They are off until the
  diagnostic run shows that piece writes nothing shared. Beneath them, three enablers: each worker gets its own
  null message (the one the game shares between empires that receive no messages), posts wait and are made in country
  order, and random numbers come from each empire's own stream, including the batch form and the scoped-seed routine
  the portrait selector uses.
- **The safety net fences below a page**: a fence range can belong to one run, which may write it.
  A discarded run's own writes are put back before it runs again serially.
- **Ships monthly on the net**. Second word, bit 6 `ships_monthly`, off until the
  evidence covers a fleet's ships: the monthly per-fleet work runs on the net, one run per fleet.
- **The save, watched and split**. The write watch gets the word `save`: each of a save's 71
  sections runs in its own watch window, and `tools/analyze_write_watch.py` names the sections that write nothing but
  their own output. Second word, bit 46 `save_split` (off until the sitting's verdicts): those sections are written on
  worker threads into private buffers when the save's writer returns, then spliced into the save in their own order,
  so the file is byte for byte the serial one. The first save of a session writes them both ways and compares; any
  difference turns the split off. No section is switched on yet.
- **The sitting, reordered**: the diagnostic runs first and ends with one save, then the kit waits
  about ten minutes for the go, then the modded profile runs on the release defaults plus what the diagnostic
  showed clean (`smt_inject.exe ... defaults+name+...`), then the vanilla profile. So the profile measures the final
  configuration.
- **The write watch sees the heap**: the injector word `heap` widens the country write watch. While a
  watched call runs, the rest of the game's writable memory is fenced too, the heap and the game's own data, so the
  one diagnostic run also shows writes into message lists, shared containers and allocator lists. Blocks the
  watched call allocates itself are told apart. `tools/analyze_write_watch.py` now gives each candidate a verdict
  (clean, clean apart from the random generator, or touches shared state). The DLL refuses `heap` beside
  `mimalloc_heap` and `alloc_cache`.
- Second word, bit 23 `route_line_throttle`: the route line of each of your selected fleets was recomputed with a full
  path search on the main thread every drawn frame; it is now kept for 250 ms and drawn again, like the cursor ETA. The
  line can lag a moving fleet by that long; AI fleets and every order are unaffected.
- Second word, bit 22 `path_keep_days` (with 2^44): a kept AI fleet path now lasts across days until something the
  galaxy search reads changes, instead of being thrown away every morning. Wars, access and hostile presence reach the
  search through three per-country tables that only three engine rebuilders write, and storms through a field that the
  storm's add and remove and the game load write; those writers are hooked. The intel table, remembered systems and
  the storm table have no writer found and are checked at every request. A path whose computation read live fleets
  keeps the day, as before; a human's fleets always compute.
- **The I3 audit**: a check, run with the tests, that the shipped DLL and loader read and write only their own
  files and the game's executable, and name no script, defines, localisation or mod path. It passes. The release
  notes for players are drafted in `RELEASE_README.md`, not yet released.
- Second word, bit 45 `scripted_trigger_cache`: inside one country's AI update on a thread, a scripted trigger call
  site asked again for the same scope gets the answer it gave in that update; outside an update every evaluation is the
  engine's. Exact, on the AI weight cache's window and scope key.
- **The one test sitting** (I7): `tools/owner_sitting.ps1` walks the tester
  through the vanilla profile, the modded profile with the release defaults and the combined A3 diagnostic, three game
  sessions on copies of one save, with backups, hash checks and a restore; it times the same game days in both
  profiles from the game's own date. A dry run on a stand-in game tests it.
- **The merged build**: `build-merged\` holds every finished feature, all standalone-passed features on at
  their release default (observers and the write watch off). The defaults are one function the loader's settings file
  and the injector both use. `smt_settings.exe` writes the `stellaris_mt.ini` with them, and `smt_inject.exe ...
  defaults` starts them. `FEATURES.md` lists every bit with its default, owner and test group, and is generated, so it
  cannot drift. A new offline check proves that every feature together installs with no routine detoured twice and
  no patch over another patch or into a detour's first bytes. The war distance patch is now also tested under the
  war-plan check's detour of the same routine.
- **64-bit feature mask:** the mask is 64 bits wide in the DLL, the injector and the build adapters, so the plan has
  room for more than 32 features. The start-up structure changed size, and a DLL and an injector from different
  sides of the change refuse each other. `smt_inject.exe` takes the mask in decimal or `0x` hexadecimal.
- **A second mask word:** the feature mask is two 64-bit words in the DLL, the injector, the build adapters and the
  settings file, so the plan has room for 128 features. The start-up structure changed size again, and a DLL and a
  loader or injector from different sides of the change refuse each other. `smt_inject.exe` takes
  `FEATURES[,FEATURES2]`.
- Second word, bit 1 `country_write_watch`: a diagnostic for the country split. While a chosen part of one empire's
  daily update runs, every other empire and three shared values are write-protected; each access that trips is
  logged beside the DLL and let through. The game's results do not change. Only the injector starts it; the settings
  file refuses it.
- Second word, bit 2 `research_split`, on the new safety net: each day the research speed modifiers of the AI empires
  that compute them are worked out in parallel before the empires' turns, with every empire and the shared values
  write-protected meanwhile; anything that would write one is thrown away and redone on the main thread. The
  player's empire and tooltips keep the engine's own path.
- 2 `string_equal`: strings of 16 to 128 bytes are compared by a kernel that only asks "equal or not"; 11 to 41 %
  faster than the path it replaces in synthetic timing.
- **Multiplayer refused:** the DLL reads the engine's own multiplayer check and hooks nothing in multiplayer (status 8).
  The injector refuses with exit 9.
- 256 `research_cadence`: an AI empire held by the weekly cadence keeps its last research-speed value; everyone else
  asks the engine.
- 2^19 `save_fast_writer`: save text goes straight into the save's memory buffer when the engine's own writes would be plain
  appends; everything else runs the engine's routine. From stellaris-perf by Yidhar (MIT; they measured the save phase
  of an autosave at 677 → 375 ms on 4.5.2).
- 2^20 `pop_jobs_single_pass`: the monthly colony update assigns pop jobs once instead of twice in a row. From
  stellaris-perf by Yidhar (MIT; they measured the month start at 346 → 310 ms on 4.5.2).
- 2^21 `save_fast_format`: the numbers of a save are formatted by plain integer code instead of the C runtime's printf,
  each format only after it matched the game's own runtime at start-up. From stellaris-perf by Yidhar (MIT; they
  measured the save phase at 617 → 572 ms on 4.5.2).
- 2^22 `modifier_cascade_gate`: a country's or relay network's modifier node invalidated at a reviewed call site is
  rebuilt at once, and its planets, pops, fleets and ships are invalidated only when its content changed. From
  stellaris-perf by Yidhar (MIT; they measured the daily modifier flush at 10,100 → 3,500 rebuilds on 4.5.2) (P2,
  the project).
- 2^32 `alloc_cache`: each thread keeps the last big blocks it freed and gets them back from operator new. From
  stellaris-perf by Yidhar (MIT; they measured −7 to −8 % wall time in a large battle on 4.5.2).
- 2^33 `colony_monthly_batch`: a colony's modifiers are settled once per monthly pass instead of after every pop change
  in it, and the modifier flush waits for the pass to end. From stellaris-perf by Yidhar (MIT; they measured the
  month start at 370 → 345 ms and 397 → 349 ms on 4.5.2).
- 2^35 `pop_jobs_node_batch`: a pop group created by a promotion is no longer recalculated on the spot, only when
  something reads it. From stellaris-perf by Yidhar (MIT; they measured the first pop-job pass at 49.8 → 41.4 ms on
  4.5.2).
- 2^36 `flag_simd`: script checks for a flag search the flag list eight entries at a time. From stellaris-perf by Yidhar
  (MIT; no separate measurement).
- 2^37 `flag_expiry_skip`: the daily countdown of timed flags skips every flag list that has none. From stellaris-perf
  by Yidhar (MIT; no separate measurement).
- 2^38 `ai_weight_cache`: an AI empire scores each scripted weight once per subject during its daily update instead of
  every time it is asked. From stellaris-perf by Yidhar (MIT; they measured the AI phase of a day at 15.54 → 15.35 ms on
  4.5.2).
- 2^34 `rule_cache` and 2^39 `opinion_cache`: during its daily update an AI empire checks each game rule and works out
  each opinion of another empire once instead of every time it is asked. From stellaris-perf by Yidhar (MIT; theirs
  keep the answers for a whole day and are off by default; no measurement).
- 2048 `fleet_trace`: times 14 fleet and ship kernels in the feature-16 buffer; observe only.
- 2^23 `fleet_power_cache`: the fleet power numbers the GUI shows (fleet window, fleet manager, outliner, tooltips) are
  reused for up to a second on the same game day; only reviewed GUI call sites are answered, never the AI or the
  simulation. From stellaris-perf by Yidhar (MIT; they measured the fleet window entry at 0.95 → 0.34 ms per GUI update
  with a 139-ship fleet selected).
- 2^24 `fleet_upgrade_cache`: the upgrade button's "can afford" answer and its cost text are reused for up to a second
  while no key or mouse button changes. From stellaris-perf by Yidhar (MIT).
- 2^25 `fleet_reinforce_throttle`: with the fleet manager open, its reinforcement and navy usage pass runs at most once
  a second instead of one frame in eight. From stellaris-perf by Yidhar (MIT).
- 2^26 `tooltip_cache`: a tooltip is built again only when the mouse moves, a key or button changes, the hovered object
  or the day changes, or 250 ms pass; until then the kept text is written back. From stellaris-perf by Yidhar (MIT; they
  measured tooltips built 70 to 90 times less).
- 2^40 `cursor_path_cache`: with fleets selected, the cursor's and the hover indicator's "can move there" answers are
  reused per fleet and target for up to half a second on the same day. From stellaris-perf by Yidhar (MIT; they
  measured 0.15 to 0.25 ms per GUI update).
- 2^41 `ship_exp_idle`: a ship's daily experience update returns at once when its fleet is not in combat, the only time
  the engine adds experience; exact (fleet row 4).
- 2^42 `ai_ship_regen_weekly`: an AI empire's full-strength ship at peace and out of combat recomputes its repair rates on
  its empire's weekday only; repair cannot use them until the ship is damaged (fleet row 4).
- 2^43 `logistics_class_cache`: the fleet upkeep pass keeps its logistics class answer per thread for each pair of system
  owner and fleet owner during one run, so later fleets of a pair skip the owner test and the relation calls; exact
  (fleet row 7).
- 2^44 `path_day_cache`: the general path request answers AI fleets' repeated requests from a per-thread cache for one
  game day, until a hyperlane rebuild or a border change moves its epoch; a human's fleets always compute.
- 2^45 `cursor_eta_throttle`: the cursor's ETA path for the selected fleet is kept for 250 ms and drawn again, instead of
  a full path search every frame.
- Second word, bit 21 `galaxy_offscreen_skip`: in the galaxy view, a system's map icons are no longer prepared and updated while the
  system is off the screen; a system coming back into view is rebuilt on that frame.
- 32768 `define_tuning`: `TRIGGERED_MODIFIER_UPDATE_DELAY` 5→10, `AUTOMATE_FLEET_SEARCH_COOLDOWN_DAYS` 30→60 and
  `DEFAULT_CHANGE_JOB_THRESHOLD` 1.05→1.10, set in memory and only over the vanilla value, so a mod's define wins
.
- 65536 `weekly_ai`: an AI empire's planner runs on its own weekday, which spreads the AI across the week. Your empire,
  and an AI at war, plan daily (C3/C5).
- 131072 `weekly_jobs`: an AI empire's colonies reshuffle jobs on its weekday only.
- 262144 `combat_skip_empty`: fleets not in combat no longer get an empty entry in the per-tick combat map, which both
  readers already treat as empty. From stellaris-engine-fixes by Anodarai (MIT; they measured −4.0 % per game day on
  4.5.4).
- 2^48 `mimalloc_heap`: the game's C runtime allocations come from mimalloc (Microsoft, MIT) once the DLL starts;
  blocks made before stay where they were. From stellaris-engine-fixes by Anodarai (MIT; they measured −4.4 % per
  game day on 4.5.4, with mimalloc from process start).
- 2^29 `fleet_intel_cache`: during a fleet automation path search, the intel lookup answers from tables built once
  per search instead of scanning a country's relations and systems on every call. From stellaris-engine-fixes by
  Anodarai (MIT; they measured −1.5 % per game day on 4.5.4).
- 2^30 `income_target_rounds`: an AI economic plan's income target no longer adds the same income round after round
  until it passes the target; the hook works out the last round, so a loop of a billion rounds takes two. The
  result is the engine's own. From stellaris-engine-fixes by Anodarai (MIT; within noise on their save, it removes
  stalls of up to half an hour in very large economies).
- 2^49 `ai_war_distance`: the AI's war score counts the distance malus per jump above
  `WAR_DECLARATION_MALUS_DISTANCE`, as the define says, instead of every jump. From stellaris-engine-fixes by Anodarai
  (MIT, `war_distance_slope`). It changes how the AI picks war targets (P4, an earlier change).
- 2^50 `ai_survey_monthly`: an AI's survey blacklist is emptied every month instead of once a year. From
  stellaris-engine-fixes by Anodarai (MIT, `survey_blacklist_monthly`) (P4, an earlier change).
- 2^51 `modifier_coalesce`: on top of the modifier cascade gate, an AI country's modifier node is rebuilt by the gate
  once a game day; later invalidations that day are left to the engine's single rebuild, and the children are at
  most a day behind. The gate gained a null-by-default hook for it (C4, an earlier change).
- 2^55 `ai_unmet_monthly`: on top of weekly AI, an AI empire that has no communications with any human-controlled country
  plans on one day a month instead of one a week (C6, an earlier change).
- **Mid-routine hooks** (`mid_hook.hpp`): a reviewed run of whole instructions inside an engine routine jumps to a stub
  that hands the registers to a C++ handler and resumes at one of up to four reviewed addresses.
- 2^52 `ai_colony_ships`, 2^53 `ai_construction_ships`, 2^54 `ai_boss_threat_floor`, 2^60 `ai_opportunist_wars`, 2^61
  `ai_war_plan_check`: idle colony ships stop blocking new ones after 180 days; idle construction ships search wider after
  60 and 120 days; a boss counts for at least its cached fleet power; an opportunist AI weighs the target's own wars; a
  war the rules forbid scores 0 and a stopped preparation asks for a strategic refresh. From stellaris-engine-fixes by
  Anodarai (MIT) (P4, an earlier change).
- 2^62 `ai_build_plan_keep`: the AI's monthly build plan lasts the month. Before the weekly walk, items whose colony is
  unusable or already building wait at the end of the plan; after it, what the walk did not order is kept instead of
  deleted. From stellaris-engine-fixes by Anodarai (MIT, `build_plan_keep`) (P4, an earlier change).
- 2^63 `ai_build_plan_skip`: the weekly walk passes over an item it cannot order instead of stopping there. From
  stellaris-engine-fixes by Anodarai (MIT, `build_plan_skip_unaffordable`) (P4, an earlier change).
- Second word, bit 42 `numeric_resource_amount`: `AddResource` keeps whole units in 64 bits on both branches instead of
  wrapping above 2,147,483,647. Two same-length in-place patches, no cost. From stellaris-engine-fixes by Anodarai
  (MIT, `resource_amount_rounding`) (P4 numeric group, an earlier change).
- Second word, bit 43 `pulse_spread`: an AI empire's monthly and yearly country pulses (`on_monthly_pulse_country`,
  `on_yearly_pulse_country`) fire on its own day of the month and year instead of all on the first, still once a month
  and once a year with the engine's own scope and conditions; human empires and multiplayer keep the engine's timing. No
  event or script file changes.
- Second word, bit 44 `ai_threat_day_cache`: the system threat sum the AI asks from its own nine call sites is kept per
  thread for one game day, for AI empires only; the `hostile_military_power` trigger and human empires always compute
.
- 2^27 `mega_afford_cache`: an AI looking for a megastructure site works out whether it can afford each type once per
  search instead of once per system. From stellaris-engine-fixes by Anodarai (MIT; they measured −2.0 % per game day on
  4.5.4).
- 2^28 `tick_batch`: at the fastest speed, a game day takes 2 frames instead of 5; batches stop at the AI's tick and at
  the day's tick, so their commands still run in order. From stellaris-engine-fixes by Anodarai (MIT; they measured
  −2.5 % per game day on 4.5.4).
- **Survey:** `research/Prior Art - stellaris-engine-fixes.md` maps every stellaris-engine-fixes fix to our tasks,
  with their numbers and its `winmm.dll` loader as the reference for the installer.
- **Tools:** an end-of-project profiling kit (`docs/dev/PROFILING.md`, `tools/profile_report.py`) and a map of the serial
  stretches of the engine tick (`research/Serial Targets.md`).

- 4096 `fleet_parallel_grain`: the ship micro update's parallel-for takes one fleet per claim, so a few huge fleets no
  longer leave threads idle. From stellaris-perf by Yidhar (MIT).
- 8192 `combat_no_copy`: ships in combat get their fleet's combat participants by reference instead of a deep copy per
  ship. From stellaris-perf by Yidhar (MIT).
- 16384 `render_cap`: at most 10 frames a second while the simulation runs; paused, every frame. From stellaris-perf
  by Yidhar (MIT).

## 0.01 (2026-11-25)

The starting point, imported into git.

- **Supported builds:** Stellaris 4.6.0 (`6b23d65a…`) and the 4.4.6 prototype, selected by exact executable hash.
  An unknown executable or a feature a build does not offer is refused.
- **Engine features:**
  - 1: byte comparison
  - 2: string equality
  - 4: economic batching
  - 8: task-context lookup
  - 16: task tracing and profiling
  - 32: modifier scratch cache
  - 64: resource scaling
- **Qualification:** 16 and 32 were qualified offline on 4.6.0 and live in `build-m51\`. 1, 2, 4, 8 and 64
  are in live testing from `build\`.
- **Not yet tested in game:** nothing has run inside Stellaris yet.
- **Direction:** single-player only, engine-only changes, and delivery through one installer.
