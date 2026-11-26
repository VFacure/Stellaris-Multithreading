# Running the country write watch (A3)

The country split needs one fact that static analysis cannot give: while one subtree of a country's daily update runs
for country X, what does it touch that is not X's own? The country write watch answers it from a running game. This
note says how to run it and how to read the result. `research/Country Daily Split.md` explains why the answer is
needed, and `src/country_write_watch.hpp` explains how the watch works.

The Star runs the game. Workers do not.

## What the watch does to the game

It changes no result. While a watched subtree runs, the other countries and three shared globals are write-protected.
An access that trips is logged, let through, and the page is protected again. The game runs slower while the watch is
loaded. Closing the game removes it; nothing is written into the game folder.

## What you need

- Stellaris 4.6.0, the executable this build is qualified for (`TESTING.md` names its hash). The injector refuses any
  other.
- A **copy** of a late-game, non-Ironman, single-player save made on 4.6.0. More empires give more evidence. Keep the
  original untouched, and never load a save made in a watch session into a real campaign.
- A build folder that holds `smt_inject.exe` and `stellaris_mt.dll` with the watch in it. The commands below call it
  `$b`.
- The Star's usual preparation for a game session: the backups, and a Defender exclusion for the build folder.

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

One run is one game session: the watch binds once per game process, so a new choice needs a new game start.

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

## The runs to make

| Run | Choice | Game days | Why |
|---|---|---|---|
| 1 | `research` | 31 | Every country passes its monthly slot once. Writes outside the country decide whether research can go to a worker. |
| 2 | `research,reads` | 10 | Which other countries' fields the research subtree reads. Slower. |
| 3 | `projects,diplomacy,detection` | 31 | The three subtrees that are cross-country by purpose: how much of each would have to be deferred. |

Run 1 alone unblocks the next step for the research subtree. Runs 2 and 3 can follow in later sessions.

## Reading the result

```powershell
.\.venv\Scripts\python.exe tools\analyze_write_watch.py research\private\4_6_0_6b23d65a\<log> `
    --manifest research\builds\4_6_0_6b23d65a\manifest.json --output research\private\4_6_0_6b23d65a\<log>.summary.json
```

For each candidate it prints how many accesses went outside the watched country, what they went to, and which engine
routine made them, with the first call chain seen. Read it like this:

| The summary says | It means | What follows |
|---|---|---|
| `nothing outside its own country was touched`, with thousands of windows | In those days the subtree wrote no other country, no random state and not the scratch message. | The subtree is a candidate for a worker. Go on with the list in `Country Daily Split.md` (*What moves a subtree next*). |
| `write another country` | The named routine writes a field of another country, at the listed offsets. | Each such routine has to be deferred to the main thread (`smt::defer`), or the subtree stays serial. |
| `write random_state` or `write random_last` | The subtree draws from the main random generator. | Expected. The per-country streams (`src/country_rng.*`) take these draws on a worker. |
| `write scratch_message` | A country that receives no messages built a message in the one shared scratch object. | Each worker needs its own scratch message before the subtree can leave the main thread. |
| `read another country` (runs with `reads`) | The subtree reads those fields of other countries. | Safe on a worker only if no subtree writes those fields of its own country in the same pass. That second half is not in this log; see *Limits*. |
| `(another thread)` | A thread other than the one in the daily update touched a watched object during a window. | Something else runs beside the daily update. Find it from the call chain before any split. |
| `dropped` or `protection failures` above zero | The log is not the whole picture. | Do not conclude "nothing touched" from this run. |
| `windows` far below `calls` | Most calls were not watched: `unknown_callers` in the totals line says how many reached a candidate without a registered country. | Read the totals line; a candidate has a caller the static check did not see. |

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
