# Running the country write watch (A3)

The country split needs one fact that static analysis cannot give: while one subtree of a country's daily update runs
for country X, what does it touch that is not X's own? The country write watch answers it from a running game. This
note says how to run it and how to read the result. A development note (not in the repository) explains why the
answer is needed, and `src/country_write_watch.hpp` explains how the watch works.

The tester runs the game. Workers do not.

## What the watch does to the game

It changes no result. While a watched subtree runs, the other countries and three shared globals are write-protected.
An access that trips is logged, let through, and the page is protected again. The game runs slower while the watch is
loaded. Closing the game removes it; nothing is written into the game folder.

## What you need

- Stellaris 4.6.0, the executable this build is qualified for (`docs/dev/TESTING.md` names its hash). The injector refuses any
  other.
- A **copy** of a late-game, non-Ironman, single-player save made on 4.6.0. More empires give more evidence. Keep the
  original untouched, and never load a save made in a watch session into a real campaign.
- A build folder that holds `smt_inject.exe` and `stellaris_mt.dll` with the watch in it. The commands below call it
  `$b`.
- The tester's usual preparation for a game session: the backups, and a Defender exclusion for the build folder.

## The candidates

| Name | Subtree | What it is |
|---|---|---|
| `research` | `0x8f8480` | The research daily update. The first candidate for the split. |
| `projects` | `0x8e3250` | Special projects, situations and delayed events. |
| `diplomacy` | `0x7c0d30` | Federation law votes and incoming transmissions. |
| `detection` | `0x7bedb0` | Fleet detection and first contact. |

The manifest's `country_write_watch` section is the list the build really offers; the injector prints it when a name
is wrong.

## One run

One run is one game session: the watch binds once per game process, so the whole choice is made at injection.

1. Start Stellaris and load the copied save. Let it run a few days, then **pause**.

2. Load the watch. The feature mask is `0,1`: nothing from the first word, bit 1 of the second. The `0` after it is the
   economic chunk, which the watch does not use. The last word is the choice.

   ```powershell
   $b = "$PWD\build"          # the folder with the build under test
   $game = (Get-Process stellaris).Id
   & "$b\smt_inject.exe" $game "$b\stellaris_mt.dll" 0,1 0 research
   ```

   It must print `"completed":true` and `"initialization_status":0`. Anything else means nothing is loaded: keep the
   line, close the game and stop.

   The choice is one or more candidate names joined by commas. Add `reads` to trap reads of the other countries too,
   for example `research,reads`.

3. Unpause at **normal** speed. Let the days below pass. Do not open country or diplomacy windows meanwhile: the GUI
   reads countries from the same thread, but outside the watched calls, so it is not logged; it only costs time.

4. Pause, then close the game.

5. The log is `stellaris_mt_a3.jsonl` in `$b`, beside the DLL. Every run appends to it, and each run begins with a
   `start` line. Copy it to `research\private\4_6_0_6b23d65a\` under a name that says what the run was.

If one game day takes more than a minute, stop the run and keep the log: that itself is a finding (the subtree touches
other countries very often), and the log already holds what it touched.

## The run to make

Run 1 (`research`, 31 days) is done: the tester ran it on 2026-11-26 on a 2245 save. 1,792 watched calls touched
nothing outside their country but the main random generator (`random_state` and `random_last`, 11 each, from
`0x1c2df80` via `0x8f6350` < `0x8f9450`, the finish path). The log is
`research/private/4_6_0_6b23d65a/a3_run1_research_2245.jsonl`, with its summary beside it.

The combined run (`research,projects,diplomacy,detection,save,heap`, 31 days and one save) is done too: the tester ran
it in the sitting of 2026-11-27 (`research/Sitting 2026-11-27.md`). No piece read clean, and the run's 50,060
protection failures (exactly ten a window) kept `sitting_go.py` from switching anything on.

### The narrow re-verify: projects and diplomacy

Named every shared write of those two pieces (in a development note, not in the repository) and built the watch to
tell them apart: each one writes memory its country owns (a special project, a situation) or the calling thread's own
scratch pool, which the watch now reports as `owned`. The refused regions behind the protection failures are now
`unfenced` lines. What is left is **one short run** that checks this in the game:

| Choice | Game days | Why |
|---|---|---|
| `projects,diplomacy,heap` | 31, no save | The two pieces only, with the heap fence. No `save`: the save under the full watch crashed the game, and the save split is not this run's question. |

1. Use `$b = "...\Stellaris Multithreading\build-merged"`. The previous run's log there was renamed to
   `stellaris_mt_a3.sitting_2026-11-27.jsonl` (a byte-for-byte copy of the one in `research/private`), so this run's
   `stellaris_mt_a3.jsonl` starts empty. If one is there, move it aside first: `sitting_go.py` reads every run in the file,
   and an old run that fails blocks the go.
2. Start Stellaris 4.6.0, load a copy of the save step C used, let a few days pass, pause.
3. Inject:

   ```powershell
   $b = "$env:USERPROFILE\Desktop\Projects\Stellaris Multithreading\build-merged"
   $game = (Get-Process stellaris).Id
   & "$b\smt_inject.exe" $game "$b\stellaris_mt.dll" 0,1 0 projects,diplomacy,heap
   ```

   It must print `"completed":true` and `"initialization_status":0`.
4. Unpause at **normal** speed for 31 game days, pause, close the game. Do not save.
5. Read it and take the go:

   ```powershell
   $r = "research\private\4_6_0_6b23d65a\a3_projects_diplomacy_$(Get-Date -Format yyyy-MM-dd)"
   New-Item -ItemType Directory "$r\step_C" -Force | Out-Null
   Copy-Item "$b\stellaris_mt_a3.jsonl" "$r\step_C\a3_combined.jsonl"
   .\.venv\Scripts\python.exe tools\analyze_write_watch.py "$r\step_C\a3_combined.jsonl" `
       --manifest research\builds\4_6_0_6b23d65a\manifest.json --output "$r\step_C\a3_combined.jsonl.summary.json"
   .\.venv\Scripts\python.exe tools\sitting_go.py $r
   ```

   `sitting_go.py` lists `piece_research` and `piece_detection` as not watched; that is expected. For projects and
   diplomacy, read the analyser's lines: the sites the sitting saw as `heap` (`0x16b22b`, `0x8e3377`, `0x1a05107`,
   `0x297415`/`0x297419`, `0x1aeb95f`) should now be `owned memory`, and each `unfenced:` line names a region the system
   would not let the fence protect. A write that still reads `heap` is the next site to name.

The combined run's own line, for reference:

```powershell
& "$b\smt_inject.exe" $game "$b\stellaris_mt.dll" 0,1 0 research,projects,diplomacy,detection,save,heap
```

**The heap fence (`heap`, A7).** Without it the watch sees only the other countries' objects and the three
named globals. With it, a window also fences the rest of the process's writable memory: every plain private
read-write region (the game's heap and its other allocations) and the executable's writable data. A write there by
the watched thread is logged as `image` (the game's data, keyed by RVA) or `heap` (keyed by the storing
instruction). This catches what the object watch cannot: the message manager and its lists, shared containers, the
allocator's free lists, and globals nobody named.

- What stays open: every thread's stack and environment block, the process environment block, the pages of the
  vectored exception handler entries (Windows' own exception dispatch writes a reference count beside them), and the
  watched country's own pages.
- The run's own temporaries: the watch hooks the executable's `_malloc_base`, `_calloc_base`, `_realloc_base` and
  `_free_base` in this mode. A block the watched run allocates in its window is its own, and a write into it is
  logged as `own` and does not count against the candidate.
- Memory the country owned before the window (its lists and strings) is ordinary heap, so a write there reads as
  `heap`. The storing instruction and the call chain tell an own-list update from a shared one.
- `tools/analyze_write_watch.py` gives each candidate a verdict: `clean`, `clean apart from the random generator`
  (only `random_state` and `random_last`, which the per-country streams cover) or `touches shared state`. Writes into
  own blocks and writes by other threads are listed apart.
- Memory the country owns outside its object: before the run starts, each window reads the objects the
  subject's lists name for its candidate (manifest `owned_lists`: the projects piece's special projects and
  situations) and the watching thread's scratch pool of the executable (`thread_scratch`: every script trigger borrows
  its buffers from the calling thread's pool). A write there is logged as `owned` and does not count against the
  candidate. An object another country's list names too stays `heap`, and the totals count it as `owned_contested`.
- A region the system will not let the fence protect is logged once as an `unfenced` line (its allocation, size,
  protection, type and the system's error) and skipped from then on; `protect_failures` now counts only what matters:
  a watched country's or global's page that would not protect, a page whose protection could not be given back, and a
  full span table.
- The DLL refuses `heap` beside `mimalloc_heap` and `alloc_cache`, which own the same allocation routines. Step C
  injects the watch alone, so nothing changes there.
- Cost: each window walks the address space to fence it and again to restore it. The model test fences 14 regions
  in about 0.2 ms. The game has thousands, so expect several milliseconds a window. The totals line records the
  regions and the time (`fenced_regions`, `fence_microseconds`).
- Risk: a system call that writes a fenced page fails instead of tripping, so an I/O completing inside a window
  could lose its status. A window lasts one candidate call. If the game reports a read or save error during step C,
  run it again without `heap`. The log written up to then stands.

**The save watch (`save`).** Each of the save's 71 sections runs in its own window while the tester saves once.
A window has no subject country: every country, the named globals and, with `heap`, the rest of writable memory are
fenced, except the section's own output (its writer, the memory file and the blob). Trip lines carry `"candidate":"save"`
with the section's key and site, and each window ends with a `save_section` line that proves it ran. The analyser
gives every watched section a verdict `save:<key>` and lists the clean ones under `save_parallel`: those are the
sections the save split (`save_split`, `research/Main Thread Offload.md`) may write on workers.

**One run works.** The watch hooks each chosen candidate on its own (up to eight), and each candidate has a single
call site, directly in `CCountry::DailyUpdate`. So the four never nest: a country's day opens four windows one after
the other, each tagged with its candidate. Nothing in the hooks depends on how many candidates are chosen.
`tests/country_write_watch_test.cpp` chooses several candidates in one process.

**It stays fast enough.** A window costs one protection change per run of country pages, and run 1 showed that
cheap. Four candidates mean four windows per country per day, which is about four times run 1's cost. Each trip costs
one exception, a stack walk and a single step, and only the first sighting of a key is written to the log. Diplomacy
and detection are expected to trip more than research did, because they write other countries by purpose. The
one-minute rule above still applies: a day slower than that ends the run, and the log already holds the answer.

**`reads` stays out.** In reads mode every other country becomes inaccessible, so every cross-country read trips.
Diplomacy and detection read other countries all the time, which would slow the sitting a great deal. The answer is
also no longer needed. The safety net (`src/country_safety_net.hpp`) runs only code that writes nothing inside the
fence, and every country is read-only for the whole pass, so reads from workers never race a writer. Reads would
matter only for running a subtree that writes its own country on a worker, and the net does not do that.

## Reading the result

```powershell
.\.venv\Scripts\python.exe tools\analyze_write_watch.py research\private\4_6_0_6b23d65a\<log> `
    --manifest research\builds\4_6_0_6b23d65a\manifest.json --output research\private\4_6_0_6b23d65a\<log>.summary.json
```

For each candidate it prints how many accesses went outside the watched country, what they went to, and which engine
routine made them, with the first call chain seen. Read it like this:

| The summary says | It means | What follows |
|---|---|---|
| `nothing outside its own country was touched`, with thousands of windows | In those days the subtree wrote no other country, no random state and not the scratch message. | The subtree is a candidate for a worker. Go on with the list in the development note on the country split (*What moves a subtree next*). |
| `write another country` | The named routine writes a field of another country, at the listed offsets. | Each such routine has to be deferred to the main thread (`smt::defer`), or the subtree stays serial. |
| `write random_state` or `write random_last` | The subtree draws from the main random generator. | Expected. The per-country streams (`src/country_rng.*`) take these draws on a worker. |
| `write scratch_message` | A country that receives no messages built a message in the one shared scratch object. | Expected. Inside a piece's split each worker gets a null message of its own (`src/split_enablers.*`). |
| `read another country` (runs with `reads`) | The subtree reads those fields of other countries. | Safe on a worker only if no subtree writes those fields of its own country in the same pass. That second half is not in this log; see *Limits*. |
| `(another thread)` | A thread other than the one in the daily update touched a watched object during a window. | Something else runs beside the daily update. Find it from the call chain before any split. |
| `dropped` or `protection failures` above zero | The log is not the whole picture. | Do not conclude "nothing touched" from this run. |
| `owned memory` (writes apart, not counted) | The run wrote an object its country's lists name (a special project, a situation), or its own thread's scratch pool. | Expected. The pieces check each day that no two empires name one object (`src/country_owned.hpp`). |
| `unfenced:` lines | The system would not let the fence protect that region, so writes there were not seen. Nothing was changed there. | `sitting_go.py` accepts up to 16 named holes a run (`--max-unfenced`) and lists them; a hole the totals count but no line names refuses the run. |
| `windows` far below `calls` | Most calls were not watched: `unknown_callers` in the totals line says how many reached a candidate without a registered country. | Read the totals line; a candidate has a caller the static check did not see. |

**What the verdicts switch on (A7 option 1).** Each candidate is one evidence-gated feature: `research` is
`piece_research`, `projects` is `piece_projects`, `diplomacy` is `piece_diplomacy`, `detection` is `piece_detection`. A
verdict of `clean` or `clean apart from the random generator` lets that bit leave `evidence_gated_features` in
`src/feature_names.hpp` (and `EVIDENCE_GATED` in `tools/hook_overlaps.py`), so the release defaults start it. A verdict
of `touches shared state` keeps the bit off; the named routine is the next thing to defer. `ships_monthly` has no
candidate here yet: a fleet's ships would need a watch of their own.

**The go (I9).** In the sitting's pause, `tools/sitting_go.py <results folder>` applies the rules above and
writes `sitting_go.json`. It needs a window for every switch: the totals line now carries `candidate_windows`, each
candidate's windows by name, because a candidate whose hook never ran reads `clean` with nothing to show for it. It also
keeps out a candidate touched by another thread during its windows, takes a save section only when it reads strictly
`clean` (the streams do not cover a save) and adds `save_split` with the first one. A run with dropped trips,
protection failures, no totals line or no heap fence switches nothing on.

A code address such as `0x8f9450` is an RVA of the game executable. An address such as `ucrtbase.dll+0x...` is outside
it: a C runtime copy made on the game's behalf, and the call chain names the engine routine that asked for it.

## Limits

- **Pages the watched country shares with a neighbour stay open.** Countries sit side by side in arrays of 15,432-byte
  objects, so up to one page at each end of a neighbour is not watched while its neighbour's subtree runs. Over a
  month every country is the neighbour of only two others, so most of each object is watched most of the time.
- **Only the country object itself is watched.** A list or map a country owns elsewhere on the heap is not. A subtree
  that appends to another country's list through that country's pointer trips on the count field in the object, not
  on the list's memory.
- **Shared managers are not watched**, beyond the three globals in the manifest. A new global costs one line in the
  manifest's `globals` list.
- **A country's writes to its own object are not logged**, so the `reads` run cannot say on its own whether a field
  read across countries is also written by its owner in the same pass.
- **A system call that writes into a watched page fails** instead of tripping. None is expected inside these subtrees;
  an error popup during a run would be the sign.
- **While one thread is being let through a page, another thread's access to that page is not seen.**
- The answer holds for the days that ran and the save that ran them. A subtree that touched nothing in one month has
  not been shown to touch nothing in a war or a federation vote; run 3's subtrees need a save where those happen.
