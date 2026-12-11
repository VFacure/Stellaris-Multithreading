# Capturing by hand

You can collect the profiler logs yourself, without `python -m msp capture`. No debug mode needed.

## Before you start

1. Copy the save you want to measure, in its folder under `Documents\Paradox Interactive\Stellaris\save games\`, and
   load only the copy.
2. Copy your mod list, `Documents\Paradox Interactive\Stellaris\dlc_load.json`. The analysis needs the list that was
   active during the capture.

Don't use an Ironman save or a game where you care about achievements: the console turns them off for that game.

## Capture

1. Start Stellaris with the mods you want to measure and load the save copy. If a mod hides the Continue button, use
   Load Game.
2. Open the console (the key depends on your layout: `` ` `` on US, `'` on Brazilian ABNT), type `script_profiler`
   and press Enter. Close the console and note the date.
3. Set the fastest speed and unpause. Run at least 30 days, so monthly pulses are included, and use no other console
   commands.
4. Pause and work out how many days passed (months have 30 days). Call it N.
5. Type `script_profiler` in the console again. The game writes `script_profiling.log` and
   `script_profiling_summary.log` to `Documents\Paradox Interactive\Stellaris\logs\`.
6. Once both are written, copy them somewhere safe with your `dlc_load.json` copy. The next profiler run overwrites
   them.

## Analyze

From the tool's folder:

```text
python -m msp analyze --days N
```

If you moved the logs, or your mod list has changed since, point the tool at your copies:

```text
python -m msp analyze --logs "C:\path\to\logs copy" --dlc-load "C:\path\to\dlc_load.json" --days N
```

The report goes to `out\<date>_<time>\report.md` unless you pass `--out`.
[reading-the-report.md](reading-the-report.md) explains it.
