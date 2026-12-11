# Modded Stellaris Performance Profiler

A small Python tool that tells you which mods, and which of their scripts, cost your game the most time. It runs the
game's built-in script profiler, works out which mod defines each script, and writes a ranked report. It ships with
Stellaris Multithreading but works without it.

Using an AI assistant? Point it at [docs/assistant-guide.md](docs/assistant-guide.md).

## Usage

From this `profiler` folder, on Windows, with Python 3.11 or later:

```text
python -m msp capture --save "C:\path\to\save games\<campaign>\<copy>.sav" --days 30
```

Use a copy of your save, in the same campaign folder as the original. The tool starts the game, tells you when to
type `script_profiler` in the console and when to type it again, then puts your files back and writes the report to
`captures\<date>_<time>\report\`.

Already have the two logs in the game's `logs` folder? Analyze them:

```text
python -m msp analyze --days 30
```

`--days` is how many game days the profiler ran; without it there are no per-day figures. Every flag is in
[docs/assistant-guide.md](docs/assistant-guide.md), capturing without the tool is in
[docs/capture-by-hand.md](docs/capture-by-hand.md), and [docs/reading-the-report.md](docs/reading-the-report.md)
explains the report.

## Safety

- Read-only on the game: no injection, no patches.
- A capture backs up `dlc_load.json`, `continue_game.json` and `settings.txt` and restores them at the end, checked by
  hash, even after an error or Ctrl+C. New saves are listed, never deleted.
- The console turns off achievements for that game. Never use an Ironman save or a run you care about.

## Requirements

Python 3.11 or later, standard library only. Capturing needs Windows, Stellaris from Steam, and the game closed when
you start. Analyzing works anywhere, given the logs and the mod files the game loaded.

If your folders aren't found, set `MSP_DOCUMENTS_DIR` (`Documents\Paradox Interactive\Stellaris`) and `MSP_GAME_DIR`
(the install folder), or pass `--documents` and `--game` to `analyze`.

## Limits

- Script time only. Rendering, pathfinding and other engine work don't show up.
- The profiler adds overhead, so compare mods with each other, not with a normal game. While it runs, the game is
  several times slower and can look frozen between days. Wait for it.
- One save, one span: another save or game stage can rank mods differently.

## Tests

```text
python -m unittest discover -s tests
```

## License

MIT, like the rest of the repository. See [LICENSE](../LICENSE).
