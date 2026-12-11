# Profiling a late-game save

One game session gives two captures: a CPU sample of the untouched game, then the same stretch again with task timing
on. `tools\profile_report.py` turns them into one list of engine phases ranked by their share of the main thread. Plan
for about 20 minutes.

Nothing is installed into the game. The DLL loads into the running game from the build folder, and closing the game
unloads it. Task timing (`task_trace`, feature bit `16`) only observes and changes no calculation.

## What you need

- A supported game build (4.6.1 or 4.6.0; [VERSION_MAINTENANCE.md](VERSION_MAINTENANCE.md#supported-builds) lists the
  hashes), with the mod's files removed from the game folder so the first capture really is the untouched game.
- A copy of a late-game, non-Ironman single-player save made on that build. The bigger the galaxy and the later the
  date, the better. Keep the original untouched.
- A build folder from `tools\build.ps1` (here `build-merged`). It holds `smt_sample.exe`, `smt_inject.exe` and
  `stellaris_mt.dll`.
- A PowerShell window in the project folder.

Close other heavy programs, and keep the same game settings for both captures.

## Steps

1. Make a folder for this session's files.

   ```powershell
   $out = "research\private\profile_$(Get-Date -Format yyyy-MM-dd_HHmm)"
   New-Item -ItemType Directory $out | Out-Null
   ```

2. Start Stellaris and load the copied save. Unpause at the fastest speed and let one game month pass, so the game is
   past its loading work. Leave it in a normal view, the galaxy map for example, and don't touch it while a capture
   runs.

3. Capture the untouched game (2 minutes). Note the in-game date, then run:

   ```powershell
   $game = (Get-Process stellaris).Id
   .\build-merged\smt_sample.exe $game 120 20 "$out\samples_baseline.jsonl"
   ```

   Note the date again when it finishes. A line saying `Captured ... samples` means it worked. A non-zero failure count
   is fine; the report shows it.

4. Pause the game and load the DLL with task timing (`16`) and the task context lookup (`8`):

   ```powershell
   .\build-merged\smt_inject.exe $game "$PWD\build-merged\stellaris_mt.dll" 24
   ```

   It must print `"completed":true` and `"initialization_status":0`. Anything else means nothing is active: save the
   output line, close the game and stop here.

   Task timing keeps only the first 16,384 spans after this point, so unpause straight away.

5. Capture the same stretch with timing (2 minutes). Unpause at the fastest speed, note the date, and run:

   ```powershell
   .\build-merged\smt_sample.exe $game 120 20 "$out\samples_traced.jsonl"
   .\.venv\Scripts\python.exe tools\capture_task_trace.py $game --module build-merged\stellaris_mt.dll --output "$out\tasks.json"
   ```

   Note the date when the sampler finishes.

6. Close the game. Don't keep playing with the DLL loaded, and never load a save from this session into your real
   campaign.

7. Make the reports:

   ```powershell
   .\.venv\Scripts\python.exe tools\profile_report.py --samples "$out\samples_baseline.jsonl" --output "$out\report_baseline.json"
   .\.venv\Scripts\python.exe tools\profile_report.py --samples "$out\samples_traced.jsonl" --trace "$out\tasks.json" --output "$out\report_traced.json"
   ```

   Each prints the ranked phase table and the hottest functions.

## What to send back

The whole `$out` folder, plus a short note with:

- the save's in-game date, galaxy size and number of empires;
- the in-game dates at the start and end of each capture, which give the game speed with and without the DLL;
- the injector's output line;
- anything odd: a stutter, an error popup, a crash.

## Reading the report

Start with `backlog_ranking.phases`. Each row is an engine phase, ranked by its share of the main thread, which paces
the simulation. Worker share matters only where the main thread waits for the workers. The task codes listed with each
phase (C4, A3 and so on) come from an old backlog and can be ignored.

| Phase | What it covers |
| --- | --- |
| modifier update | modifier flushes and their worker passes |
| economy | economic container passes and resource scaling |
| pathfinding | pathfinding table work |
| AI | AI updates |
| unattributed | code the manifest doesn't name yet; `main_thread_inclusive` lists the functions to recover |

Other sections:

- `samples.hottest_functions` and `samples.main_thread_inclusive`: the busiest functions by address, named where the
  build's manifest knows them.
- `backlog_ranking.replaced_routines`: time spent in routines one of the oldest features already replaces
  (`byte_compare`, `string_equal`, `economic_batch`, `task_context`, `modifier_scratch`, `resource_scale`).
- `trace.modifier_flush`: flushes per second, their mean length and the share of the window spent inside one.
- `trace.worker_pass_balance`: for each worker pass, the busiest thread's time against the mean. Well above 1 means one
  thread finishes last while the others wait.
- `samples.capture.instrumentation_leaf_share`: time spent inside the mod's DLL. Compare the game speed of the two captures
  before you trust the traced numbers.

The report takes the busiest thread to be the main thread. If it looks wrong, run it again with `--main-tid` and the
thread id from `samples.capture`.

## Limits

Sampling suspends each thread briefly, so it slows the game a little and favours code that runs long. Shares are
estimates. Task spans include waits and preemption, so they aren't CPU time. A trace that reports dropped or incomplete
records covers less than it seems to.
