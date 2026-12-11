# Testing

What the test suite covers, how to run it on each game build, and how to test a build in the game.

## The suite

`tools/test.ps1` runs every test against one build folder for one game build, and writes a JSON record. Run it once for
each supported build:

```powershell
pwsh -File tools\test.ps1 -BuildId 4_6_1_9b78ebc2 -FixtureDirectory research\private\4_6_1_9b78ebc2 -BuildDirectory build-merged -ReportPath research\private\4_6_1_9b78ebc2\validation_build-merged.json
pwsh -File tools\test.ps1 -BuildId 4_6_0_6b23d65a -FixtureDirectory research\private\4_6_0_6b23d65a -BuildDirectory build-merged -ReportPath research\private\4_6_0_6b23d65a\validation_build-merged.json
```

- The record must say `passed`. `tools/package_release.ps1` looks for it at
  `research\private\<id>\validation_<build folder>.json`, so keep `-ReportPath` as shown.
- Use PowerShell 7 (`pwsh`). Under Windows PowerShell a Python test's progress output on stderr can abort the run.
- The suite stops at the first failing test. After a fix, run the whole suite again.
- The build folder must be the one `tools\build.ps1 -OutputDirectory` wrote, and it must sit inside the project folder.
- `-SkipInjectionTest` skips the test that injects into a test process, for when Defender quarantines its test
  payload. The record shows it as skipped, not passed.

To run one test by hand, set what `test.ps1` sets first. Without `SMT_TEST_BUILD=<build id>` a fixture test keeps
4.6.0's addresses. Without `SMT_WARNING_FILE=<a temp file>` a loader that refuses to start shows its warning box. And
`SMT_NO_CONSOLE=1` keeps the start-up console closed.

### What it covers

- Each feature against the engine's own code. The fixture tests run the mod's replacement and the engine's routine, extracted
  from your own copy of the game, on the same inputs, and many of them carry mutations they must catch.
- The loader, in every start case (`tests/loader_test.cpp`), the stable loader included. It checks the start report
  file each time and records the console's command line (`SMT_CONSOLE_FILE`) instead of opening it.
- The start report: its text (`tests/start_text_test.cpp`, with verdicts, rows and links) and the rows the DLL gives
  (`tests/locate_report_test.cpp`).
- The whole start (`tests/start_all_test.cpp`). It maps the build's real executable and starts every feature the bench
  runs at once, so a clash between features shows up. It writes the real start report of each build, and with
  `--clash` shows the changed feature as not located and off.
- Self-location (`tests/test_self_locate.py`, `tests/test_self_locate_start.py`) and all-or-nothing start-up
  (`tests/test_all_or_nothing.py`).
- The merged build (`tests/test_merged_build.py`). `tools/hook_overlaps.py` checks offline that the release defaults,
  and every feature at once, install with no routine detoured twice and no write over another write or into a detour's
  first bytes. It also checks that `FEATURES.md` is current.
- The release package (`tests/test_package_release.py`).
- The reproducible build (`tests/test_reproducible_build.py`). It rebuilds the shipped files with
  `tools\build.ps1 -ReleaseOnly` (plus `-Stable` when the folder's loader is the stable one) into `<build>-reproduce\`,
  and fails unless each file is byte for byte the build folder's and none names the checkout's folder, the toolchain's
  or the home folder. The build stores no link time (lld's `/Brepro` stamps a hash of the image) and no folder path
  (`-ffile-prefix-map`), so the same commit and toolchain give the same bytes anywhere. It takes about two minutes.
- The tools: the porter, the run watcher, the timed test kit, the profiling and bench reports, the A/B kit, the
  installer and the code audits each have a test.

It doesn't cover what only the game can show: real injection, the game's real thread-local data, authoritative
economic results, exception paths, saves, and late-game speed. That's what the in-game test is for.

### Fixtures

The tests read fixtures extracted from your own copy of the game, into `research\private\<build id>\`. No game file is
in this repository. `tools\port_new_build.py --fixtures` makes them for a new build, and
`tools\refresh_build_fixtures.py` makes them again for a build you already have
([`UPDATING.md`, step 5](UPDATING.md#5-build-and-test)). The whole-start test also needs the build's own
`stellaris.exe` in `research\private\<id>\exe\`.

## Release defaults and the stable set

A development build reads `stellaris_mt.ini`. Its defaults come from one function, `release_features()` in
`src\release_defaults.hpp`: every feature the build offers, except the observers (`task_trace`, `fleet_trace`), the
injector-only `country_write_watch` and the features still waiting for evidence. [FEATURES.md](../../FEATURES.md) lists
every bit, its default and its test.

- `tools\build.ps1` writes the defaults into the build folder's `stellaris_mt.ini` with `smt_settings.exe`.
  `smt_settings.exe <build id> <file>` writes them again, and `smt_settings.exe <build id> --mask` prints the two mask
  words.
- `smt_inject ... defaults` starts the same set.

The stable release reads no settings file. Its loader, `winmm_stable.dll`, starts exactly the build's stable set from
the manifest, all of it or nothing.

## Testing in the game

Use a copy of a non-Ironman single-player save made on that game build, ideally a developed mid- or late-game galaxy.
Keep the original untouched. Never test in multiplayer, in Ironman, or for achievements.

### With the loader

This is how players run it. Back up anything already next to `stellaris.exe`, then copy the build's files there: the
stable package's `winmm.dll` and `stellaris_mt.dll`, or for a development build those two plus `stellaris_mt.ini` from
the build folder. Start the game normally.

The loader starts the mod at the game's `WinMain`, after the C runtime. A good start logs `status 0 (ok)` in
`stellaris_mt.log`, and `stellaris_mt_start.txt` reads `Start: ok`. `status 9` means something started the DLL before
the runtime and it refused. A log line saying `WinMain` can't be found means the executable's start has a shape the loader
doesn't know, and nothing started.

### With the injector

A development build can also be loaded into a running game, with no files in the game folder. Start the game, load the
save and pause, then from the project folder:

```powershell
$game = (Get-Process stellaris).Id
.\build-merged\smt_inject.exe $game "$PWD\build-merged\stellaris_mt.dll" defaults
```

- In place of `defaults`, give a feature mask: the first word, then a comma and the second word, for example `79,0`.
  `defaults+tech_scan+mega_scores` adds features by their settings-file names.
- Success prints `"completed":true` and `"initialization_status":0`. Anything else means nothing is active: note the
  output and close the game.
- Before loading anything, the injector refuses an unknown executable ("Unsupported executable") or a feature the build
  doesn't offer ("not qualified"). Inside the game, status 3 means the hooked code isn't what was reviewed.
- The DLL starts once per game process. To change features, close the game and start it again.
- The country write watch (second word, bit `1`) takes more arguments: see
  [research/A3 Diagnostic Run.md](../../research/A3%20Diagnostic%20Run.md).

### What to watch

Let the save run at the fastest speed for a good while, ideally about ten game years.

- Stability: no crash, freeze or error popup. If it crashes, note the in-game date and what was happening.
- Sanity: economy, pops and fleets look the same as without the mod. Make a save at a fixed date in a session without
  the mod and in one with it, then compare stockpiles, income and planet counts. Any difference is a finding to report,
  not something to assume is harmless.
- Speed: only once it's stable, by the rules in [`DIRECTION.md`, How to test](../DIRECTION.md#how-to-test).

Some features change what you see, on purpose:

| Feature | What's expected | What would be wrong |
|---|---|---|
| `render_cap` | The map draws at most 10 frames a second while the game runs, at full speed when paused. | Choppy map while paused or in menus. |
| `fleet_power_cache`, `fleet_upgrade_cache`, `fleet_reinforce_throttle` | Fleet power numbers, the upgrade button and the fleet manager's reinforcement list can lag by up to a second. | A value that stays stale longer, or a button that doesn't update right after a click. |
| `tooltip_cache` | An open tooltip's numbers can lag by up to 250 ms while the game runs. | A tooltip showing another object. |
| `cursor_path_cache` | The cursor's "can move there" answer can lag by up to half a second after a border closes. | A cursor that never catches up. |
| `path_day_cache`, `path_keep_days` | AI fleets still route around closed borders and storms, from the next day at the latest. Your own fleets always compute. | AI fleets walking into closed borders for days. |
| `route_line_throttle` | A selected fleet's route line follows a new order at once. | A line that trails a moving fleet for more than a moment. |
| `spam_guard` | When one empire's ethics repair runs more than 64 passes in a day without reaching its goal, it gets 2 passes a day until it gets there, something it reads changes, or a save loads. The other guarded loops have their own limits. `stellaris_mt.log` gets a line per guarded operation every 30 game days, and one per trip and lift. | Invalid ethics, or a trip line naming an empire that wasn't stuck. |
| `save_split` | Saves are written faster. The first save of a session is written both ways and compared, and any difference turns the split off for that session. | A save that differs from one written with it off at the same paused moment. |

## The timed test kit

`tools/owner_sitting.ps1` runs a timed comparison in the game, one game session per step, each from a fresh copy of
the same save. It reads the game date from the process (read-only) and times exactly the same game days in each step,
so `summary.json` compares seconds per game day. It also reads each game thread's CPU time at each date change, so each
step's `cpu` gives the main thread's CPU seconds per day, its busy share and the process total.

- Steps: `A` is vanilla, `B` the modded profile by injection, `C` the write-watch diagnostic, and `P` the player
  install. Step `P` puts the three player files next to `stellaris.exe`, injects nothing, and times the same days as
  `B`. It fails unless the loader's log says `status 0 (ok)`, and if the game exits early it keeps
  `step_P\startup_crash.json` with the crash events and Windows Error Reporting folders.
- After step `C` it pauses for the go: `.\.venv\Scripts\python.exe tools\sitting_go.py <results folder>` reads the
  diagnostic and writes `sitting_go.json`, with each switch it turns on and `sitting_go_reasons.json` saying why. A run
  with dropped trips, protection failures, no totals line or no heap fence turns nothing on.
- It backs up the settings files and the save's whole folder, writes into the game folder only in step `P`, and puts
  everything back and checks it by hash at the end. Results stay in `research\private\<build>\owner_sitting_<date>\`.
- It refuses a game folder that already holds `winmm.dll` or `stellaris_mt.dll`, unless `P` is the only step, since a
  leftover loader would mod the vanilla step.
- `-ManageDefender` (elevated) adds and removes per-file Defender exclusions for the three files. It isn't needed while
  the project folder is excluded.

The player install against vanilla, over 50 game years:

```powershell
powershell -ExecutionPolicy Bypass -File tools\owner_sitting.ps1 -Save "<save>" -Steps P,A -ProfileDays 18250 -PlayerFiles build-merged
```

The save watch alone, then the go:

```powershell
powershell -ExecutionPolicy Bypass -File tools\owner_sitting.ps1 -Save "<save>" -Steps C -SaveOnly -DiagnosticDays 1 -BuildDirectory build-merged
```

`tests/test_owner_sitting.py` runs the whole kit dry against a stand-in game, injector and loader, from both PowerShell
editions. Its stand-in worlds live in `<build>\owner_sitting_worlds\`, inside the project's Defender exclusion, because
in the system temp folder Defender quarantines the test's `winmm.dll`.

## Single player only

The mod refuses multiplayer. The injector exits with code 9 ("REFUSED: the game is in a multiplayer session") and the
DLL returns `"initialization_status":8`. Both read the game's own `is_multiplayer` answer. If a session turns
multiplayer later, the parallel features run the engine's original code (`src/parallel_guard.hpp`).

## Rolling back

After an injected test, restart the game without the injector; nothing in the game folder changed. After a loader test,
close the game and delete the mod's files, or put your backup back. Never load a save from a test session into your
real campaign.
