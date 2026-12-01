# The save watch's crash, and the measurement ceiling

The third agent, 2026-11-27, from the first in-game sitting (`research/Sitting 2026-11-27.md`). Nothing here was run in the game.
The reviewer re-runs it with the line at the end.

## 1. The crash: Windows' message plumbing, failing a system call into a fenced page

**What happened.** In step C, with the watch `research,projects,diplomacy,detection,save,heap`, the game died while the
The reviewer saved. The log has 14 `save_section` lines, the last one `galactic_object`. A `save_section` line is written when
a section's window closes, so `galactic_object`'s window closed cleanly and the crash came in the 15th section's window,
or while it opened.

**The evidence.** No game crash report was written (`Documents\Paradox Interactive\Stellaris\crashes` holds nothing
since 2026-11-25). The Windows Application log has the crash at 03:53:28:

| Field | Value |
| --- | --- |
| Faulting module | `C:\WINDOWS\SYSTEM32\CoreMessaging.dll`, 10.0.26100.9818 |
| Exception code | `0xe0464645` |
| Fault offset | `0x52094` |
| Report | WER `AppCrash_stellaris.exe_ef832a75…`, no stack kept |

`0xe0464645` is CoreMessaging's own fail-fast exception, raised when an operation it cannot do without fails.
CoreMessaging is Windows' input and window-message plumbing. The game code did not fault, and neither did the watch's
handler.

**The mechanism.** The heap fence makes nearly every writable page of the process read-only for a window's length
. A thread that stores into such a page trips the watch's handler and is let through, which is the design. A
**system call** that writes such a page does not trip: the kernel's write fails and the call returns an error (for a
file read, `ERROR_NOACCESS`). This was the one risk an earlier change named. `tests/world_stop_test.cpp` reproduces it on its own:
a thread reading a file into a page that is made read-only gets `ERROR_NOACCESS` back, more than 100,000 times in
200 ms, and never an exception.

**Why the save, and not the 4,992 country windows.** The country windows ran for about 17 minutes in all (the totals
line's `fence_microseconds`), with no crash. They open on the main thread inside the daily tick, which is not pumping
input or window messages then. A save is made while the player is clicking: the game's input threads and CoreMessaging
are busy, and during the save the saving thread is not the only one running. One of those threads made a system call
into a fenced heap buffer, it failed, and CoreMessaging failed fast.

## 2. The fix: the world stops for each save window

`src/world_stop.*`, used by the save watch's section call (`src/save_split.cpp`, `watched_call`). For each section
window, every other thread of the process is suspended. A thread that does not run makes no system call. The stop
starts before the window opens and ends after it closes:

1. **Suspend** every thread but the saving one and the stop's own watchdog. The thread list is read from the system
   (`NtQuerySystemInformation`) into memory of the stop's own (VirtualAlloc), so reading it takes no heap lock.
2. **Wait until each is truly stopped.** `SuspendThread` only asks. A thread inside a system call (a file read, say) can
   finish it, writing user memory as it goes, before it stops, and `GetThreadContext` can return before then too. The
   stop reads the thread list until every suspended thread is waiting with the reason `Suspended`. A thread not there
   within 250 ms makes the stop let every thread go and try again. The mutation test showed this step is needed: without
   it, 46 and 81 reads failed during stops in two runs (case 8).
3. **Probe the heaps.** The watchdog thread takes and releases the lock of every heap of the process. If one does not
   come within 100 ms, a suspended thread holds it: let every thread go, and try again. No heap lock is held while
   threads are being suspended, so no lock order can deadlock.
4. **List the threads again**, and suspend any that started meanwhile, until a list holds no thread the stop has not
   suspended.
5. **The loader lock**: a stop that finds another thread holding it lets every thread go and tries again.
6. **The watchdog** resumes the world if the saving thread makes no progress (its processor cycles stand still) for
   2 s, or if a window lasts more than 60 s. That covers any other lock a suspended thread may hold. The window goes on,
   still fenced, so its evidence is whole, and `resumed_early` counts it.

After 20 tries a stop is refused, and then it stops nothing. The section runs without a window, so it has no
`save_section` line and is never listed as watched. Every case falls back to an unwatched section, never to a hang or a
crash.

**What the stop also changes.** With the other threads stopped, a section's window has no "by another thread"
accesses. `tools/star_go.py` refuses a section with any (`judge_section`). In the crashed sitting every large section had
thousands of them (168,739 in `pop_groups`), so without the stop no large section could have been switched on, even had
the save survived.

**The save's own line.** After a watched save, the DLL appends one line to `stellaris_mt_save_watch.jsonl` beside
itself: saves, watched and serial sections, stops, refusals and each refusal reason, retries, early resumes, threads
suspended. The kit keeps it as `step_C\save_watch.jsonl`. A re-run should read `"refused":0` and `"resumed_early":0`.

**Proof (standalone).**
- `tests/world_stop_test.cpp` (in `test.ps1`), its cases in a child process with a 60 s limit:
  1. the crash mechanism, and none of it while the world is stopped (200 short stops);
  2. other threads stand still and run again;
  3. holders of a private heap's lock and of the process heap's lock;
  4. a loader lock holder;
  5. the watchdog, on no progress;
  6. the watchdog, at the deadline;
  7. a thread that keeps starting threads;
  8. a thread nearly always inside a 32 MB file read.
- 8 of 8 source mutations caught, from scratch copies: no suspension, no heap probe, no loader check, no stall resume, no
  deadline, no resume, no settle check, one pass of the thread list.
- `tests/save_sections_test.cpp` (watch mode): another thread stands still inside a section's window and runs after the
  save; four stops, none refused or resumed early; the save's line counts them.
- `tools/lifecycle_audit.py` now lists the watchdog as the DLL's third kind of thread. It is created once, at the first
  watched section, and every wait in it is finite. Its test still catches 18 of 18 mutations.

**What is left.**
- A suspended thread's own I/O, already pending when the stop came, can still complete during a window. The kernel then
  copies into the thread's buffer by an APC that runs even while the thread is suspended. If that buffer is on a fenced
  page, the copy fails. Suspension cannot prevent this. It needs data arriving within the window (a network read, say);
  the input path that crashed the sitting is not of this kind.
- The saving thread's own system calls into a fenced page would fail just the same. The 14 sections that ran made none
  that failed.
- An early resume puts the original hazard back for the rest of that window. The save's line counts early resumes.

## 3. The save verdicts: the allocator's own bookkeeping

In the 14 watched sections, every heap write the saving thread made outside its own output was **ntdll's heap code,
reached from the executable's C runtime `_malloc_base` (`0x220e210` lies in `0x220e1cc`, 94 bytes) or `_free_base`
(`0x220e0c8` in `0x220e0ac`, 61 bytes)**. That is the allocator updating its own lists. The process heap serialises it,
so sections written on several workers may allocate at once. The analyser had read all of it as "touches shared state".

`tools/analyze_write_watch.py` now reports such a write apart, as `allocator`. The rule: a save section's write into the
heap, made inside ntdll, on a call chain that climbs through ntdll frames only to a frame inside one of the manifest's
`mimalloc_heap` routines. It does not count against the section. The rule applies to save sections only; the country
pieces are the earlier. `tools/star_go.py` recomputes the verdicts the same way.

`tests/test_save_sections.py` checks these cases:
- writes from malloc and free leave a section clean;
- an ntdll write reached from engine code is not the allocator's;
- neither is a chain with an engine frame between ntdll and the allocator;
- neither is an engine store whose chain passes the allocator.

Four mutations of the rule are caught.

The crashed sitting's log, read again with the rule (`step_C\a3_combined.jsonl`; the sitting's own summary was not
rewritten):

| Section | Verdict | Own-block writes | Allocator writes | By other threads |
| --- | --- | --- | --- | --- |
| player, exhibits, patron_relations | clean | 0 | 0 | 0 |
| espionage_assets, vivarium_critters | clean | 0 | 0 | 3, 5 |
| spy_networks | clean | 45 | 104 | 529 |
| nebula (3 windows) | clean | 6 | 16 | 93 |
| focus_cards | clean | 375 | 1,000 | 3,400 |
| species_db | clean | 880 | 2,288 | 9,893 |
| pop_jobs | clean | 1,266 | 3,376 | 13,885 |
| galactic_object | clean | 2,754 | 6,264 | 31,965 |
| pop_groups | clean | 22,045 | 15,980 | 168,739 |

So the saving thread wrote nothing shared in any section that ran. What stopped `star_go` was the run's protection
failures (now names and skips the regions the system will not protect) and, for nine sections, other threads'
writes, which the world stop removes. The other 57 sections have no evidence yet.

## 4. The measurement: there is no floor per day at the fastest speed

The modded median of 0.094 s per game day is not a ceiling of the engine.
- **The speed table.** At the fastest speed `CheckTick` (`0xa3e2d0`) has no wait between ticks: the turn time is 0, the
  only speed where `tick_batch` acts.
- **Ticks a day.** A day is 10 ticks. Vanilla queues `NUM_COMMANDS_PER_TURN` (2) a frame, so 5 frames a day.
  `tick_batch` queues up to the next AI or day tick, so 2 frames a day. 0.094 s is then about 47 ms a frame, far above
  any frame pacing (a 60 Hz present is 16.7 ms), and `render_cap` only drops draws.
- **The captures settle it.** The sampler logs each thread's processor cycles between samples. Over its 120 s at the
  fastest speed, the game's main thread used 3.40 × 10⁹ cycles a second in vanilla (step A) and 3.42 × 10⁹ in the
  modded game (step B). The i7-7700's invariant clock is 3.6 GHz, so the main thread was **about 95 % busy in both**.
  It never waited on a frame limit, and the wall time per day was its work (`owner_sitting_2026-11-27_0435`,
  `samples_A.jsonl` and `samples_B.jsonl`).

**The new measure all the same** (`tools/owner_sitting.ps1`, `Cpu-Stats`). The kit lists the game's threads when a
timed window starts, and at every date change reads each one's cycles (`QueryThreadCycleTime`) and CPU time
(`GetThreadTimes`). Both reads are read-only. Each step's `cpu` has:
- `main_thread_cpu_seconds_per_day`, the main thread's CPU time per game day. The main thread is the one with the most
  cycles in the window.
- its per-day median, taken from the cycles, which are exact (the CPU time is charged at the 16 ms clock tick);
- `main_thread_busy_share`, its CPU time over the wall time;
- `process_cycles_per_day` and `process_cpu_seconds_per_day`, all threads. These come from the cycles: a worker that
  works in short bursts can fall between clock ticks and be charged no CPU time at all.

The comparison gains `main_thread_cpu_speedup` and `main_thread_cycles_speedup`. B against A then shows the simulation's
cost even if a later build saturates the wall clock, and `busy_share` says at once whether it did.

The dry run (`tests/test_owner_sitting.py`) checks:
- each step finds the stand-in's game loop thread, whose id the stand-in writes at each start;
- a busy loop's CPU time per day tracks its wall time;
- the process total includes its worker;
- the comparison holds both speed-ups;
- no raw readings are left in the results.

## 5. The re-run (for the reviewer)

Load, one day, save once, close. From the project folder, with Stellaris closed:

```powershell
powershell -ExecutionPolicy Bypass -File tools\owner_sitting.ps1 -Save "<the save>" -Steps C -SaveOnly -DiagnosticDays 1 -BuildDirectory build-melchior
.venv\Scripts\python.exe tools\star_go.py "<the results folder it names>"
```

`-SaveOnly` watches the save alone with the heap fence (`save,heap`). The kit:
1. warms up 5 days at normal speed;
2. injects the diagnostic;
3. runs one day;
4. asks for the save, then closes the game and restores everything.

Read `step_C\save_watch.jsonl` (`"refused":0`, `"resumed_early":0`) and the `save:` verdicts. `star_go.json`'s
`save_parallel` names the sections the split may write on workers.
