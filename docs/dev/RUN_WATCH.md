# Watching a long run

`tools/run_watch.py` keeps an eye on a long benchmark or soak run, for example a new game played from 2200 to 2275 at
the fastest speed, and keeps whatever a crash or a hang leaves behind. It only reads. It never writes to the game,
signals it or stops it, and it opens no window.

## Start it

Start the game and the run first, then the watcher, hidden:

```powershell
Start-Process -WindowStyle Hidden -FilePath .venv\Scripts\pythonw.exe `
  -ArgumentList 'tools\run_watch.py','--out','research\private\<run name>','--stop-date','2275.01.01'
```

- `pythonw.exe` has no console, and `-WindowStyle Hidden` covers the start.
- Without `--pid` it watches the running `stellaris.exe`. If two are running, pass `--pid`.
- It stops by itself when the game reaches the stop date or the game process ends. To stop it early, end the
  `pythonw.exe` whose command line holds `run_watch.py`. Never end the game.

Other options: `--interval` (seconds between rows, default 30), `--hang-seconds` (default 120), `--save-root`,
`--documents`, `--game-dir` and `--crash-dumps`. The folder defaults are the usual Steam and Documents ones.

## What it writes

Everything goes into the `--out` folder.

| File | What |
|---|---|
| `watch.csv` | One row per interval: wall time, seconds, the in-game date and its source (`memory` or `autosave`), the newest autosave's date, CPU (percent of one core, so 400 is four busy cores), working set and private bytes in MB, and whether the game's window responds (`yes`, `no`, or empty while it has no window). |
| `events.log` | The start (with the date source), each autosave copied, each hang (no response for more than `--hang-seconds`) and its end, the stop date, the game's exit and exit code, and each file collected. |
| `saves\` | Every autosave written during the run, copied as soon as it's complete, before the game's rotation deletes it. |
| `collected\` | At the end: `stellaris_mt.log`, `stellaris_mt_script.log` and any `stellaris_mt_*.dmp` from the game folder; `logs\error.log` and any new `crashes\` folder from Documents; and Windows' own dump of the process (`%LOCALAPPDATA%\CrashDumps`) if it wrote one. |

## Reading it

- The date. On 4.6.0 and 4.6.1 it's read from the game's memory with the profiler's read-only clock
  (`profiler/msp/game_clock.py`). On other builds it's the newest autosave's date, so it can lag by one autosave
  interval. The `newest_autosave` column checks the memory date's calibration: the two should agree on days the game
  autosaves.
- A crash. `events.log` ends with `game exited, code ... (0x...)`. `0xC0000374` is heap corruption and `0xC0000005` an
  access violation. `collected\` then holds the dumps and logs to read.
- A hang. `events.log` shows `HANG: not responding for ... s`, and the `responding` column shows `no`. A single `no`
  during a load or an autosave is normal.
- Speed. The wall time between two dates in `watch.csv` gives the time per game year.

## Running it with other tools

The save timer from earlier tests, which times autosaves, can run at the same time: both only read the save folder,
and each keeps its own copies. The watcher reads the game's memory once per row, with query and read rights only.

Its test, `tests/test_run_watch.py`, uses a stand-in game and stand-in folders with every process hidden, and runs in
`tools/test.ps1`.
