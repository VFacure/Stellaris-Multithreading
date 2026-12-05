# Testing the build on Stellaris 4.6.1 and 4.6.0

This build has passed every offline check, but it has never run inside the game. The first live session is about
whether it loads and stays stable, not about speed. Nothing is installed into the game folder: the DLL is loaded into a
running game from this project folder, and closing the game removes it.

## Before you start

- The game must be an executable this build was qualified for: 4.6.1, SHA-256 `9b78ebc2…948c8f`, or 4.6.0, SHA-256
  `6b23d65a…ef0971c`. After any Stellaris update, the injector refuses the new executable and loads nothing.
- Build and test first: `.\tools\build.ps1`, then
  `.\tools\test.ps1 -BuildId 4_6_1_9b78ebc2 -FixtureDirectory research\private\4_6_1_9b78ebc2 -ReportPath research\private\4_6_1_9b78ebc2\validation.json`
  (`4_6_0_6b23d65a` for 4.6.0).
  The report must say `passed`.
- Use a **copy** of a non-Ironman single-player save made on that version, ideally a developed mid- or late-game galaxy. Keep the
  original untouched. No multiplayer, no Ironman, no achievements runs.

## How to load it

1. Start Stellaris normally and load the copied save. Pause the game.
2. In PowerShell, from this folder:

   ```powershell
   $game = (Get-Process stellaris).Id
   .\build\smt_inject.exe $game "$PWD\build\stellaris_mt.dll" <FEATURES>
   ```

3. Success prints `"completed":true` and `"initialization_status":0`. Anything else means no hooks are active. Note the
   output and close the game. The injector itself refuses an unknown executable ("Unsupported executable") or a feature
   this build does not offer ("not qualified") before loading anything. Inside the game, status 3 means the hooked game
   code is not what was reviewed.

`<FEATURES>` is the first word of the feature mask. Features of the second word go after a comma: `<FEATURES>,<FEATURES2>`,
for example `79,0`. The country write watch (second word, `1`) takes one more argument and has its own instructions:
[research/A3 Diagnostic Run.md](research/A3%20Diagnostic%20Run.md).

The DLL initializes once per game process. To change features, **close the game and start it again**.

## The merged build: every feature at its release default

`build-merged\` is the build the one sitting uses (I2). It is the unmodified `tools\build.ps1
-OutputDirectory build-merged`, and its recorded run is `research\private\4_6_0_6b23d65a\validation_build-merged.json`.
Every standalone-passed feature starts at its release default: on, except the observers (`task_trace`, `fleet_trace`)
and the injector-only `country_write_watch`. [FEATURES.md](FEATURES.md) lists every bit, its default, its owner and its
test group.

- The loader starts the extension at the game's `WinMain`, after the C runtime (I10, `research/I10 Loader Start.md`).
  A good start logs `status 0 (ok)` in `stellaris_mt.log`. `status 9` means something started the DLL before the
  runtime, and it refused. A log line saying WinMain cannot be found means the executable's start has an unknown
  shape, and nothing was started.
- With the loader, the folder's `stellaris_mt.ini` already holds the defaults. `smt_settings.exe 4_6_0_6b23d65a` writes
  it again, and `smt_settings.exe 4_6_0_6b23d65a --mask` prints the two mask words.
- With the injector, pass `defaults` in place of the mask: `.\build-merged\smt_inject.exe $game
  "$PWD\build-merged\stellaris_mt.dll" defaults`.

Both take the defaults from one function, `release_features()` in `src\release_defaults.hpp`.
`tools\hook_overlaps.py` checks offline that the defaults, and every feature at once, install with no routine detoured
twice and no write over another write or into a detour's first bytes. `tests\test_merged_build.py` runs it in the
suite, with mutations it must catch.

## Which features to enable first

The binaries in `build\` offer `1`, `2`, `4`, `8`, `64` on 4.6.0 (all five together: `79`) and refuse bits `16` and
`32`. Those two are in the binaries in `build-m51\`; see [Features 16 and 32](#features-16-and-32) below. Go one step per
game session:

| Step | FEATURES | What it changes |
| --- | --- | --- |
| 1 | `0` | Nothing. Checks that the game is recognised and every hooked routine is intact |
| 2 | `64` | Resource scaling helper (exact arithmetic replacement) |
| 3 | `1` | Byte comparison |
| 4 | `2` | String equality |
| 5 | `8` | Task-context lookup. This is the one whose engine layout changed in 4.6.0, so it is the most important live check |
| 6 | `4` | Economic batching (chunk cap left at native) |
| 7 | `79` | All five together |

## Features 16 and 32

`build-m51\` holds the same five features plus `16` (task timing; it observes and changes no calculation) and `32`
(modifier scratch-cache hits). Its standalone report is
`research\private\4_6_0_6b23d65a\validation_build-m51.json`. Use it only after the steps above are done, and load it
the same way, with `build-m51` in place of `build` in both paths. Continue one step per session:

| Step | FEATURES | What it changes |
| --- | --- | --- |
| 8 | `16` | Timing only. Then read the spans with `tools\capture_task_trace.py ... --module build-m51\stellaris_mt.dll` (see the README's task timing section) |
| 9 | `32` | Modifier scratch-cache hits |
| 10 | `127` | Everything |

## Feature 2048: fleet timing

`build-lane2\` adds `2048`, which times the engine's fleet and ship kernels (ship daily and monthly updates,
movement, auras, modifiers, upkeep, fleet orders) and changes no calculation. Use it to see what fleets cost: load a
save with many ships, inject with `2048` (or `2064` for `2048` plus `16`), let it run a few in-game weeks, then read
the spans with `tools\capture_task_trace.py ... --module build-lane2\stellaris_mt.dll`. The analyzer names task
ids 101 to 114. Its standalone report is `research\private\4_6_0_6b23d65a\validation_build-lane2.json`.

## Features 4096, 8192 and 16384: fleet and frame ports

`build-lane2\` adds three features adopted from stellaris-perf. Load them the same way, one per session, with
`build-lane2` in place of `build` in both paths:

| Step | FEATURES | What it changes | What to watch |
| --- | --- | --- | --- |
| 11 | `4096` | The ship micro update takes one fleet per work claim | Fleets move and fight as before |
| 12 | `8192` | Ships in combat read their fleet's combat table directly instead of a copy | Battles resolve as before, no crash in a large battle |
| 13 | `16384` | At most 10 frames a second while the game runs | The map updates in steps while running, and smoothly when paused |
| 14 | `28672` | All three | |

The standalone report is `research\private\4_6_0_6b23d65a\validation_build-lane2.json`.

## Features 8388608, 16777216, 33554432, 67108864 and 1099511627776: GUI caches

`build-lane2\` adds five GUI features adopted from stellaris-perf. They change only what the GUI shows, and only
for up to a second. Load them the same way as the steps above, one per session:

| Step | FEATURES | What it changes | What to watch |
| --- | --- | --- | --- |
| 15 | `8388608` | The fleet power numbers the GUI shows (fleet window, fleet manager, outliner, tooltips) are reused for up to a second | Select a large fleet: the window stays smooth. In a battle the power numbers may lag by up to a second |
| 16 | `16777216` | The upgrade button's "can afford" answer and its tooltip are reused for up to a second while you press nothing | The button changes at most a second after income arrives; after a click it updates at once |
| 17 | `33554432` | With the fleet manager open, its reinforcement list and navy usage refresh at most once a second | The reinforce cost and the navy usage text change within a second of a change |
| 18 | `67108864` | A tooltip is rebuilt only when the mouse moves, a key or button changes, the day changes, or 250 ms pass | Hover a large fleet and a ship: the tooltip stays right; while the game runs, numbers in an open tooltip may lag by up to 250 ms |
| 19 | `1099511627776` | With fleets selected, the cursor's and the hover indicator's "can move there" answer is reused for up to half a second | Move the mouse over reachable and unreachable systems: the cursor and the hover marker follow; after a border closes they catch up within half a second |

## Features 2199023255552, 4398046511104 and 8796093022208: the ship daily update and fleet upkeep

`build-lane2\` adds two features to every ship's daily self-update (fleet row 4 in
[Fleet Performance](research/Fleet%20Performance.md)) and one to the fleet upkeep pass (row 7). Steps 23 and 24 cache
the general path request for AI fleets and throttle the cursor's ETA path (in the same note), and step 25 skips
off-screen galaxy map systems. Load them one per
session, the same way:

| Step | FEATURES | What it changes | What to watch |
| --- | --- | --- | --- |
| 20 | `2199023255552` | A ship's daily experience update returns at once while its fleet is not in combat; exact | Fight a battle: ships still gain experience and reach veteran and elite as before |
| 21 | `4398046511104` | Full-strength AI ships at peace and out of combat recompute their repair rates on their empire's weekday only | AI fleets repair as fast as before after a battle; with many AI ships the daily tick is cheaper |
| 22 | `8796093022208` | The fleet upkeep pass reuses its logistics class answer for fleets of the same owner in systems of the same owner, within one run; exact | Fleet upkeep in the budget is the same as without it, docked, in own space, in friendly and in hostile space |
| 23 | `17592186044416` | AI fleets reuse a path request's answer within one day, until a hyperlane or border changes; your own fleets always compute | AI fleets still route around closed borders after a war starts (from the next day at the latest); your fleets move exactly as before |
| 24 | `35184372088832` | With a fleet selected, the ETA under the cursor is recomputed at most four times a second | Move the mouse over systems with a fleet selected: the ETA text never flickers and follows the target at once |
| 25 | `0,2097152` | In the galaxy view, systems off the screen no longer rebuild their map icons; a system coming into view rebuilds them on that frame | Pan and zoom quickly across a big galaxy: icons, owner colours, fleet counts and names are right the moment a system appears; no system shows another's icons |

## Features 2^62, 2^63 and second-word bit 42: the AI build plan and AddResource

Both build plan features and `numeric_resource_amount` are on by default. The build plan pair changes what AI empires
build, never a save; `numeric_resource_amount` only matters for amounts above two billion units. In the profile, expect
nothing measurable from either: they are correctness fixes. Roll back by turning them off in `stellaris_mt.ini`.

## Second-word bits 43 and 44: AI pulses on their own day, and the AI threat day cache

Both are on by default. `pulse_spread` moves each AI empire's monthly and yearly pulse events to its own day: in the
profile, expect a lighter first day of each month, not a lighter month. `ai_threat_day_cache` makes repeated AI threat
questions about the same system on the same day free. Neither changes a save. Roll back by turning them off in
`stellaris_mt.ini`. A live test should watch that AI empires still react to events and threats as before.

## Second-word bit 45: the scripted trigger cache

`scripted_trigger_cache` is on by default. Inside one AI empire's AI update, a scripted trigger asked again at the same
place in script for the same scope is answered from that update's memory; nothing is kept between updates. In the
profile, expect the AI update to cost less where the AI asks the same building, job or decision conditions many times.
It changes no save and no answer. Roll back by turning it off in `stellaris_mt.ini`. A live test should watch that
AI empires still build, staff and decide as before.

## Second-word bit 22: AI paths kept across days

`path_keep_days` is on by default and works with step 23 (`path_day_cache`). An AI fleet's path is no longer thrown
away every morning: it is kept until something the engine's path search reads changes (a war, peace, closed borders,
hostile presence the engine notes, intel, a storm, a hyperlane or a border). A path that crossed systems where the
AI watches live fleets is still kept for one day only. Your own fleets always compute. In the profile, expect fewer AI
path searches on quiet days. It changes no save. Roll back by turning it off in `stellaris_mt.ini`. A live test should
watch that AI fleets still route around closed borders and storms, and stop doing so once borders open or a storm
leaves.

## Second-word bit 23: route lines of your selected fleets

`route_line_throttle` is on by default. Every drawn frame the map drew each selected fleet's route line from a fresh
path search; now a route is kept for a quarter of a second and drawn again. In the profile, expect the main thread to
spend less time per frame while you have fleets selected. It changes no save and no order. Roll back by turning it off
in `stellaris_mt.ini`. A live test should watch that a selected fleet's route line follows a new order at once, and
that a moving fleet's line never trails it for more than a moment.

## Second-word bit 24: one GUI pass a game day at the fastest speed

`frame_day_batch` is on by default. At the fastest speed a frame ran half a day of ticks, then the whole GUI pass and
the draw; now it runs the rest of the day first, so the GUI and the draw run once a game day. A day that takes longer
than 100 ms keeps two GUI passes, as before. Other speeds and the paused game are unchanged. In the profile, expect the
main thread's GUI share to fall and the seconds per game day at the fastest speed to drop
(`tools/hotspot_compare.py` splits the frame by call). It changes no save. Roll back by turning it off in
`stellaris_mt.ini`. A live test should watch that pause, the speed buttons, clicks and event pop-ups still answer at
once at the fastest speed, and that pausing on an event or a message still stops the game within a day of it.

## Second-word bit 26: engine work that repeats without getting anywhere

`spam_guard` is on by default.
- **What it does.** When a guarded operation runs more than 64 passes in a game day for one empire without reaching
  its goal, that empire's operation gets 2 passes a day until it reaches its goal, until something changes what it
  reads, or until a load. The first guarded operation is the ethics repair, which a mod's faulty ethics can make spin
  its whole 1,000 passes every day.
- **The numbers** are in `stellaris_mt.ini`'s `[spam_guard]` section.
- **The log.** `stellaris_mt.log` gets one `spam_guard` line per operation every 30 game days, and a line for each trip
  and each lift.
- **In the profile,** expect the call at `0x7bec90` in `CCountry::DailyUpdate` to fall to a few million cycles a day
  where an empire was spinning; elsewhere nothing changes.
- **Saves and rollback.** It changes no save. Roll back by turning it off in `stellaris_mt.ini`.
- **A live test should watch** that an empire over its ethics points still has valid ethics, and that a trip line names
  only empires that really were stuck. `research/Spam Guard.md` gives the lines to expect on the 61-mod save.

## The one test sitting

`tools/owner_sitting.ps1` runs the test sitting, in this order: the combined A3
diagnostic (`0,1` with all four candidates and `save`, ending with one save by the tester), a pause in which the tester
reads the diagnostic and writes `sitting_go.json` (features to add, save sections to split), the modded profile
(`smt_inject.exe ... defaults+name+...` on the merged build, the go's save sections in
`stellaris_mt_save_parallel.ini` beside the DLL for that session only) and the vanilla profile, one game session each,
every one from a fresh copy of the same save. Without a go in time, the modded profile runs on the release defaults. It reads the game date from the process
(read-only) and times exactly the same game days in A and B, so `summary.json` compares seconds per game day. It backs
up the settings files and the save's whole folder, writes into the game folder only in step P (below), and restores and checks
everything by hash at the end; the results stay in `research\private\<build>\owner_sitting_<date>\`.
`-ManageDefender` (elevated) adds and removes per-file Defender exclusions for the three files it runs; it is not
needed while the project folder is excluded. `tests/test_owner_sitting.py` runs the whole sitting dry, against a
stand-in game and injector, from both PowerShell editions, including a pause in which `tools/sitting_go.py` makes the go.

**The go** (I9): in the pause, run `.\.venv\Scripts\python.exe tools\sitting_go.py <results folder>`. It reads
`step_C\a3_combined.jsonl` and the kit's analysis of it, checks they agree, and writes `sitting_go.json` with every country
piece that opened a window and reads clean (or clean apart from the random generator) and every save section whose window
ran and reads clean, plus `save_split` when there is one. `sitting_go_reasons.json` beside it says why each switch is in or
out. A run with dropped trips, protection failures, no totals line or no heap fence switches nothing on
(`--allow-unfenced` accepts a `-WithoutHeap` run). Regions the system would not let the fence protect are named in the
log (`unfenced` lines): up to `--max-unfenced` (16) of them a run are accepted and listed; a hole the totals count
but no line names refuses the run. `tests/test_sitting_go.py` checks it on synthetic logs, and with `--mutations` that each
of its rules is needed.

**Main-thread CPU per game day**. Every timed window also reads each game thread's cycles and CPU time at each
date change (read-only). Each step's `cpu` in `summary.json` gives:
- `main_thread_cpu_seconds_per_day` and its per-day median;
- `main_thread_busy_share`, the main thread's CPU time over the wall time;
- the process total.

The comparison adds `main_thread_cpu_speedup`, the simulation's cost B against A, even where the wall clock would be
paced. The first sitting had the main thread about 95 % busy at the fastest speed in both A and B, so there was no floor
per day (`research/Save Watch Crash.md`, section 4).

**The save watch's re-run**. The first sitting's save under `save,heap` crashed the game in Windows'
CoreMessaging.dll: another thread's system call failed on a fenced page. The save watch now stops every other thread of
the process for each section window (`src/world_stop.*`). Re-run it alone:

    powershell -ExecutionPolicy Bypass -File tools\owner_sitting.ps1 -Save "<save>" -Steps C -SaveOnly -DiagnosticDays 1 -BuildDirectory build-lane3

Then run `tools\sitting_go.py` on the results folder. `step_C\save_watch.jsonl` is the DLL's line for the save: windows,
stops, refusals and early resumes. `research/Save Watch Crash.md` has the cause, the fix and what is left.

**The player install, step P** (I10). Steps B and C inject, so they never test the way a player runs the mod.
Step P puts the three player files (`winmm.dll`, `stellaris_mt.dll`, `stellaris_mt.ini` from `-PlayerFiles`, a build
folder or a release folder) beside `stellaris.exe`, injects nothing, and times the same warm-up and days as B. It
fails unless the loader's `stellaris_mt.log` from that start says `status 0 (ok)` and the game has loaded both files,
with the bytes it copied. A game that exits before the save's date can be read fails the step and leaves
`step_P\startup_crash.json` (exit code, the Application log's crash events) with copies of the Windows Error Reporting
folders (`wer\`) and the game's own crash folders made since the step began. It never asks for a pause. Afterwards the
files go, anything they replaced is put back and checked by hash, and the loader's log stays with the step. The
comparison adds `player_speedup` and `player_main_thread_cpu_speedup`, vanilla against P:

    powershell -ExecutionPolicy Bypass -File tools\owner_sitting.ps1 -Save "<save>" -Steps P,A -ProfileDays 18250 -PlayerFiles build-merged

Before any step the kit refuses a game folder that already holds `winmm.dll` or `stellaris_mt.dll`, unless step P is the
only step: a leftover loader would mod the vanilla step. **The injection pause** (steps B and C) no longer waits for
Enter: the first instruction of the step names it, and the kit beeps until the date stands still. A pause more than
`-PauseGraceDays` (90) game days after the request fails the step with nothing injected, since the profile would no
longer start at the save's date. The kit only ever looks at the `stellaris.exe` at `-GameExe`, so a dry run never sees
the real game, even while it runs. `tests/test_owner_sitting.py` runs step P dry with the real loader and the loader
test's stand-in extension. The stand-in game has the game's start-up shape, so the loader finds its WinMain. Its worlds
live in `<build>\owner_sitting_worlds\`, inside the project's Defender exclusion: in the system temporary folder
Defender's machine-learning heuristic quarantines `winmm.dll` (`Trojan:Win32/Bearfoos.A!ml`, 2026-11-29).

**The release folder** (I4). `tools/package_release.ps1 -BuildDirectory <build>` writes `release\` (ignored by
git): the build's three player files, copied and checked by hash, `RELEASE_README.md` (the project's, without its draft
note, plus the version, the game build and each file's SHA-256) and `SHA256SUMS`. It packages only a build whose DLL
has a passing suite record (`research\private\<build id>\validation_<build folder>.json`), and refuses an output
folder that holds anything it did not make. It neither zips nor publishes. `tests/test_package_release.py` checks it.

**The narrow re-verify of projects and diplomacy**: one 31-day run with `projects,diplomacy,heap` and no save.
`research/A3 Diagnostic Run.md`, *The narrow re-verify*, has the injector line and the three commands that read it.

## Second-word bit 46: the save split

`save_split` is on by default since the sitting's save watch of 2026-11-27, which read 62 of the 71 sections clean; the
manifest marks those 62 parallel. With it on, the save sections the manifest (or,
for the sitting, `stellaris_mt_save_parallel.ini`) marks parallel are written on worker threads when the save's writer
returns, and spliced in their order. The first save of a session writes them both ways and compares them; a difference
turns the split off for the session. In the profile, expect a shorter save pause, never a different save file. Roll back
by turning it off. A live test should load a save written with it on, and compare it byte for byte with one written
with it off at the same paused moment.

## Second-word bit 2: the research split

`research_split` is off by default since 1.4: the game computes research only once a month, so it saves almost
nothing. The game's research daily update computes research on its research day only, day 1 of every 30-day month
(`ResearchCadenceLayout::month_days` and `research_day`, which `tools/verify_research_cadence.py` reads from its
instructions). Turned on, on that day, at the first empire's research update, every AI empire's research speed
modifiers are computed on worker threads; the rest of the day's research runs as before, and no other day runs a pass.
In the profile, expect one short burst of worker activity at the start of each research day, and the research update to
cost less that day. Its `activity research_split` line counts the values handed back, the passes (one a month) and the
empires computed on the main thread. A run that the safety net discards is computed again at
once on the main thread, so discards cost time, never a wrong value. The DLL keeps the counts: `SMT_ResearchSplitCounts`
reports passes, kept and discarded runs and why. Roll back by turning it off in `stellaris_mt.ini`. A live test
should watch for a stutter at the change of day and for any error popup.

## Second-word bits 2 to 6: the country pieces and ships monthly

`piece_research`, `piece_detection` and `ships_monthly` are off by default and stay off until the A3 sitting reads clean
for their piece (`research/A3 Diagnostic Run.md`, *Reading the result*). `piece_projects` and `piece_diplomacy` read
clean in the sitting of 2026-11-27 (`research/Sitting 2026-11-27.md`), but are off by default since 1.4:
- `piece_projects` races the engine during new games. A situation that ends on a worker sends modifier changes into a
  set the engine writes from other threads, and under the Windows heap that corrupted the heap.
- `piece_diplomacy` can reach the same engine path when a federation law vote passes, and it has no mid-game time on
  the Windows heap behind it.

That sitting, like every long run before 1.4, ran with `mimalloc_heap` on, which hides such a race. Turned on,
a piece runs for every AI empire on worker threads at its first call of the day, and ships monthly runs every fleet's
monthly work on the safety net. In the profile, expect one burst of worker activity per piece at the start of each day
(for ships, of each month), and a shorter country loop. `SMT_CountryPieceCounts` and `SMT_ShipsMonthlyCounts` report
passes, empires or fleets, skipped calls, deferred and refused posts, and the net's counts. Roll back by turning the bit
off in `stellaris_mt.ini`. A live test should watch for an error popup, a message that arrives twice or never, and a
stutter at the change of day.

## What to measure

For each step, unpause at the fastest speed and let the save run for about ten in-game years:

- **Stability:** no crash, freeze or error popup. If the game crashes, write down the step and the in-game date.
- **Sanity:** economy, pops and fleets look the same as without the DLL. Make a save at a fixed date, for example
  1 January of a chosen year, in both a baseline session (no DLL) and the feature session. Then compare stockpiles,
  income and planet counts. Any difference is a finding to report, not something to assume is harmless.
- **Speed, only after steps 1 to 7 are stable:** time how long ten in-game years take, with the same save and settings.
  Alternate baseline and feature runs, at least five of each. Close other heavy programs. Report the median of each.

Save the injector output line from every run. Note the time, the step and what happened.

## Single-player only

The mod refuses multiplayer. The injector exits with code 9 ("REFUSED: the game is in a multiplayer session") and the
DLL returns `"initialization_status":8` if the game is in a multiplayer session. Both read the game's own
`is_multiplayer` answer. Parallel features (bit 128 and up, once they exist) also stop splitting work if the session
becomes multiplayer later.

## How to roll back

Close the game and start it again without running the injector. Nothing in `D:\SteamLibrary\steamapps\common\Stellaris`
or in your documents was changed, so there is nothing to restore except the save copies you tested on. Never load a save
made during a test session into your real campaign.
