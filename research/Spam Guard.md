# Spam guard

Stellaris 4.6.0 (`stellaris.exe` sha256 `6b23d65a…`). The feature `spam_guard` (second mask word, bit 26): a general
governor for engine operations that repeat pointlessly, with the ethics repair as its first operation. Static analysis of
the executable, the two modded sittings of 2026-11-30 and 2026-12-01, and tests on the engine's own routine bytes; the game
was not run. **[E]** marks evidence (code, captures or tests), **[I]** inference.

## Result

- **One definition, one governor.** An operation is spamming for one scope (a country, a planet, a fleet) on one game day
  when it runs more than `threshold` units (default 64) without reaching its goal. The governor counts only declared
  operations. On a trip it cuts that scope to the least that keeps the game correct: first a few passes a day (`budget`,
  default 2), else one run every `every_days` days (default 30), and only if neither is possible, skipping. The cut lifts on
  the goal, on a change of the operation's inputs, and on a load or new game. Adding an operation is one declaration
  (`SpamOperation`, `src/spam_guard.hpp`) plus its reviewed routines in the build manifest.
- **The ethics repair is the first entry, proven on the engine's bytes.** A repair that converges is untouched: the same
  ethics, the same random draws and the same passes. A repair that spins runs the engine's own first 64 passes, then 2 a
  day, and ends each call through the engine's own exit. The other callers are untouched.
- **Four more operations are guarded before they are seen spinning.** In both sittings, the ethics repair is the only
  operation repeating anywhere near spam rates. Outside it, the 61-mod game and the game without Ethics and Civics Classic
  cost the same within 1.1% on the main thread. The static scan finds five other re-selection loops (section 4). Four of
  them are retry loops that make a name, a species name or a trait set, and are guarded pre-emptively (section 7). A call
  site is cut only after ten of its calls in one game day have used every try. The cut leaves through the engine's own
  exhaustion branch. The fifth, `RandomizeDeposits`, makes progress on every pass and is not a retry loop.
- **The detector.** Every guarded operation is counted per scope per game day. A scope at spam rates gets one plain line
  in `stellaris_mt.log`: what, which scope, how many passes, and whether it was cut or only observed. `cut = off` makes
  the guard a pure detector: it watches and writes, and the game runs exactly as without it (section 8).
- **Expected gain on `modded_2260.sav` with the mod's ethics as they ship:** the repair's 3,041 Mcycles a day (64% of the main
  thread) fall to about 6, and the day falls from 1.403 s to about 0.50 s. That is the time the same game measures without
  the faulty mod (0.499 s).

## 1. What spam is

**The definition** (in one place, `src/spam_guard.hpp`): an operation, for one scope, on one game day, that runs more than
`threshold` units without reaching its goal. A unit is a pass of the operation's loop, or a run of the routine when it has
no loop. Its goal is the state it drives toward (for the ethics repair: the country's ethics points equal the cap).

**Why 64.**
- **[E] A valid ethics repair lowers the points by exactly one per pass.** It removes a regular ethic, or downgrades a
  fanatic or an absolute one. Otherwise the pick is the engine's null ethic and the
  loop exits.
- **[I] So a valid repair needs at most (points − cap) passes.** A country's points are at most 3 per axis. The base game
  has 8 axes, so at most 24 points; Ethics and Civics Classic has 12, so at most 36. Every valid repair therefore finishes
  in under 64 passes.
- **[E] A spinning repair runs the engine's whole limit of 1,000 passes every day.** The limit is `mov eax, 0x3e8` at
  `0x48b939`, and the sitting measures it at 3,041 Mcycles a day.
- **The threshold sits between the two:** about twice the largest valid need, and 16 times below the spin.

**Valid heavy work never trips it.** Only declared operations are counted. Pathfinding, modifier rebuilds and the AI's
weights are not operations of the guard, however often they run. Within a declared operation, a call that reaches its
goal within its budget never trips, however many calls a day a scope makes. The test runs 300 scopes for 90 days at heavy
valid use with no trip.

**The settings** (`stellaris_mt.ini`, section `[spam_guard]`, written by the installer and kept on upgrade):

| Key | Default | Range | Meaning |
|---|---|---|---|
| `threshold` | 64 | 8–100,000 | units a scope may run in a game day without reaching its goal |
| `budget` | 2 | 1–1,000 | passes a day a cut scope still gets |
| `every_days` | 30 | 1–3,600 | days between two runs of a cut scope whose operation has no passes |

The reader fails closed, like the rest of the file: an unknown key, a repeated key, or a value outside its range makes the
whole file invalid, and the loader starts nothing. The feature is on in the release defaults.

## 2. The governor

`src/spam_guard.cpp`; one table for every operation.

- **Declaration.** Each `SpamOperation` declares:
  - its name;
  - its reduction (`pass_budget`, `every_n_days` or `skip`);
  - the engine's own pass limit (for the estimate of passes held back);
  - whether its units are passes;
  - `applies`: the call is the one declared;
  - `scope`: the key, shown in the log;
  - `inputs`: a fingerprint of what decides the outcome;
  - `goal` and `pass_goal`;
  - `stop`: what the per-pass routine returns to end the loop the engine's own way;
  - what a skipped run returns.
- **Hooks.**
  - The operation's routine is hooked at its entry and acts only when its return address is the reviewed call site + 5;
    every other caller runs the engine's code untouched.
  - An operation with passes also has the routine its loop calls once per pass hooked. That hook acts only when called
    from the reviewed site inside the loop, during a governed call on the same thread. Every other caller gets the
    engine's result unchanged.
  - A nested call of the same operation is the engine's.
- **Per call.**
  1. The scope's record is found (the table holds 4,096 scopes; when it is full, a new scope runs the engine's code).
  2. If the scope is cut and its inputs differ from what its last run left, the cut lifts.
  3. An uncut scope's budget is the threshold minus what it already ran today. A cut scope gets its reduction.
  4. The engine's routine then runs. At each pass the governor counts. A pass whose result reaches the goal ends the
     count; at the budget, the pass routine returns `stop` instead of its result, so the loop ends through the engine's
     own exit.
  5. After the call: a goal reached is counted, and lifts a cut. An uncut call stopped at its budget trips the scope.
     The fingerprint after the run is kept.
- **Game day and epoch.** The key is `game_day_key` (`src/game_epoch.hpp`): the epoch moves on a load, a new game, or a day
  that goes backwards, and the whole table is cleared when it does. The guard is a listener of the game epoch, so the load
  and new-game hooks are installed with it.
- **Multiplayer.** The engine runs alone in multiplayer: every call passes straight through.
- **Cost.** One return-address compare per call of each hooked routine. Governed calls take one short lock before the run
  and one after; passes take no lock.

**The log** (`stellaris_mt.log` beside the DLL, always on with the feature). Every 30 game days, one line per operation:

```
spam_guard <operation> <local time> days <first>-<last> (<n>): calls <c>, passes <p> (goal reached in <g> calls, at most <m> passes), trips <t>, cut calls <k> (<kp> passes), skipped <s>, lifted <l>, up to <h> passes held back; cut: <scope ids | none>
```

Each trip and each lift also gets a line, at most eight a window per operation:

```
spam_guard <operation> <local time> day <d>: scope <id> tripped after <n> passes without reaching its goal; cut to <b> passes a day
spam_guard <operation> <local time> day <d>: scope <id> cut lifted: <it reached its goal | its inputs changed>
```

An operation without passes writes `runs` in place of `passes`, and its trip line ends `cut to one run every <n> days` or
`skipped`.
- **List length.** The `cut:` list holds as many ids as fit, about 13; `trips` counts every one.
- **Line length.** The longest window line, with ten-digit totals and the widest ids, is 447 characters, under the log
  writer's 509.

## 3. The first entry: the ethics repair

`tools/spam_guard.py` recovers each fact from the executable and checks it against the manifest (section
`spam_guard.ethics_repair`). It writes the test fixture. The DLL refuses to start the feature unless the three routines
hash to their reviewed bytes and both sites hold their direct calls (`ethics_repair_routines_match`).

**[E] The facts.**
- **Caller.** `CCountry::DailyUpdate` (`0x7bdd90`, 4,123 bytes) phase 12 sums the cost (`+0x158`) of each ethic in the
  country's list (`country+0x1a30`). Only when the sum is over `ETHOS_MAX_POINTS` does it call the repair at `0x7bec8b`
  (return `0x7bec90`). The arguments are rcx = `country+0x1a20` (the ethos container: list `+0x10`, count `+0x1c`), rdx =
  the country, and r8 = the null ethic (`[0x333ecc0]`). The cap is the define's global `0x3341948`, which its registration
  thunk `0x410f20` loads before its `jmp`.
- **Repair.** `0x48b8f0` (`ethic.cpp`) spans 1,443 bytes over its primary and chained unwind ranges. Its second caller is
  `0x1881746`. Before the loop it sets the pass limit (`mov eax, 0x3e8` at `0x48b939`). Each pass:
  - weighs every ethic and draws one random number per candidate (`0x1c2df80`, `ethic.cpp` line 0x14e);
  - keeps the best, or exits if the best is the null ethic;
  - applies one change through the container's virtual remove (`+0x50`) and add (`+0x40`);
  - calls the recount `0x48b8b0` **once**, at `0x48be55` (return `0x48be5a`);
  - then runs `mov r13d, eax; cmp eax, ebp; …; jne <loop top>`.
- **Exit.** `ebp` holds the cap at that compare. On equality the code falls through to the epilogue, which only restores
  registers and returns.
- **Recount.** `0x48b8b0` (51 bytes) is a leaf: the sum of `+0x158` over the list. It has two other callers, `0x588f9d`
  and `0x58900b`.
- **What a pass changes.**
  - The remove (`0x48b450`, 33 bytes) is a plain list erase (`0x494dc0`, 145 bytes, no calls).
  - The add (`0x48bea0`, 293 bytes):
    - asks the ethic's validity slot (`+8`);
    - finds the ethic's place by a binary search on its id;
    - inserts it into the sorted array (`0x2974d0`, which grows the array), after an erase (`0x28c420`) when it
      replaces an ethic of the same category;
    - writes to the error log ("Ethic '%s' already present in ethos") only for a duplicate.
  - No modifier, event, history entry or flag is touched by the apply step. **[I]** The weights are evaluations of the
    ethics' attraction blocks, which read the game.
  - So the passes a cut omits change only the list, the random stream and the profiler's counts. The state the country
    keeps is always one the engine's own passes produced.

**[I] The proof.**
- **A recount that returns the cap ends the loop exactly the engine's way.** The only exit at that point is the compare
  with `ebp`; the epilogue writes nothing. The country is left as the last pass left it, which is a state the engine's own
  call passes through.
- **A budgeted call is an exact prefix of the engine's call.** The same passes run in the same order on the same state,
  with the same random draws, because the guard reads and changes nothing until it returns `stop`.
  - A converging call reaches the cap within its budget, so it is bit-identical.
  - A cut call stops on a state the engine passes through.
  - Across days, the state persists. The cut country walks the engine's own walk, 2 passes a day instead of 1,000.
- **Scope, inputs and goal.**
  - `applies`: rcx = rdx + `0x1a20`.
  - `scope`: the country id (`country+0x20`).
  - `inputs`: a hash of the cap, the count and the ethic pointers held.
  - `goal`: the points equal the cap.
  - `pass_goal`: the recount returned the cap.
- **What lifts a cut.** Anything else that changes the country's ethics or the cap lifts its cut through the inputs:
  events, effects, the player, the second caller, or an ascension perk. The country then gets the full threshold again.
- **What the guard does not do.** It does not fix the mod: a cut country stays over the cap, exactly as the engine leaves
  it after 1,000 passes. The guard bounds the cost for any mod whose ethics make the engine's
  ethos repair spin.

**[E] The test on the engine's bytes** (`tests/spam_guard_test.cpp`, part B). The fixture's routines are relocated and
run against stand-in ethics.
- A converging repair gives the same ethics, the same draws and the same single pass, governed or not.
- A locked repair runs the engine's 1,000 passes plain. Governed, it runs 64 passes with the identical draw prefix, then
  2 a day.
- A recount from another caller during a governed call gets the engine's own sum.
- A call from another caller runs its 1,000 passes, uncounted.
- A change of the ethics lifts the cut and the repair finishes.
- A load retries the country in full.

## 4. Candidates

**Method.**
- **[E] Sittings.** In both sittings' steps P and A, every main-thread sample whose stack passes through the repair was
  removed, and the rest ranked by inclusive cycles per game day (`tools/hotspot_compare.py`'s sampler reader and unwind
  map).
- **[E] Static scan.** Every function in the unwind table (113,576), with its chained ranges merged, was scanned for loops
  bounded by an immediate counter:
  - **down:** a location set to an immediate of at least 10 before the loop and decremented inside it (the repair's
    shape);
  - **up:** incremented and compared with an immediate of at least 10 at the back edge.

  For each loop the scan records whether its body draws from the engine's random generator (`0x1c2df80`: a "pick again
  until valid" loop) and whether it has an early exit. The scan finds the ethics repair, which checks it. It found 1,170
  bounded loops (584 down, 586 up); 9 of them draw random numbers.

**[E] The sittings.** Main-thread Mcycles per game day:

| Step | Main thread | Under the repair | The rest |
|---|---|---|---|
| 61 mods, P (with the DLL) | 4,730 | 3,041 | 1,689 |
| without Ethics and Civics Classic, P | 1,670 | 0.3 | 1,670 |
| 61 mods, A (without the DLL) | 5,265 | 2,888 | 2,378 |
| without Ethics and Civics Classic, A | 1,990 | 0 | 1,990 |

- **Step P.** Outside the repair, the two games differ by 1.1%.
- **Step A.** The 19% difference is spread across rendering, per-frame work and the daily update. The largest single
  exclusive difference is 53 Mcycles a day (an `ntdll` wait). No routine shows a spam-sized ratio. **[I]** Frame-bound
  work grows with seconds per game day: a 1.58 s day draws about 2.7 times as many frames as a 0.59 s day.

**The loops found.** "Not hot" means below the 400 hottest functions in all four steps (under 4.5 to 7.2 Mcycles a day).

| Loop | Where | Bound | In the sittings | Verdict |
|---|---|---|---|---|
| `0x48b8f0` loop `0x48b962` | ethics repair, `ethic.cpp` | 1,000, down, random draws | 3,041 Mcycles a day (61 mods) | **entry 1** |
| `0x2f8660` loop `0x2f9fb0` | `CGameState::DailyUpdate` ("generated %i random numbers") | 1,000, up | part of the daily update | fixed work: a 30-byte body, no goal and no early exit. **Not a candidate.** |
| `0x4f5580` loop `0x4f59a0` | `species.cpp` (draws at lines 0x3a0, 0x5fb) | 100, down, random draws | not hot | **guarded:** `species_traits` (section 7) |
| `0x4fce60` loop `0x4fceb0` | `species.cpp` line 0x7d1, species names | 100, up, random draws | not hot | **guarded:** `species_name` |
| `0x504d90` loop `0x504ed0` | `namelist.cpp` lines 0x19d, 0x1ad | 100, up, random draws | not hot | **guarded:** `name_pick` |
| `0x50b7f0` loop `0x50ba08` | `namelist.cpp` line 0x3c6 | 100, up, random draws | not hot | **guarded:** `name_unique` |
| `0xde5940` loop `0xde6286` | `CColonyCarrier::RandomizeDeposits` | the missing deposits, down | not hot | **Not a retry loop** (section 7): every pass places a deposit. |
| `0x15e1f10` loop `0x15e1ff5` | species editor (interface) | 100, up, random draws | not hot | **Not a candidate:** interface, not simulation. |
| `0x3ce320` loop `0x3cf230` | idler frame | 10,000, up | the frame is hot; the loop is not | **Not a candidate:** it finds a free `.png` name for a screenshot. |
| `0xa321e0`, three loops | per-frame slot | 81, down | 128 (61 mods, P) | **Not a candidate:** fixed count, no early exit. |
| `0xd82160` loop `0xd822a0` | — | "512" | 7 | **False positive:** 0x200 is a flag bit; the loop walks a list. |
| `0xc36e30` loop `0xc372f0` | — | "872" | under the daily update | **False positive:** 0x368 is a thread-local slot offset. |

**Under the daily updates.** From `CCountry::DailyUpdate` (582 functions within three direct calls) and
`CGameState::DailyUpdate` (1,533), the only bounded loop with an early exit and a large counter is the ethics repair. The rest are fixed
counts of 11 to 26 with no early exit.

**The decision.** The owner asked for the candidates to be guarded pre-emptively (2026-12-01), without waiting for a
capture that shows one hot. Section 7 decides each one: its goal test, its scope, a threshold that only a proven spin
reaches, and the proof that a cut ends in a state the engine itself produces.

**Limits of the scan.** It finds loops bounded by an immediate counter. A retry loop bounded by a count read from data,
or one with no bound, is not in it. For those, the sittings are the evidence, and outside the repair no routine in them
repeats at spam rates.

## 5. Risks

- **The random stream.** From a trip on, the game draws fewer random numbers than an unguarded game would. The rest of the
  game then sees a different sequence than it would have, as with any change of timing. Single player only; the guard
  passes multiplayer through.
- **A legitimately long repair.** Impossible for the ethics repair below 21 axes (section 1). If an operation ever needed
  more, the scope would keep moving at its budget and lift on reaching its goal.
- **A changed game.** A patch that changes any of the three routines or either site makes the DLL refuse the feature
  (`modified_code`) instead of guessing.
- **The recount hook.** The recount is a 51-byte leaf with three callers. The two foreign callers go through the detour
  and get the engine's result unchanged (tested), at the cost of one compare per call.
- **A full table.** Beyond 4,096 scopes, a new scope runs the engine's code; nothing breaks.
- **A malformed `[spam_guard]` section** makes the whole settings file invalid, by the same rule as `[features]`.
- **A cut retry loop can change a result.** A call cut after 2 tries gets the engine's fallback (an empty or default
  name, a repeated species name, the fallback trait set) where try 3 to 100 might have succeeded. That is why only a
  call site whose calls have already run out ten times in a game day is cut, and why one call that succeeds lifts it.

## 6. Expected gain and what a sitting should show

On `modded_2260.sav` with the 61-mod playset, step P (with the DLL):

- **With the mod's ethics as they ship** (the fault present):
  - On the first day: `spam_guard ethics_repair … scope 16777225 tripped after 64 passes without reaching its goal; cut to
    2 passes a day`.
  - From then on, the call at `0x7bec8b` (return `0x7bec90`) costs about 3,041 × 2 / 1,000 ≈ 6 Mcycles a day instead of
    3,041. Anything under 50 confirms the cut.
  - The main thread falls from 4,730 to about 1,700 Mcycles a day, and the day from 1.403 s to about 0.50 s.
  - The first 30-day line shows the country under `cut:`: 30 calls, 64 + 29 × 2 = 122 passes, 1 trip, 29 cut calls, and
    up to 936 + 29 × 998 = 29,878 passes held back. Each later window shows 30 cut calls and 60 passes.
- **Step A** (without the DLL) is unchanged in both cases.

## 7. The retry loops (guarded pre-emptively)

Four engine loops try up to 100 times to make something and then take a fallback the engine defines itself. None was hot
in a sitting; they are guarded so that a mod that makes one spin (an empty name list, a species class whose names are all
used, traits that can never be valid together) is caught the first game day it happens. `tools/spam_loops.py` derives
each loop from the instructions on every build and checks the manifest's `spam_guard.loops`. The game was not run.

| Operation | Routine (4.6.0 / 4.6.1) | Control run (4.6.0 / 4.6.1) | One try ends | When every try fails |
|---|---|---|---|---|
| `name_pick` | `0x504d90` / `0x505ea0`, `namelist.cpp` | `0x504fa2` / `0x5060b2`: `inc ebx; cmp ebx, 100; jl` | after each draw; an empty name draws again | returns the empty name |
| `name_unique` | `0x50b7f0` / `0x50c900`, `namelist.cpp` | `0x50bc12` / `0x50cd22`: `inc r15d; cmp r15d, 100; mov rbx, [rbp+0x60]` | after each duplicate | returns a default name |
| `species_name` | `0x4fce60` / `0x4fdf70`, `species.cpp` | `0x4fcffb` / `0x4fe10b`: `cmp r15d, 100; lea rax, [species.cpp]` | after each name already in use | keeps the last name drawn |
| `species_traits` | `0x4f5580` / `0x4f6690`, `species.cpp` | `0x4f59a0` / `0x4f6ab0`: `test ebx, ebx; jle` at the loop's top | after each invalid trait set | takes its fallback branch |

**[E] The mechanism.**
- **The hook.** Each control run is a mid-routine hook (`src/mid_hook.hpp`). The handler does the run's work exactly:
  - the counter's increment;
  - the compare's flags (CF, PF, AF, ZF, SF, OF; for `test`, AF is left as it was);
  - `name_unique`'s load into rbx, `species_name`'s lea.

  It then picks the branch the engine would take. `tools/spam_loops.py` proves four things about each run: its bytes are
  whole instructions, no branch of its routine lands inside it, it does not move rsp, and where the hook resumes no
  instruction reads flags the hook does not set.
- **A call.** The hook needs no entry hook. The loop's own counter says where a call is: it restarts at its first value
  for every call.
- **The scope.** The scope is the routine's caller, its return address as an offset from the executable's base. The hook
  finds it by unwinding from the site with the registers the run sees, once per call. One spinning call site is cut while
  every other caller of the same routine runs untouched.
- **The goal test.** A call that ends before its bound has reached its goal: it made its name, species name or trait set.
  The guard sees it when the next call on that thread starts and the counter has restarted without running out.
- **No inputs fingerprint.** What decides these loops is the name list or the set of names in use. Hashing that on every
  call would cost more than the loop. A cut lifts on the goal, and on a load or new game.
- **The threshold.** At least 10 × the bound: 1,000 tries a game day, from one call site, in calls that ran out. A valid
  call never runs out, so valid use never counts toward it, however busy the call site (tested: 3,000 calls a day, each
  needing up to 99 tries, for 40 days, never trip). A call that runs out is already on the engine's failure path.
- **The cut.** A tripped call site's later calls each get `budget` tries (default 2). Then the hook leaves through the
  exhaustion branch: the compare's flags as at the bound, or the fallback continuation. This is exactly the state the
  engine reaches when its 100 tries fail, with the call's real counter. A spinning call costs 2 tries instead of 100.

**[E] The tests** (`tests/spam_loops_test.cpp`, both builds, on the routines' own bytes from `spam_loops.bin`):
- **The hash check.** The four routines and runs are checked against their reviewed hashes, and a changed byte is
  refused.
- **Hooked equals plain.** Each run is executed plain, at every counter value of a whole call, and again through its hook,
  written by the production `prepare_mid_hooks`/`apply_mid_hooks`. The hooked run lands where the engine's does, with the
  same rax, rbx, rbp, rsi and r15, at every try.
- **The trip.** Ten calls that run out trip the call site.
- **The cut.** The next call's second try lands on the exhaustion branch with the engine's registers.
- **The lift.** A call that succeeds lifts the cut, and the next call runs in full.
- **Detector mode.** With `cut = off`, fifteen spinning calls per loop run exactly as plain, with one observed line each.
- **The scope.** The unwound caller equals the real return address.

**[E] `CColonyCarrier::RandomizeDeposits` (`0xde5940`) is not a retry loop.**
- **The loop.** Its loop (`dec r14d … jg 0xde6683`) places `NGameplay.MIN_BLOCKED_DEPOSITS` (the define at `0x33419f4`)
  minus the deposits already there, one per pass. Every pass makes progress, and the loop ends when they are placed.
- **The "20" in the scan.** It is `mov edx, 0x14`, an argument of a thread-local guard, not a bound.
- **Verdict.** A guard would have no "without progress" to detect. Not guarded.

**[E] Nothing else to count.** The other loops in section 4 are fixed-count work with no goal: the daily random draws,
the per-frame slots, and the screenshot name search. None of them can repeat without progress, so a counter would only
cost time. Under `CCountry::DailyUpdate` and `CGameState::DailyUpdate` no loop bounded by a count read from data retries
anything (section 4). The four retry loops and the ethics repair are the engine's whole set of "try again until valid"
loops the scan can see.

## 8. The detector: if your modded game is slow

**In plain words:** if your modded game gets slow, play until it does, then send `stellaris_mt.log` (it is next to
`stellaris.exe`). Every guarded operation is counted for each empire, planet or call site, every game day. When one
starts repeating without getting anywhere, the log says so in one line.

```
spam_guard ethics_repair 2026-12-01 18:40:12 day 3: scope 16777225 tripped after 64 passes without reaching its goal; cut to 2 passes a day
spam_guard name_unique 2026-12-01 18:41:03 day 40: call site 0x6b2f31 is spamming: 1000 tries today without reaching its goal; observed, not cut (cut = off)
```

- **What it says.** Each line names the operation, the scope (an empire, planet or fleet id, or the engine's call site for
  a retry loop) and the passes it used that day. It also says whether the guard cut it or only observed it.
- **How many lines.** At most eight such lines per operation every 30 game days, plus one summary line per operation per
  window. An "observed" scope gets at most one line a day.
- **The settings** (`[spam_guard]` in `stellaris_mt.ini`):
  - `detect = on` (default): write those lines. `off`: only the 30-day summaries.
  - `cut = on` (default): cut what is found spamming. `off`: the detector mode. The guard counts and writes but never
    cuts, never skips, and never ends a loop early, so the game runs exactly as without it (tested on the ethics stand-in
    and on all four engine loops).
- **Multiplayer.** The engine runs alone and nothing is counted.
