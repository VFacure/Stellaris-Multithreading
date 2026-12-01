# Modded Stellaris Performance Profiler

A tool that ships with Stellaris Multithreading and runs on its own: it does not need the multithreading mod,
and the mod does not need it.

A small Python tool that answers one question about a modded Stellaris game: **which mods, and which of their
scripts, cost the most game time.**

Stellaris has a built-in script profiler. This tool runs a capture with it, reads the two log files it writes,
works out which mod defines each piece of script, and writes a ranked report.

If an AI assistant runs it for you, point it at [docs/assistant-guide.md](docs/assistant-guide.md). It is the
step-by-step manual for running a capture and explaining the results.

## Quick start

Run these from this `profiler` folder, on Windows, with Python 3.11 or later.

Guided capture on a copy of a save, for 30 game days. The copy must sit in its campaign folder under
`Documents\Paradox Interactive\Stellaris\save games\`, next to the original:

```text
python -m msp capture --save "C:\path\to\save games\<campaign>\<copy>.sav" --days 30
```

The capture prints numbered steps. It starts the game, tells you when to open the console and type
`script_profiler`, counts the game days, tells you to type it again, collects the logs, asks you to close the game,
puts your files back, and writes the report into the capture folder (`captures\<date>_<time>\report\`).

If you already have the two log files in the game's `logs` folder, analyze them directly:

```text
python -m msp analyze --days 30
```

`--days` is the number of game days the profiler was on. It is optional; with it the report also shows milliseconds
per game day. See [docs/assistant-guide.md](docs/assistant-guide.md) for every flag, and [docs/capture-by-hand.md](docs/capture-by-hand.md) to
capture without the `capture` command.

## Stellaris Multithreading's script watch

The extension's `script_watch` writes `stellaris_mt_script.log` beside `stellaris.exe`: the events that cost the game
most per game day, by event id. This names the mod of each, with its Workshop id:

```
python -m msp script-watch
```

Pass the log's path to read another copy, and `--out FILE` to write the result instead of printing it.

## What the report shows

The report (`report.md` and `report.json`) ranks mods by the script time their own code costs, and also shows the
time of the content each mod defines. It lists each mod's costliest entries, the top entry points and scripts with
hits and ms per hit, time by category, time it could not attribute, and any mods it could not index. It starts with
a totals check. [docs/reading-the-report.md](docs/reading-the-report.md) explains every section.

## Safety

- **Read-only on the game.** The tool never injects into or patches the game. It reads the logs and the mod files.
  During a capture it reads the in-game date from the game's memory, read-only, or from autosave file names.
- **Your files come back.** A capture backs up your mod list (`dlc_load.json`), `continue_game.json` and
  `settings.txt`, checks the copies by hash, and restores and re-checks them at the end, even after an error or
  Ctrl+C. Saves the game writes during the capture are listed, never deleted.
- **Use a copy of a save.** The console warns that debug commands disable achievements for that game. Never use an
  Ironman save or an achievement run you care about.

## Requirements

| Need | Detail |
|---|---|
| Python | 3.11 or later, standard library only. Nothing to install. |
| Capture | Windows, with Stellaris installed through Steam, and the game not running when you start. |
| Analyze | Any system, given the two log files and the mod files the game loaded. |

If the tool cannot find your folders, set `MSP_DOCUMENTS_DIR` to the Stellaris user folder
(`Documents\Paradox Interactive\Stellaris`) and `MSP_GAME_DIR` to the game's install folder, or pass `--documents`
and `--game` to `analyze`.

## Limits

- **Script time only.** The profiler measures game script: events, triggers, effects, decisions and the like. It
  does not see rendering, pathfinding, or other engine work. A mod can slow the game in ways this report cannot
  show.
- **The profiler adds overhead.** Milliseconds measured with it on are higher than in a normal game. Compare shares
  between mods, not raw milliseconds against an unprofiled game. The game also runs several times slower and can
  look frozen between game days while profiling; it is still running, so wait for it rather than closing it.
- **One save, one span.** The numbers describe the save and the game days you measured. A different save, game
  stage or galaxy size can rank the mods differently.

## Tests

```text
python -m unittest discover -s tests
```

## License

MIT, like the rest of the repository. See [LICENSE](../LICENSE).
