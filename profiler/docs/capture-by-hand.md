# Capturing by hand

You can collect the profiler logs yourself, without `python -m msp capture`. This page shows how. It works in a
normal game; no debug mode is needed.

## 1. Back up

1. Make a copy of the save you want to measure. In the game's save folder
   (`Documents\Paradox Interactive\Stellaris\save games\<your game>\`), copy the `.sav` file and give the copy a new
   name. Load only the copy.
2. Make a copy of your mod list, `Documents\Paradox Interactive\Stellaris\dlc_load.json`. Keep it next to the logs
   later. The analysis needs the mod list that was active when the logs were written.

Do not use an Ironman save or a game where you care about achievements. The console warns that debug commands
disable achievements for that game.

## 2. Load the save

1. Start Stellaris with the mods you want to measure.
2. Load the copy of your save. Some mods replace the main menu and the Continue button may not appear; then use Load
   Game and pick the save.

## 3. Turn the profiler on

1. Open the console. The key depends on your keyboard layout: `` ` `` on a US layout, `'` on a Brazilian ABNT
   layout, and other keys on other layouts.
2. Type `script_profiler` and press Enter. The console answers that the profiler started.
3. Close the console. Note the in-game date.

## 4. Play the days

1. Set the fastest game speed and unpause.
2. Let the game run for the number of days you chose. Call it N. At least 30 days covers one round of monthly
   pulses; a longer span evens out noise.
3. Avoid other console commands while the profiler is on.

## 5. Turn the profiler off

1. Pause. Note the in-game date and work out N, the days that passed. Stellaris months have 30 days.
2. Open the console, type `script_profiler` again and press Enter. The console answers that it is dumping data.

The game writes two files to `Documents\Paradox Interactive\Stellaris\logs\`:

- `script_profiling.log`
- `script_profiling_summary.log`

Wait until both have been written, then copy them somewhere safe, together with the `dlc_load.json` copy from
step 1. A later profiler run writes over them.

## 6. Analyze

From the tool's folder:

```text
python -m msp analyze --days N
```

If you copied the logs elsewhere, or your mod list has changed since, point the tool at the copies:

```text
python -m msp analyze --logs "C:\path\to\logs copy" --dlc-load "C:\path\to\dlc_load.json" --days N
```

The report is written to `out\<date>_<time>\report.md` unless you pass `--out`. See
[reading-the-report.md](reading-the-report.md) for what it shows.

## Afterwards

Your mod list was not changed by these steps. You can delete the save copy when you are done, or keep it to measure
again after changing mods.
