# Main-thread offload, second half: the GUI, the map, the outliner, tooltips and UI path requests (A8)

B-33 (Balthazar), 2026-11-27. Build `4_6_0_6b23d65a`. Static analysis only: Stellaris was not launched or injected
into. Addresses are RVAs of that executable. Melchior's M-64 took the other half (AI evaluations, messages, the save) in
[Main Thread Offload](Main%20Thread%20Offload.md).

## Result

- **Where the GUI runs.** All GUI work runs on the main thread, the same thread as the simulation. Nothing of it runs
  beside a tick, so moving it to a worker while the tick goes on would read game state the tick is writing (the race
  B-31 measured in [Work Ahead](Work%20Ahead.md), test 1). Offloading GUI work can only mean a fork-join inside the
  frame, which the engine already does for its heaviest map work, or less work on the main thread.
- **Built: second word, bit 23, `route_line_throttle`.** On every drawn frame, the map's route renderer recomputed a
  full galaxy path search on the main thread for each of the player's selected fleets, only to draw its route line.
  That route is now kept for 250 ms and drawn again (see *The route lines*).
- **Everything else on the list is already off the main thread, already throttled or cached, or has to stay.** The
  ranking below says which, and why.

## Where the GUI runs

- **The frame.** The in-game idler's base frame routine `0x3ce320` (it also writes screenshots) calls the idler's
  per-frame virtuals, among them slot `+0x110` (`0xa321e0` in the in-game idler's vtable `0x2588648`) and slot `+0x130`
  (`0xa34a60`, where the cursor ETA is drawn; [Fleet Performance](Fleet%20Performance.md), C9).
- **RenderFrame.** `RenderFrame` `0x2e6fb0` hands the frame to the framework's frame routine `0x1bfe850` and flushes
  through two virtuals. The tick calls it from 35 inlined render-if-due sites ([Prior Art -
  stellaris-perf](Prior%20Art%20-%20stellaris-perf.md)). So the GUI runs inside ticks, between their steps, and between
  ticks.
- **`render_cap` (2^14).** It lets 10 frames a second through while the game runs, so per-frame GUI work costs the
  simulation at most ten times a second. Paused, frames run at the display rate, but then nothing waits on them.
- **What can go to workers.** Inside a frame, the main thread can hand independent pieces to the workers and wait (a
  fork-join), as the engine does for the galaxy map's system entries. Outside a frame, nothing: the simulation owns the
  state.

## The ranking

By the main-thread time each piece costs while the game runs. None is measured in the game yet; the C1 capture from
the one test sitting ranks them for real.

| # | Piece | On the main thread today? | Needs the main thread? | Decision |
| --- | --- | --- | --- | --- |
| 1 | **Route lines** of the player's selected fleets (`0x14ecfb0` → `0x14eeff0`, path requests at `0x14efbe3` and `0x14eec77`) | Yes: at least one full galaxy search per selected fleet per drawn frame | Reading the galaxy, yes (it is live state); recomputing it every frame, no: the line is display | **Built:** `route_line_throttle`, 250 ms per route |
| 2 | Galaxy map system entries: prepare and update | No. Two parallel-fors on the workers (B-30) | No | Already off; off-screen entries skipped by `galaxy_offscreen_skip` (second word, bit 21) |
| 3 | The cursor ETA (`0xa284f0`): the selected fleet's path to the hovered system, every frame | Yes, once per drawn frame | Same as #1 | Already throttled: `cursor_eta_throttle` (2^45), 250 ms |
| 4 | Tooltips: the tooltip manager rebuilds the hovered text | Yes, per drawn frame while hovering | The text builders call script and localisation on game objects | Already cached: `tooltip_cache` (2^26) |
| 5 | Views that refresh by the clock: fleet manager, planet view, list rows and others (six routines, B-30) | Yes, about once a second while running | Yes: they write widget state | Already self-throttled by the engine; a throttle gains nothing (B-30) |
| 6 | The outliner's layout (`0x13f8d30`, B-27) | Yes, light | Yes: it lays out widgets | Not built: upstream measured −0.1 % for an interval change |
| 7 | The empire window and budget tab (B-31) | Yes, light | Yes | Nothing heavy per frame |
| 8 | The empire view's sector list (`0x14ac270`) | Yes, when it runs | Yes | Rebuilds every entry; whether it runs every frame is for the C1 capture to say (B-31) |
| 9 | Path requests from the fleet views for **AI** fleets (the same two sites as #1) | Yes | Same as #1 | Already served by the day cache (2^44) and `path_keep_days` (second word, bit 22) |
| 10 | Message and notification display | Yes: widgets of the message windows | Yes | Stays. Building messages is M-64's half: only the player's are posted |
| 11 | The draw: the framework frame `0x1bfe850` and the flush (`RenderFrame`'s virtual `+0x38` of `+0x60`) | Yes | Yes: the device context is used from one thread | Stays; `render_cap` already draws fewer frames |

## The route lines

**What runs.**
- Every drawn frame, the idler's slot `+0x110` (`0xa321e0`) updates the map's scene objects (`0x1077050`).
- One of those objects, at `+0xc0`, is the route renderer (`0x14f0250`). It first calls `0x14ecfb0`.
- `0x14ecfb0` walks the in-game idler's selection (`[0x3341140]`, list `+0xb10`, count `+0xb1c`, 16-byte entries of
  type 1 for a fleet). For each selected fleet that the player owns (the fleet's owner `+0x448` against the player's
  country), it calls `0x14eeff0`.
- `0x14eeff0` builds the fleet's route from its orders. It asks the general path request `0xf49110` at `0x14efbe3`,
  and through `0x14eebf0` at `0x14eec77`.
- These are two of B-29's eleven fleet sites. The day cache serves them only for AI fleets, so for the player's own
  selected fleets each drawn frame computed every route again.

**The cost.** One full galaxy search (the search `0xb6af10`: A*, the cost and passability tables, live hostile-fleet
scans) at least once per selected fleet, ten times a second while the game runs (the two sites may both run for one
fleet). It grows with the selection and with the length of the routes.

**The feature.**
- The detour B-29 put on the request serves this bit too, told apart by return address. At a route site, on the GUI
  thread, for a fleet a human plays (the context builder's owner, as the day cache decides it), the route is kept per
  (fleet, its id, the goal position, the fourth argument and its validity, the mode) for at most 250 ms. Within that
  time it is written back with the engine's own append.
- Another goal, another fleet, another mode or another fourth argument computes at once.
- A call off the GUI thread, or for an AI fleet, goes on as before (the day cache, or the engine).
- The fleet's own position is not in the key, so a line can lag the fleet by up to 250 ms as it moves. That is the same
  rule as the cursor ETA, and the owner's C9 rule accepts display lag ("ghosting is acceptable").
- The test for a human is made before the GUI-thread test, so an AI fleet's call never becomes the GUI thread.

**Why not a fork-join instead.** The searches for several selected fleets are independent and read-only, so they could
run on the workers while the main thread waits. The throttle removes most of them outright (at 10 frames a second, two
frames in three). A fork-join would only split what is left, at the cost of a parallel pass per frame. Not built.

**Evidence.**
- `tools/path_cache.py` finds the route sites from the instructions. They are the fleet sites whose routine is called,
  directly or through one routine, by a routine that loads the idler the ETA routine reads its selection from and reads
  that selection's list and count. Exactly two sites match, under the one walk `0x14ecfb0`. The tool checks the
  reviewed manifest.
- `tests/path_cache_test.cpp` runs the engine's request at both route sites from the GUI thread, for the player's fleet:
  - A kept route is drawn again within 250 ms, through a world change and the fleet's own movement.
  - It is computed again at the age, and at once for another goal, fleet, mode or fourth argument.
  - Off the GUI thread it is the engine's path while the GUI thread still draws its kept one.
  - An AI fleet at a route site is served by the day cache, not the throttle; no other fleet site throttles the
    player's fleet; with the bit off nothing is drawn again.
  - 24 cases over the two sites, and 2 layout refusals.
- 6 of 6 source mutations were caught, each by the check written for it: the goal or the mode left out of the key, no
  age limit, an AI fleet throttled, any thread throttled, every fleet site throttled. They ran with B-32's 21 against
  the same final source, all 27 caught.

The DLL with this feature was built and linked by the unmodified `tools\build.ps1` into `build-balthazar\` (`a49d2084…4518d4`).
The recorded full suite could not run at close: another worker's in-flight test stopped the build before the test
binaries (see `SESSION_STATE.md`).

## Not done

- Nothing ran in the game, so no piece is measured. The C1 capture (`smt_sample.exe`) from the one test sitting gives
  the frame's real hotspots. Pieces 6 to 8 wait for it.
- The framework frame `0x1bfe850` and the widget tree under it were not taken apart call by call. They draw and lay out
  widgets, which have to stay on the main thread.
