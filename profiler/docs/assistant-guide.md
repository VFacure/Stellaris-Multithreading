# Running the profiler with an AI assistant

For an AI assistant, or a person, running the profiler for a player. Follow it in order.
[design.md](design.md) is the reference for what the tool does.

The goal: find which of the player's mods, and which of their scripts, cost the most game time, then explain it and
suggest what to try. The tool is `msp`, run as `python -m msp <command>` from the `profiler` folder, with Python 3.11
or later and nothing else.

## 1. Decide what to do

Take the first that applies:

1. You have the two logs (`script_profiling.log`, `script_profiling_summary.log`): analyze (section 2). Ask how
   many days the profiler ran and whether the mods changed since.
2. The logs are in `Documents\Paradox Interactive\Stellaris\logs\` and the player confirms they're from the game and
   mods to measure: analyze.
3. Otherwise, capture (section 3). You need a save and a number of days.

Never guess which mod list produced a set of logs; with the wrong list, time goes to the wrong mods. Pass the old
list with `--dlc-load`, or capture again.

## 2. Analyze existing logs

```text
python -m msp analyze [--logs DIR] [--dlc-load FILE] [--documents DIR] [--game DIR] [--days N] [--out DIR] [--top N]
```

| Flag | Meaning | Default |
|---|---|---|
| `--logs DIR` | Folder with the two logs. | The game's `logs` folder. |
| `--dlc-load FILE` | The mod list active when the logs were written. | The player's current `dlc_load.json`. |
| `--documents DIR` | The Stellaris user folder. | Found automatically, or `MSP_DOCUMENTS_DIR`. |
| `--game DIR` | The Stellaris install folder. | Found through Steam, or `MSP_GAME_DIR`. |
| `--days N` | Days the profiler ran. Adds per-day figures. | None. |
| `--out DIR` | Where to write the report. | `out/<date>_<time>`. |
| `--top N` | Rows per ranked list. | 20. |

`analyze` runs anywhere but needs the mod files the game loaded, or most time is unattributed. Then go to section 4.

## 3. Run a capture

You need Windows, Stellaris from Steam, and the player's OK to start the game.

### Before you start

1. Copy the save into its own campaign folder under `Documents\Paradox Interactive\Stellaris\save games\` (the game
   loads saves only from there, and the capture refuses others). Keep the date in the name, for example
   `2250.03.01 copy.sav`, so the capture can read it. Never use an Ironman save or a game where achievements matter.
2. Pick at least 30 days, so monthly pulses are included; yearly events need a year. Profiling makes the game several
   times slower, so time a few days first and tell the player how long it will take. A heavily modded game may show
   "not responding" and reads keys only between days: it's still running, so give each key press time and never close
   it before the logs are written. Its memory grows while profiling, so keep it to tens of minutes, not hours.
3. Stellaris must be closed, and `--out` must be new or empty. The capture refuses otherwise.

### The command

```text
python -m msp capture --save PATH --days N [--dlc-load FILE] [--out DIR] [--no-analyze]
```

| Flag | Meaning | Default |
|---|---|---|
| `--save PATH` | The save copy. Required. | |
| `--days N` | Days to profile. Required. | |
| `--dlc-load FILE` | A mod list for this capture only. | The player's current one. |
| `--out DIR` | The capture folder. | `captures/<YYYY-MM-DD_HHMM>`. |
| `--no-analyze` | Collect the logs only. | Off. |

It runs until the game closes. If your shell has a time limit, run it in the background and follow its output.

The capture backs up `dlc_load.json`, `continue_game.json` and `settings.txt` (checked by hash), sets the mod list,
points Continue at the save and starts the game. It counts days from the game's memory (read-only) on known builds,
or from autosave names, which lag by up to one autosave interval, and beeps when the days are up. It notices the logs
by itself, asks you to quit (the game can rewrite `settings.txt` on exit), restores the three files and checks them.
It writes `capture.json`, and the report to `report/` unless `--no-analyze`.

Exit codes: `0` logs collected; `1` stopped (an error, a refusal, or the game exited before the logs were written);
`130` Ctrl+C. After the backup, files are always restored before it exits.

### The in-game steps

1. At the main menu, click Continue. If a mod replaced the menu, use Load Game and pick the save the capture names.
2. Open the console. The key depends on the layout: `` ` `` on US, `'` on Brazilian ABNT; the capture names others.
3. Type `script_profiler` and press Enter. When the console says "Script Profiler started", close it and signal the
   capture: press Enter in an interactive terminal, or create the `started` file it names, using exactly the command
   it prints.
4. Set the fastest speed and unpause. No menus, no other console commands.
5. When the days are up, pause and type `script_profiler` again. The capture notices the logs.
6. When asked, quit from the main menu.

If you can operate the screen, do each step yourself and confirm it with a screenshot before signalling. If you
can't, give the player each step in plain words, with their console key and the exact text, wait for them, then
signal the capture yourself.

### If something goes wrong

- The capture's last lines say whether the files were restored. If it prints `NOT RESTORED`, tell the player at once;
  copying the files from the capture folder's `backup/` to the Stellaris user folder undoes the change.
- If the capture process was killed, nothing was restored. With the player's OK and the game closed, copy the three
  files back from `backup/`.
- If the game exited before the logs were written, the capture exits with `1`. Capture again.
- Leave new files in the save folder. Tell the player; deleting them is their call.

## 4. Check the report first

Open `report.md`. Before you say anything:

1. The totals check must say "Passed". If not, don't present the split as fact; say so.
2. Entry points marked `[+]` logged less than the scripts under them, so the report's total exceeds the logs'. That's
   normal; mention it if they rank high.
3. Give the unattributed share. If it's large the ranking is incomplete (usual causes: wrong mod list, mods missing
   here, names cut at 100 characters).
4. Mention index warnings: mods the tool couldn't read, whose time may be unattributed.
5. Check the span. Without `--days` there are no per-day figures.

[reading-the-report.md](reading-the-report.md) explains every section.

## 5. Explain the results

Write for a player, briefly.

1. Lead with the top three mods in "Mods by own code". The base game is there and often high: give its share, then the
   top three mods after it, each with its costliest scripts and their share.
2. If a mod's entry point time is much larger than its own code time, its content runs others' scripts, often the
   base game's. If much smaller, its triggers run inside other content.
3. These are shares of script time, on this save and span, with the profiler's overhead. Compare mods with each
   other, not with a normal game.
4. Engine work like rendering and pathfinding isn't measured. A high share doesn't mean a mod is broken; big mods do
   more. Hits and ms per hit show whether something runs often or is heavy each time.
5. Suggest next steps: try the save without the top mod; look for a compatibility patch when one mod overrides
   another's costly content; report to the author with the scripts, shares, hits, game version and span; capture a
   longer span if a decision depends on it.

Point the player to `report.md` for the full tables.

## Never

- Edit, move or delete mod files, or delete saves (including new ones the capture lists).
- Leave `dlc_load.json` changed: confirm the capture restored the files.
- Call a mod "broken" or "bad" from timing alone.
- Capture on an Ironman save or an achievement run the player cares about.
- Run console commands other than `script_profiler` during a capture.
- Inject into, patch or write to the game folder or the running game.
- Copy report figures into the docs.

## Working on the code

Keep the code in line with [design.md](design.md). Standard library only, Python 3.11 or later. Tests use small
invented fixtures in `tests/fixtures`, never real logs, saves or mod files. Run them from the `profiler` folder with
`python -m unittest discover -s tests`.
