# What still costs the most in the modded build (B-35)

B-35 (Balthazar), 2026-11-27. Build `4_6_0_6b23d65a`. Input: the owner's sitting of 2026-11-27
(`research/private/4_6_0_6b23d65a/owner_sitting_2026-11-27_0435/`), the same 2271 save in both steps:

- step B: `build-merged\` `45370ad4…cfdf66` with the release defaults;
- step A: vanilla.

Each step is a 120 s `smt_sample.exe` capture at the fastest speed. The full comparison is
`research/private/4_6_0_6b23d65a/owner_sitting_2026-11-27_0435/hotspots_B_vs_A.json`, written by `tools/hotspot_compare.py`.

## Result

- **The main thread is fully busy in both runs.** Its cycles over the window are the same (410 and 408 billion), so the
  speed-up is cycles per game day. Those fell from 528 million (vanilla) to 367 million (modded), the 1.45× the sitting
  measured.
- **About half of what is left is the GUI.** The frame's GUI pass and draw cost 190 million cycles per game day (52 %
  of the modded main thread). The simulation tick costs 150 million (41 %). `render_cap` caps only the frames drawn
  inside a tick; the main loop's own frame is not capped.
- **Built: `frame_day_batch`** (second word, bit 24, on by default). At the fastest speed a frame runs its ticks up to
  the next day boundary before its one GUI pass, so a day reaches the GUI once instead of twice. See *The fix* below.
- **The simulation has no single large piece left.** The biggest is the fleet movement pass (6 % of the main thread),
  ranked below for the next item.

## How it was measured

`profile_report.py` on the two captures attributes 99 % of the main thread to "unattributed", because the manifest
names none of the frame's or the tick's routines. `tools/hotspot_compare.py` uses the same address resolver and adds
three things:

- the main thread's cycles per game day: the capture's cycles over the game days in the window (120 s over the step's
  mean seconds per day);
- each function's inclusive and exclusive cycles per game day, modded against vanilla;
- for chosen functions, the cycles under each of their call sites (the return address in their innermost frame).

The per-day scale assumes the window ran at the step's measured mean speed. The game kept running at the fastest speed
until the sampler ended (the kit's "Keep the game running" step), so the window is steady play. The modded window covers
1,117 game days, the vanilla window 773.

## The frame

The main loop (`0x1bfee50`) calls the framework frame (`0x1bfe850`), which calls the in-game idler's frame `0x3ce320`
(vtable `0x2588648`, slot `+0x58`). In order, the idler frame:

1. runs the queued tick commands: the tick runner `0x1dc7a0`, its only caller being this frame at `0x3ce360`;
2. calls the idler's slot `+0x118` (`0xa31f10`);
3. runs the GUI pass: `0x1dbecc0`, the per-frame slot `+0x110` (`0xa321e0`), and `0x1bffe20`. CheckTick (`0xa3e2d0`)
   runs inside `0xa321e0` at `0xa326b2` and queues the next frame's ticks;
4. draws: slot `+0xa8` (`0x3cf590`, which reaches D3D11 through `0xa34a60`).

Cycles per game day under each call of the idler frame (millions):

| Call | What | Modded | Vanilla |
| --- | --- | ---: | ---: |
| `0x3ce360` → `0x1dc7a0` | the tick | 148.5 | 240.7 |
| `0x3ced5f` → slot `+0x110` `0xa321e0` | the in-game idler's per-frame update (CheckTick, 81 windows, map objects) | 77.8 | 99.1 |
| `0x3ce9c0` → `0x1dbecc0` | GUI update | 50.5 | 56.3 |
| `0x3ceeed` → `0x1bffe20` | GUI update (scripted text through `0x1cf2880`) | 36.2 | 42.0 |
| `0x3cf4a5` → slot `+0xa8` | the draw | 21.7 | 49.6 |

The vanilla tick row is lower than the tick's own total (305), because vanilla draws many frames from inside its ticks
and those frames run the idler frame again. `render_cap` removed most of them (`RenderFrame` `0x2e6fb0`: 77.7 million
cycles per day in vanilla, 9.2 modded).

With `tick_batch`, a day takes two frames, so the GUI pass and the draw ran twice a day.

## The fix: `frame_day_batch`

At the fastest speed, in single player, the hook on the tick runner runs, after the frame's first batch, what the next
frame would run first, in the same order: slot `+0x118`, CheckTick with no frame time, then the tick runner. CheckTick
goes through `tick_batch` when that is on. The hook repeats this until one of these:

- the day boundary: a frame runs at most one day's 10 ticks, the most the engine's own CheckTick queues in one frame,
  and every day still reaches the GUI;
- 100 ms since the frame's first batch began: a slow day keeps the GUI at its pace;
- a round with no progress: paused, a stopped queue, or nothing queued;
- another game state.

Only the GUI passes between the batches of one day are left out. Commands the AI posts on its tick still run before the
next batch, because CheckTick queues the next batch after them, as it does between two frames. The player's commands
are posted by the GUI pass and run at the start of the next frame, as before.

It acts only on the in-game idler: the global `0x3341140` (stored by the idler's activation slot `+0x90`), its vtable, and
its session (`+0x140`). Another idler class shares the frame routine (vtable `0x2582810`, per-frame slot `0x9ca4c0`); the
hook passes it through. The sitting's samples show that single player runs `0xa321e0`, the slot of vtable `0x2588648`.

**Expected gain.** The GUI pass and the draw run once a day instead of twice. If each pass costs the same, that
removes about 95 million of the 367 million cycles per game day, about 1.35× on this save. The pass may cost more after
a whole day than after half of one; vanilla's five frames a day cost 247 million against `tick_batch`'s two at 190, so
a pass does not cost the same at every rate. The gain is therefore expected between 1.1× and 1.35× on this save, and
less on a large late-game save, where the tick is the larger share. The Star's next B and A runs measure it.

**What the player sees.** At the fastest speed the screen updates once a game day, which is more than 9 times a second
on this save. When a day takes longer than 100 ms, the budget keeps two updates a day, as without the feature. Other speeds and the paused game are unchanged.

**Evidence.**

- `tools/frame_day_batch.py` proves every address and field from the instructions:
  - the tick runner's one call site and its session load;
  - slot `+0x118` called right after it;
  - CheckTick called once from the per-frame slot;
  - the idler global stored by the activation slot;
  - the day counter: CheckTick's day * 10 + tick, and HandleTurnTick's store at the day tick.
- `tests/frame_day_batch_test.cpp` runs the engine's own CheckTick, from the `tick_batch` fixture, behind `tick_batch`'s
  production hook, driving the production hook on a stand-in tick runner with a command queue. It checks:
  - 30 days take 30 frames, against 60 with `tick_batch` alone and 150 without either;
  - at most 10 ticks run between two GUI passes, and every GUI pass sees a day boundary;
  - every run is followed by slot `+0x118` and CheckTick before the next run, and never inside a run;
  - AI commands run before the next tick;
  - the budget stops the rounds;
  - nine cases add no round: slower speeds, multiplayer, `g_nTicksPerTurn` above 1, a stopped queue, another idler
    class, another session, no in-game idler, no game state, and another game state;
  - a nested call only runs;
  - the start-up check refuses data memory, each changed routine, each wrong vtable slot and 8 unusable layouts.
- 15 of 15 source mutations of `src/frame_day_batch.cpp` were caught, each by its own check.

## What is left, ranked

By modded main-thread cycles per game day (millions) and the share of the modded main thread.

| # | Piece | Modded | Vanilla | Share | Covered by | Next step |
| --- | --- | ---: | ---: | ---: | --- | --- |
| 1 | The GUI pass and draw (above) | 190 | 247 | 52 % | `frame_day_batch` (once a day), `render_cap`, the GUI caches | Measure in the next sitting |
| 2 | Micro update `0x2ee400` (each tick) | 67.9 | 140.5 | 18 % | `fleet_parallel_grain`, `combat_no_copy`, `combat_skip_empty` | Its largest piece is #4 |
| 3 | `CGameState::DailyUpdate` `0x2f8660` | 61.5 | 119.0 | 17 % | the weekly AI, caches and cadences | Spread over more than 20 call sites of 1 to 5 each: no single target |
| 4 | Fleet movement `0xf4cec0` (in the micro update, `0x2eed6d`) | 23.1 | 31.5 | 6.3 % | `path_day_cache`, `path_keep_days` | Recover it; it reaches `fleet_movement.cpp`'s MIA handling `0xf4f4a0` and scripted checks (`0x1cf2880`). Candidate: skip or batch fleets with no move this tick |
| 5 | AI dispatch `0xc91d10` (main thread's share of `AI_PARALLEL`) | 16.9 | 29.4 | 4.6 % | weekly AI, the AI caches | Already parallel. At `0xc93ad7` the AI weight cache's path (in `ai_weight_cache.cpp`) costs 10.5 against the engine routine's 10.7: no gain at that site on this save (Caspar's feature) |
| 6 | `0xeaaa60` (in the micro update, `0x2eed72`) | 10.6 | 14.2 | 2.9 % | none | Recover: it reads the game state through the access guard |
| 7 | `CGameState::MonthlyUpdate` `0x2fcfc0` | 7.8 | 13.8 | 2.1 % | the monthly ports | Small on this save |

## Not done

- Nothing ran in the game. The gain of `frame_day_batch` is an estimate until the Star's next B and A runs.
- Rows 4 and 6 are not recovered. Row 4 is the next item to consider.
- The saves in the sitting are small. On a large late-game save the tick's share is larger, and this ranking should be
  re-run there with `tools/hotspot_compare.py`.
