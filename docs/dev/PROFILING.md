# Profiling a late-game save

One game session gives two captures: a clean CPU sample of the untouched game, then the same stretch with task timing
(feature `16`, with `8`). `tools\profile_report.py` turns them into one ranked list that says which backlog task
targets the most time. Plan for about 20 minutes.

Nothing is installed into the game. The DLL loads into the running game from this folder, and closing the game
removes it. Feature `16` only observes; it changes no calculation.

## What you need

- Stellaris 4.6.0, the executable this build was qualified for (`docs/dev/TESTING.md` names its hash).
- A **copy** of a late-game, non-Ironman single-player save made on 4.6.0. The bigger the galaxy and the later the
  date, the better. Keep the original untouched.
- A PowerShell window in this folder.
- Features `16` and `32` are in the binaries in `build-m51\` until that folder replaces `build\`. Use whichever of the
  two folders `docs/dev/TESTING.md` names for feature `16`; the commands below say `build-m51`. The sampler is the same
  program in both folders.

Close other heavy programs. Keep the same game settings for both captures.

## Steps

1. **Make a folder for this session's files.**

   ```powershell
   $out = "research\private\profile_$(Get-Date -Format yyyy-MM-dd_HHmm)"
   New-Item -ItemType Directory $out | Out-Null
   ```

2. **Start Stellaris and load the copied save.** Unpause at the fastest speed and let it run one in-game month, so
   the game is past its loading work. Leave the game in a normal view, the galaxy map for example, and do not touch
   it while a capture runs.

3. **Capture the untouched game (2 minutes).** Note the in-game date, then run:

   ```powershell
   $game = (Get-Process stellaris).Id
   .\build\smt_sample.exe $game 120 20 "$out\samples_baseline.jsonl"
   ```

   When it finishes, note the in-game date again. A line saying `Captured ... samples` means it worked. A non-zero
   failure count is fine; the report shows it.

4. **Pause the game and load the DLL with features `16` and `8`.**

   ```powershell
   .\build-m51\smt_inject.exe $game "$PWD\build-m51\stellaris_mt.dll" 24
   ```

   It must print `"completed":true` and `"initialization_status":0`. Anything else means nothing is active: save
   the output line, close the game and stop here.

   Task timing keeps only the first 16,384 spans after this point, so unpause straight away.

5. **Capture the same stretch with timing (2 minutes).** Unpause at the fastest speed, note the date, and run:

   ```powershell
   .\build\smt_sample.exe $game 120 20 "$out\samples_traced.jsonl"
   .\.venv\Scripts\python.exe tools\capture_task_trace.py $game --module build-m51\stellaris_mt.dll --output "$out\tasks.json"
   ```

   Note the in-game date when the sampler finishes.

6. **Close the game.** Do not keep playing with the DLL loaded, and never load a save made in this session into your
   real campaign.

7. **Make the reports.**

   ```powershell
   .\.venv\Scripts\python.exe tools\profile_report.py --samples "$out\samples_baseline.jsonl" --output "$out\report_baseline.json"
   .\.venv\Scripts\python.exe tools\profile_report.py --samples "$out\samples_traced.jsonl" --trace "$out\tasks.json" --output "$out\report_traced.json"
   ```

   Each prints the ranked phase table and the hottest functions.

## What to send back

The whole `$out` folder, plus a short note with:

- the save's in-game date, galaxy size and number of empires;
- the in-game dates at the start and end of each capture (this gives the game speed with and without the DLL);
- the injector's output line;
- anything odd: a stutter, an error popup, a crash.

## Reading the report

`backlog_ranking.phases` is the answer. Each row is an engine phase with the backlog tasks that work on it, ranked by
its share of the **main thread**, which paces the simulation. Worker share matters only where the main thread waits
for the workers.

| Phase | What it covers | Backlog |
| --- | --- | --- |
| modifier update | modifier flushes and their worker passes | C4, A3 |
| economy | economic container passes and resource scaling | C3, A3 |
| pathfinding | pathfinding table work | B4, B5 |
| AI | AI updates | C5, A4, C8 |
| unattributed | code the manifest does not name yet | A2; `main_thread_inclusive` lists the functions to recover |

Other sections:

- `samples.hottest_functions` and `samples.main_thread_inclusive`: the busiest functions by address, named where the
  build manifest knows them.
- `backlog_ranking.replaced_routines`: time spent in routines a feature bit already replaces (`1`, `2`, `4`, `8`,
  `32`, `64`).
- `trace.modifier_flush`: flushes per second, their mean length and the share of the window spent inside one.
- `trace.worker_pass_balance`: for each worker pass, the busiest thread's time against the mean. An imbalance well
  above 1 means one thread finishes last and the others wait.
- `samples.capture.instrumentation_leaf_share`: time inside the SMT DLL itself. Compare the game speed of the two
  captures before trusting the traced numbers.

The main thread is taken to be the busiest thread. If the report looks wrong, run it again with `--main-tid` and the
thread ID from `samples.capture`.

## Limits

Sampling suspends each thread briefly, so it slows the game a little and favours code that runs long. Shares are
estimates. Task spans include waits and preemption, so they are not CPU time. A trace that reports dropped or
incomplete records covers less than it seems.
