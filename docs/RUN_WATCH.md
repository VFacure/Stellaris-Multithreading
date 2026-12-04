# Watching a long run

`tools/run_watch.py` keeps an eye on a long benchmark or soak run (for example a new game played from 2200 to 2275 at
the fastest speed) and keeps what a crash or a hang leaves behind. It only reads: it never writes to the game,
signals it or stops it, and it opens no window.

## Start it

Start the game and the run first, then the watcher, hidden:

```powershell
Start-Process -WindowStyle Hidden -FilePath .venv\Scripts\pythonw.exe `
  -ArgumentList 'tools\run_watch.py','--out','research\private\<run name>','--stop-date','2275.01.01'
```

- `pythonw.exe` has no console, and `-WindowStyle Hidden` covers the start.
- Without `--pid` it watches the running `stellaris.exe`; with two running, pass `--pid`.
- It ends by itself when the game reaches the stop date or the game process ends. To end it early, stop the
  `pythonw.exe` whose command line holds `run_watch.py` (never the game).

Options: `--interval` (seconds between rows, 30), `--hang-seconds` (120), `--save-root`, `--documents`, `--game-dir`
and `--crash-dumps` (the defaults are the usual Steam and Documents folders).

## What it writes (in `--out`)

| File | What |
|---|---|
| `watch.csv` | one row per interval: wall time, seconds, the in-game date and where it came from (`memory` or `autosave`), the newest autosave's date, CPU (percent of one core: 400 is four cores busy), working set and private bytes in MB, whether the game's window responds (`yes`, `no`, empty while it has no window) |
| `events.log` | the start (with the date source), each autosave copied, a hang (no response for more than `--hang-seconds`) and its end, the stop date, the game's exit and its exit code, each file collected |
| `saves\` | every autosave written during the run, copied as soon as it is complete, before the game's rotation deletes it |
| `collected\` | at the end: `stellaris_mt.log`, `stellaris_mt_script.log` and any `stellaris_mt_*.dmp` from the run (game folder); `logs\error.log` and any `crashes\` folder from the run (Documents); Windows' own dump of the process (`%LOCALAPPDATA%\CrashDumps`), if one was written |

## Reading it

- **The date.** On 4.6.0 and 4.6.1 it is read from the game's memory with the profiler's read-only clock
  (`profiler/msp/game_clock.py`). On another build it is the newest autosave's date, so it lags by up to one
  autosave interval. The `newest_autosave` column sits beside the memory date as a check on its calibration: the two
  should agree on the days the game autosaves.
- **A crash.** `events.log` ends with `game exited, code ... (0x...)`. `0xC0000374` is heap corruption and
  `0xC0000005` an access violation; `collected\` then holds the dumps and logs to read.
- **A hang.** `HANG: not responding for ... s` in `events.log`, and `no` in the `responding` column. A single `no`
  during a load or an autosave is normal.
- **Speed.** The wall time between two dates in `watch.csv` gives the time per game year.

## Alongside other tools

The save timer used in earlier tests (it times autosaves) can run at the same time: both only read the save folder
and each keeps its own copies. The watcher reads the game's memory once per row, with query and read rights only.

The test is `tests/test_run_watch.py` (a stand-in game and stand-in folders, every process hidden); it is part of
`tools/test.ps1`.
