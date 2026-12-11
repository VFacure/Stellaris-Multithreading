# Script time on BENCH_2368

Where the main thread's script time goes on the canon save, and the first lever built from it (`docs/dev/PLAN.md` step 6).
Static analysis of the bench captures only: the game was not launched for this note.

## Result

- **Script is about 10% of the main thread on this save, not 23%.** Trigger and effect evaluation is on the main
  thread's stack in 9.8% of run B's samples (48 ms of a 491 ms game day) and 8.4% of run A's (57 of 676 ms,
  the engine's own code paths). The 23% of an earlier whole-engine split (a development note) came from another game (61 mods, 800 stars) and
  a looser rule (every routine whose source file is script code).
- **The main thread's largest phase is the micro update**: fleet movement and combat, 55% of the main thread in both
  runs (271 ms a day in B, 363 in A). The AI phase is 14%, the daily update 18%, the monthly update 4%.
- **Triggers are 86% of the script time**, effects 14%. Events themselves are small: the event trigger routine is
  0.5 ms a day; what on_actions cost is the effects of the events they fire.
- **No single asker holds more than about 6 ms a day.** The largest are the AI's decisions, the weighted modifier
  blocks, the effects of on_action events, the game rules of the pop-group update and the daily tech alternatives.
- **Built: `ai_decisions_weekly`.** The AI's decision planner, the largest script asker and pure AI thinking, now runs
  only on the days an empire at peace plans. Estimate: about 8 ms a day of main-thread time on this bench (the
  observer AIs plan monthly), about 5 ms in a player's game; the bench confirms it on a development build.

## Method

- **Captures.** Runs A and B (`research/private/bench/runs/A|B/sample.jsonl`): 120 s of every thread's stack every
  32 ms, mid-year. The main thread is the thread with the most CPU; it has 3,835 samples in A and 3,772 in B. It is
  98% busy, so one sample is about 1/3,800 of a game day: 0.18 ms a day in A, 0.13 in B.
- **Script frames.** The 515 trigger classes and 507 effect classes of 4.6.1, from their factories
  (`tools/map_script_classes.py`, with the 4.6.1 anchors: the `is_multiplayer` trigger vtable `0x274e420`, the effect
  base constructor `0x43ce20`). A trigger frame is any class's evaluation (slot 3) or its evaluate wrapper (slot 2,
  `0x3dbbc0`); an effect frame its execution (slot 11) or its wrapper (slot 10, `0x43e300`). The event trigger
  (`0x9f8f00`), event run (`0x9f9d40`) and scripted trigger (`0x1af9bf0`) routines count too.
- **The asker** of a sample is the first engine routine above its outermost script frame (our detours skipped), named
  by the strings it uses. Its phase is the innermost phase-map routine on the stack.
- **Stacks.** 89% of the main thread's stacks reach the thread start; 11% are cut at 32 frames, which keeps the inner
  frames, so script is still seen, but the asker or the phase can be lost (the "stack cut" row).
- **Limits.** Samples measure time, not calls. Whether the same question is asked twice cannot be read from a stack,
  only from the asker's code (below).

## Ranking

Run B, main thread, ms per game day. Run A's figure follows where it differs.

| Asker | ms/day | Phase | What asks |
|---|---:|---|---|
| AI decisions: `potential`, `allowed`, `ai_weight` | 6.1 (A 4.9) | AI | The interior minister's decision planner `0xcdd940`: every decision on every planet and sector |
| Weighted modifier blocks (`factor`, `weight`) | 6.0 | AI, daily, monthly, frame | Many: the AI ship designer's component weights, AI weights, script values |
| Effects of on_action events | 4.9 (A 7.4) | monthly, daily | `immediate` blocks of events the on_actions fire; mostly the modifier flush inside them |
| Game rules (`CGameRules::Evaluate`) | 4.4 | daily | The pop-group update: `CanPopGroupFollowIdeology`, `CanPopGroupJoinFactions`; sensors |
| `technology.potential` | 3.4 (A 5.1) | country daily | The research alternatives (`technology_status.cpp`): a new draw scans every tech of the area |
| Stack cut, no asker | 2.7 | - | Deep script, cut at 32 frames |
| `opinion_modifier.trigger` | 2.2 (A 3.0) | daily, monthly | Opinion sums for the AI's daily attitude update and the monthly opinion pass |
| Composite trigger roots | 1.7 | country pulses | The monthly and yearly pulse events' triggers |
| `strategic_resources.visibility_prerequisite` | 1.4 (A 4.2) | AI, GUI | Deposit visibility for AI planning and the map |
| Triggered pop-group and planet modifiers | 1.3 | daily | The pop-group update |
| Resource tables, megastructure `possible`, `policy_group.potential` | 1.2 each | AI, daily | |
| Everything else | under 1 each | | Casus belli, factions, edicts, buildings, starbases, policies |

By phase: the daily update 17 ms (its country loop 5.7), the AI 10.8, the modifier flush inside effects 4.4, the
monthly update 3.4, the frame 3.4.

## The same question again

- **Inside one AI update** repeats are already answered from memory: `scripted_trigger_cache` reused 26,600
  evaluations a day in run B's first window (27% of the scripted triggers asked there), and `ai_weight_cache`,
  `rule_cache` and `opinion_cache` sit beside it. The AI phase is the only stretch where the game state stands still,
  so it is the only place a trigger's answer can be reused exactly.
- **The decision planner asks no question twice in a run.** It scores each planet once (`0xcddda0`, all decisions).
  Its waste is the run itself: an empire at war runs it every day and enacts at most one decision per run.
- **The daily country checks** (tech alternatives, policies, casus belli, edicts, the pop groups' game rules) ask each
  object once a day. Their answers rarely change, but script can make any of them change on any day, and no static
  proof says when, so there is no exact cache for them.
- **The tech alternatives are ordinary work.** The routine `0x8fe530` runs every day for each country and area
  (`0x8fa8d9`), keeps the alternatives that are still researchable, and only when too few remain draws new ones from a
  scan of every tech of the area. 32 of its 40 samples are that scan. In the save, the 12 empires all have research in
  progress, and the 36 other countries keep full lists, so the scans are new draws after research completes, not a
  daily scan for nothing.
- **The AI ship designer is already spread by the engine**: it runs only when the designs are marked outdated, and for
  an AI only on its own day of the month (`0x7c0221`).

## The lever: `ai_decisions_weekly`

Second mask word, bit 49, on by default. `src/ai_decisions_weekly.cpp`, `tools/ai_decisions_weekly.py`,
`tests/ai_decisions_weekly_test.cpp`.

**The planner.** The interior minister (`0xcc30e0` on 4.6.1, `0xcc17a0` on 4.6.0) calls the decision planner
(`0xcdd940`, `0xcdbf80`) once per planning run, from one call instruction; nothing else calls it or holds its address.
The planner walks every planet of the empire (by sector when it has sectors) and scores every decision on each with the
scorer `0xcddda0`: its `ai_weight`, which first asks `allowed`, which first asks `potential`. It keeps the best,
checks that the empire can afford it and that it is still valid, and posts the command to enact it: at most one
decision per run. The minister reads nothing it returns.

**The cost.** In run B the planner is 69 main-thread samples, 9.0 ms a day, 46 of them in its triggers. The workers
run four times as much of it (the AI update is a parallel loop the main thread waits for). The planner runs on every
planning day: `weekly_ai` already holds an empire at peace to its weekday, or to its day of the month when
`ai_unmet_monthly` holds it (every AI in observer play), but an empire at war plans every day. In run B that was 7.2
empires a day at war and 0.5 on their own day.

**The change.** The planner is hooked. Before it runs, the hook asks the minister's country through the engine's own
getter (`0xcb98e0`, the planner's first call), keeps it only when the registry holds it under its id, and asks
`ai_planning_off_day` (`src/weekly_ai.hpp`): an AI empire, single player, on a day the planner of an empire at peace
would not run. On such a day the hook returns, and the decision waits for the empire's next planning day. War is not
asked: enacting a decision is not a reaction to a battle, and an empire at war keeps its daily planning for everything
else. An empire a human controls weighs every day it plans.

**Estimate.** With every AI on the monthly rhythm (observer play), the planner would run about 0.8 times a day against
7.7: about 90% less, about 8 ms a day of main-thread time on the bench, and four times that on the workers. In a
player's game the AIs that met the player keep the week: about 3.3 runs a day, about 5 ms saved. Once
`war_front_cadence` holds wars without a front to the peace rhythm, the saving is the planner runs of empires with a
live front.

**What it changes in the game.** An AI empire at war enacts its decisions on its planning days only: up to six days
later than before (a week), or up to 29 in observer play (the month), as an empire at peace already does. It enacts at
most one decision per run, as before. The player's empire is untouched.

**Evidence.**
- `tools/ai_decisions_weekly.py` derives the facts on each build and writes or checks the manifest section: the scorer
  is the one routine naming both "decision." and ".ai_weight"; the planner the one routine calling it (twice); the
  planner has exactly one call instruction, no jump and no pointer to it, and the instruction after that call reads no
  part of its result; nothing before the planner's first call writes `rcx`, and that call is the getter; the getter's
  instructions, in order, use the weekly AI layout's registry, entry layout, AI country id and full id; and the
  country virtual it ends in returns the object itself (`mov rax, rcx; ret` in the reviewed country vtable).
- `tests/ai_decisions_weekly_test.cpp` lays the planner, the getter, the minister and the country virtual at their
  RVAs in a reserved fake image and installs the production hook with MinHook on the engine's planner bytes. Forty
  countries (two human, ten at war) and a stale id over 70 days: a human weighs every day, every AI only on its
  weekday, at war too; in observer play with the unmet rhythm, only on its day of the month; multiplayer, the stale id
  and the unarmed feature weigh every day; eight threads agree with the serial answer; the held and passed counts and
  the activity line equal the days the test expects.
- The DLL refuses the feature (`modified_code`) unless the planner and the getter hold their reviewed bytes and the
  minister's call instruction still calls the planner.

## What is next

- **The bench**: a development build with and without `ai_decisions_weekly`, the AI's economy, pops and wars checked.
- **The other askers**, each under 6 ms a day on this save: the weighted modifier blocks (spread over many callers),
  the pop-group update's rules (daily for every pop group, for the player too), the opinion sums. None has an exact
  cache; each is an AI cadence or an offload question, not a script cache.
- **The plan's order**: on this save the micro update (55%) dwarfs script (10%).
