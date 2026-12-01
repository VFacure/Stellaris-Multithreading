# Running the profiler with an AI assistant

This file is the step-by-step manual for an AI assistant (or a person) running the profiler for a player. Follow it
in order. `docs/design.md` is the source of truth for what the tool does; this file tells you how to use it for a person.

## Goal

Tell a Stellaris player which of their mods, and which scripts inside those mods, cost the most game time, using
the game's own script profiler. Then explain what that means and what they can try next.

The tool is `msp`, run as `python -m msp <command>` from the `profiler` folder. It needs Python 3.11 or later and
nothing else. There is nothing to install.

## 1. Decide what to do

Ask or check these in order. Stop at the first that applies.

1. **The person gave you the two log files** (`script_profiling.log` and `script_profiling_summary.log`), or a
   folder holding them. Analyze only (section 2). Ask how many game days the profiler was on, and whether the mod
   list has changed since the logs were written.
2. **The logs are already in the game's `logs` folder**
   (`Documents\Paradox Interactive\Stellaris\logs\`) and the person confirms they come from the game and mod list
   they want measured. Analyze only (section 2).
3. **Otherwise**, run a capture (section 3). You need a save and a number of game days.

Never guess which mod list produced a set of logs. If the person changed their mods after the logs were written,
the report will charge time to the wrong mods. Use `--dlc-load` with the mod list that was active, or capture again.

## 2. Analyze existing logs

```text
python -m msp analyze [--logs DIR] [--dlc-load FILE] [--documents DIR] [--game DIR] [--days N] [--out DIR] [--top N]
```

| Flag | Meaning | Default |
|---|---|---|
| `--logs DIR` | Folder holding the two log files. | The game's `logs` folder. |
| `--dlc-load FILE` | The mod list (a `dlc_load.json` file) that was active when the logs were written. | The person's current `dlc_load.json`. |
| `--documents DIR` | The Stellaris user folder (`Documents\Paradox Interactive\Stellaris`). | Found automatically, or `MSP_DOCUMENTS_DIR`. |
| `--game DIR` | The Stellaris install folder. | Found through Steam, or `MSP_GAME_DIR`. |
| `--days N` | Game days the profiler was on. Adds milliseconds per game day to the report. | None. |
| `--out DIR` | Where to write `report.md` and `report.json`. | `out/<date>_<time>`. |
| `--top N` | Rows in each ranked list. | 20. |

Typical calls:

```text
python -m msp analyze --days 30
python -m msp analyze --logs "C:\path\to\logs" --dlc-load "C:\path\to\dlc_load.json" --days 30
```

`analyze` runs on any system, but it needs the mod files that the game loaded, so it can tell who defines each
script. If the mods are not on this machine, most time will show as unattributed.

Then go to section 4.

## 3. Run a capture

A capture needs Windows, Stellaris installed through Steam, and the person's agreement to start the game.

### Before you start

1. Ask which save to use. Make or ask for a **copy** of it **in the same campaign folder** under
   `Documents\Paradox Interactive\Stellaris\save games\<campaign>\`; the capture refuses a save anywhere else,
   because the game only loads saves from there. Keep the date in the copy's name (for example
   `2250.03.01 copy.sav`) so the capture can read the starting date from it. Never use an Ironman save or a game
   where the person cares about achievements: the console warns that debug commands disable achievements for that
   game.
2. Choose the game days. At least 30 days, so monthly pulses are included. Longer spans even out noise; yearly
   events only appear if the span covers a year. The game runs several times slower while the profiler is on, so
   time a few game days at the fastest speed first and tell the person how long the whole span will take.
   While profiling, a heavily modded game can take several seconds per game day and only reads the keyboard
   between days, so it looks frozen and Windows may call it "not responding". It is still running: give each key
   press time to land, and never close it before the logs are written. Its memory also grows the longer the
   profiler runs, because every timing is kept until the dump, so prefer tens of minutes to hours.
3. Make sure Stellaris is not running. The capture refuses to start if it is.
4. Use a new, empty capture folder. The capture refuses a `--out` folder that is not empty; the default is a new
   timestamped folder.

### The command

```text
python -m msp capture --save PATH --days N [--dlc-load FILE] [--out DIR] [--no-analyze]
```

| Flag | Meaning | Default |
|---|---|---|
| `--save PATH` | The save file to load (a copy, in its campaign folder). Required. | |
| `--days N` | Game days to profile. Required. | |
| `--dlc-load FILE` | A mod list to use for this capture only. The person's own list is restored afterwards. | The person's current `dlc_load.json`. |
| `--out DIR` | The capture folder. Must be empty or new. | `captures/<YYYY-MM-DD_HHMM>`. |
| `--no-analyze` | Collect the logs without running `analyze`. | Off. |

The capture runs until the person has closed the game, which takes as long as the game days do. If your tool runs
shell commands in the foreground with a time limit, start the capture in the background and read its output as it
goes.

What it does, in its own numbered steps:

1. Checks the save, makes the capture folder, backs up `dlc_load.json`, `continue_game.json` and `settings.txt`
   into `backup/` and checks the copies by hash.
2. Sets the mod list for the capture and points the main menu's Continue at the save.
3. Starts Stellaris and prints the in-game steps (below). It then waits for the signal that the profiler is on.
4. Counts game days, from the game's memory (read-only) for known game builds, otherwise from autosave file names,
   which lag by up to one autosave interval. When the days have passed it beeps and prints a line asking to stop
   the profiler.
5. Detects the end by itself: when the game has rewritten both log files and they stop growing, it copies them into
   `logs/`. No signal is needed for the end.
6. Asks for the game to be closed (main menu, Quit), because Stellaris can rewrite `settings.txt` when it exits.
   Once the game has closed, it restores the three files and checks them by hash against the backups.
7. Lists new files the game wrote in the save folder (autosaves, for example) and leaves them in place.
8. Writes `capture.json` (save, mod list, days requested and measured, clock source, hashes, restore result, new
   files) and, unless `--no-analyze`, runs `analyze` into `report/` inside the capture folder, with the measured
   days.

Exit codes: `0` logs collected (and analyzed); `1` the capture stopped (an error, a refusal, or the game exited
before the logs were written); `130` interrupted with Ctrl+C. In every case after the backup, the files are
restored before it exits.

### Signalling that the profiler is on

- In an interactive terminal, the capture waits for Enter.
- Without an interactive terminal, it prints the exact path of a file named `started` in the capture folder and a
  command to create it (`type nul > "...\started"`). Create that file once the console has answered
  "Script Profiler started". The capture prints where to signal; use exactly what it prints.

### Doing the in-game steps

The capture prints these steps; they are the same whoever does them:

1. At the main menu, click Continue. Some mods replace the main menu and Continue may be missing or name another
   save; then use Load Game and pick the save the capture named.
2. When the save has loaded, open the console. The key depends on the keyboard layout: `` ` `` on a US layout, `'`
   on a Brazilian ABNT layout, and other keys on other layouts (the capture names some).
3. Type `script_profiler` and press Enter. The console answers that the profiler started, and warns about
   achievements. Close the console. Signal the capture.
4. Set the fastest game speed and unpause. Do not open menus or run other console commands.
5. When the capture says the days have passed, pause, open the console, type `script_profiler` again and press
   Enter. The console answers that it is dumping data. The capture notices the logs by itself.
6. When the capture asks, quit the game from the main menu.

**If you can operate the screen** (a computer-use or desktop-control tool), do these steps yourself, one at a time,
and confirm each with a screenshot before signalling the capture.

**If you cannot operate the screen**, relay each step to the person in plain words, wait for them to say it is
done, then signal the capture yourself (create the `started` file, or press Enter if you hold the terminal). Tell
them the console key for their layout and the exact text to type.

### If something goes wrong

- Read the capture's last lines. It says whether the files were restored and match their backups by hash. If it
  prints `NOT RESTORED`, tell the person at once; the backups are in the capture folder's `backup/`, and copying
  them back to the Stellaris user folder undoes the change.
- If the capture process was killed outright, it could not restore anything. Tell the person, and with their
  agreement copy the three files from `backup/` back to the Stellaris user folder (with the game closed).
- If the game exited before the logs were written (a crash or an early quit), the capture exits with `1`. Capture
  again.
- If the capture lists new files in the save folder, leave them. Tell the person they exist; they decide whether to
  delete them.

## 4. Check the report before you explain it

Open `report.md` (or `report.json`) in the output folder. Check these before saying anything about the results:

1. **Totals check.** It must say "Passed". It confirms that both ways of charging time give the same total, that
   entry points the profiler timed normally add up to their logged totals, and that the two log files agree. If it
   failed, do not present the split as fact; say so and report the problem.
2. **Profiler anomalies.** The totals check also says how many nodes logged less time than the scripts under them.
   Entry points above them are marked `[+]`, and the report's total is then larger than the total in the logs; the
   report states both. This is how the profiler logs some work, not an error. Mention it if those entry points rank
   high.
3. **Unattributed.** Time the tool could not charge to any mod is listed, never dropped. The first lines of the
   report give its share. If it is large, the ranking is incomplete. Common causes: the wrong mod list, mods
   missing from this machine, or names the game cut at 100 characters. Say how large it is.
4. **Index warnings.** These name mods the tool could not find or read. Every warning is a mod whose time may be
   unattributed. Mention them.
5. **The span.** Confirm the report covers the days you expected. Without `--days` there are no per-day figures.

`docs/reading-the-report.md` explains every section.

## 5. Explain the results to the player

Write for a player, not a programmer. Keep it short.

1. **Lead with the top three mods by own code**, from "Mods by own code". The base game is in that table too and
   often ranks high; name its share, but pick the top three mods after it. For each, name the scripts of theirs
   that cost the most (from "Costliest entries per mod") and their share of total script time.
2. **Say where content and code differ.** If a mod's entry point time is much larger than its own code time, its
   content runs scripts that belong to others (often the base game's). If it is much smaller, the mod's scripted
   triggers or effects run inside other content, often base-game checks. Use the example in
   `docs/reading-the-report.md` if it helps.
3. **Say what the numbers mean.** They are shares of script time, measured on this save, over this span, with the
   profiler's own overhead included. Compare mods with each other, not with an unprofiled game.
4. **Say what they do not mean.** Script time is not all of the game's work: rendering, pathfinding and other engine
   work are not measured. A high share does not prove a mod is broken or badly written; big mods do more work.
   Hits and ms per hit tell whether something is costly because it runs often or because each run is expensive.
5. **Suggest concrete next steps**, for example:
   - Try the same save without the top mod and see whether the game feels faster.
   - Check whether a compatibility patch exists when the report shows one mod overriding another's costly content.
   - Report to the mod author, listing the entry points and scripts the report names, their share of time, hits,
     the game version, and the span measured.
   - Capture again on a later save or a longer span if the ranking matters for a decision.

Point the player to `report.md` for the full tables.

## Never do these

- Never edit, move or delete the person's mod files.
- Never delete saves, including the new ones a capture lists.
- Never leave the person's `dlc_load.json` changed. Confirm the capture says the files are restored.
- Never claim a mod is "broken" or "bad" from timing alone.
- Never run a capture on an Ironman save or an achievement run the person cares about.
- Never run console commands other than `script_profiler` during a capture.
- Never inject into, patch or write to the game folder or the running game.
- Never copy figures from a report into the docs. Docs describe; reports hold numbers.

## Working on the code

- `docs/design.md` describes the modules, interfaces, commands, the report's content and the exact log format. Keep
  code and docs in line with it.
- Standard library only, Python 3.11 or later.
- Tests use small invented fixtures under `tests/fixtures`. Never add real logs, saves or third-party mod files.
- Run the tests from the `profiler` folder:

```text
python -m unittest discover -s tests
```
