# Prior art: stellaris-perf

Survey of **stellaris-perf** by Yidhar (MIT licence, <https://github.com/Yidhar/stellaris-perf>), read at commit
`a374d19` for Stellaris 4.5.4 (measurements on 4.5.2). Backlog task P1. Under line P every solution is adopted by default,
re-implemented in this project's framework (recovered on 4.6.0, its own feature bit, our tests), and credited.

## How they work, and how we differ

They ship a launcher plugin: one DLL with MinHook hooks and a few code patches, each behind an `.ini` key that can change
while the game runs. Addresses come from an SDK generated from the executable by their dumper (`sdk::fn`, `sdk::site`,
`sdk::rt` and `sdk::vt`), not from hand-picked constants. Their verify modes (`=2`) run the engine's own answer next to
the cached one and count disagreements in a live game.

Our framework differs in three ways that shape each port:

- **Exact builds.** A port is a reviewed manifest entry for one executable hash. Their structural rules become our
  discovery tools, which a tester copies into the manifest.
- **Standalone proof.** No automated test runs the game, so each port is proven on code extracted from the executable. Where we
  can, the test runs the engine's own instructions before and after.
- **Fixed at start-up.** Our features are chosen when the DLL starts. Nothing toggles while the game runs, so the
  between-ticks write discipline they need for toggling is replaced by writing once with every other thread suspended.

## Every optimization, mapped

Their numbers are from their `README.md` and `bench/RESULTS.md`. "Port" is this project's task or feature bit. Port
order ranks by measured gain, then by how directly it serves the fleet lag report.

### Fleet, combat and GUI (the earlier share)

| Theirs | What it does | Their measurement | Port | Order |
|---|---|---|---|---|
| `fleet_parallel_grain1` | Chunk the ship micro update's parallel-for one fleet at a time instead of `fleets / tasks / 3` | Part of the all-on set: −23 % wall time in a 16k-ship battle, −6.2 % late game | **Bit 4096 `fleet_parallel_grain`**, built | 1 |
| `combat_no_copy` | Pass the combat table's own `SCombatParticipants` instead of a deep copy per ship | Works in the arena; gain overlaps `alloc_cache` | **Bit 8192 `combat_no_copy`**, built | 2 |
| `tick_render_fps`, `render_cap_between_ticks` | Cap `RenderFrame` at 10 fps inside ticks, and between ticks while the simulation runs | −4.4 % (inside ticks), then −9.9 % more (between ticks), late game | **Bit 16384 `render_cap`**, built | 3 |
| `ui_power_cache`, `fleet_manager_cache` | Cache `CFleet::CalcMilitaryPower` inside per-frame GUI updates (≤1 s, never across a game day, keyed by fleet, ship array and count) | Fleet window entry 0.95 → 0.34 ms per GUI update with a 139-ship fleet selected | **Bit 8388608 `fleet_power_cache`**, built (below) | 4 |
| `fleet_upgrade_cache` | Keep the upgrade button's affordability check (≤1 s, no input, same day) | Largest item of the fleet window's update | **Bit 16777216 `fleet_upgrade_cache`**, built (below) | 5 |
| `tooltip_cache` | Keep a tooltip's content while nothing that could change it happened (≤250 ms) | Tooltips built 70–90 times less | **Bit 2^26 `tooltip_cache`**, built (below) | 6 |
| `cursor_path_cache` | Keep the cursor's and hover indicator's path check (≤0.5 s, same day) | 0.15–0.25 ms per GUI update, then twice a second | **Bit 2^40 `cursor_path_cache`**, built (below) | 7 |
| `fleet_manager_reinforce_ms` | Run the fleet manager's reinforcement pass at most once a second | Display only; window open only | New port **P2-reinforce** | 8 |

**The report "100 ships lag even when stationary".** Their GUI measurements answer what the static reading in
`research/Fleet Performance.md` could not. With a large fleet selected, the fleet window recomputes every ship's full
stats every frame, only to print the fleet's power. It also prices the fleet's upgrade, component by component, for the
upgrade button. The outliner recomputes every fleet's power ten times a second. None of this depends on whether the
fleets move. The power, upgrade and tooltip caches are therefore the strongest lead for that complaint, and they sit at
the top of the GUI port order after the render cap.

### Other lines (port order for the other workers)

| Theirs | What it does | Their measurement | Our task | Order |
|---|---|---|---|---|
| `save_fast_writer` | Save text written without per-token temporaries | Save phase 677 → 375 ms per autosave | New port (C10's line) | 1 |
| `modifier_cascade_gate` | Invalidate a country's or the relay network's children only when its rebuilt modifier changed | Daily flush 10,100 → 3,500 rebuilds; normal day −7 ms | C4 | 2 |
| `alloc_cache` | Per-thread recycler for blocks of 128 KB and more | Arena −7 to −8 % wall, −16 to −27 % CPU | C11 | 3 |
| `pop_jobs_single_pass` | Skip the second, identical monthly `UpdatePopJobs` pass | Month start 346 → 310 ms | C3 / new port | 4 |
| `save_fast_format` | Plain integer formatting for the save's `printf` formats (verified byte-identical at load) | Save phase 617 → 572 ms | C10 | 5 |
| `colony_monthly_batch` (2) | Forced colony refreshes once per colony pass, node frozen during the pass | Month start 370 → 345 / 397 → 349 ms | **Bit 2^33 `colony_monthly_batch`**, built ([Colony Monthly Batch](Colony%20Monthly%20Batch.md)) | 6 |
| `pop_faction_batch` (2) | Faction support and approval once per monthly window | Month start 345 → 335 ms | not applicable on 4.6.0: the engine already refreshes factions once a day in parallel ([Pop Faction Batch](Pop%20Faction%20Batch.md)) | 7 |
| `pop_jobs_node_batch` (2) | Skip two forced node refreshes per new pop group | First pop-job pass 49.8 → 41.4 ms | **Bit 2^35 `pop_jobs_node_batch`**, built ([Pop Jobs Node Batch](Pop%20Jobs%20Node%20Batch.md)) | 8 |
| `flag_simd` | SSE2 scan for `has_*_flag` | Part of the all-on set | **Bit 2^36 `flag_simd`**, built ([Flag Scan](Flag%20Scan.md)) | 9 |
| `flag_expiry_skip` | Skip the daily expiry of flag containers without timers | Part of the all-on set | **Bit 2^37 `flag_expiry_skip`**, built ([Flag Scan](Flag%20Scan.md)) | 10 |
| `ai_weight_cache` | Memoise scripted weights per (weight, scope) within one AI phase | AI phase 15.5 → 15.4 ms | **Bit 2^38 `ai_weight_cache`**, built ([AI Weight Cache](AI%20Weight%20Cache.md)) | 11 |
| `ai_nested_inline` (off) | Nested parallel-fors inside a country's AI update run inline | Within noise | A4 | 12 |
| `ai_parallel_lpt` (off) | Heaviest country first in the AI parallel-for | No gain | A4 | 13 |
| `opinion_cache`, `rule_cache` (off) | Per-day opinion and scripted rule caches (approximations) | Rule cache adaptive per rule | **Bits 2^34 `rule_cache` and 2^39 `opinion_cache`**, built with a shorter life, one country AI update, so that no answer is stale ([Rule and Opinion Caches](Rule%20and%20Opinion%20Caches.md)) | 14 |
| `modifier_flush` (off, experimental) | Serial flush of small dirty sets | Not recommended by them | C4 (measure only) | 15 |
| `pop_jobs_flush_first` (off) | Flush before the pop-job pass, or skip its colony loop | Neither pays | not ported (measured as no gain or a loss) | — |
| `frame_smoothing` | Sets the engine's own `g_bFrameSmoothing` | Setting, not an optimization | not ported (a player setting) | — |
| Outliner every 500 ms | Interval change on `CCountryTabbedOutliner::Update` | −0.1 %, not shipped by them | C9 (cheap to stack) | — |
| `profile`, `phase_profile`, `rule_profile`, `scope_profile` | Diagnostics | — | C1's kit; feature 16 and 2048 | — |

Under line P, "not ported" applies only where they measured no gain or a loss.

## The three ports built

### Bit 4096 `fleet_parallel_grain`

`UpdateShipParallel` (`0x2ee100` on 4.6.0, found by its own log string *"UpdateShipParallel, created %d random
values"*) runs the ship micro update as a parallel-for over fleets. It computes the claim size as
`max(1, count / tasks / 3)`: `mov eax, 1 ; cmp edx, eax ; cmovg eax, edx` at `0x2ee32a`. Five NOPs over `cmp ; cmovg`
leave it at 1. A few very large fleets then no longer share one chunk while the other threads idle.

Why the result cannot change: the routine draws one random value per item before the parallel-for, so an item's value
does not depend on the thread that runs it. The engine already varies the partition with the machine's thread count.

### Bit 8192 `combat_no_copy`

The ship range body (`0x2edab0`, the callable of `CShipUpdateParallelFunc`) looks up the ship's fleet in the combat
participants table. For a fleet with an entry, it copies the entry's `SCombatParticipants` (seven arrays) onto the
stack, passes the copy to `CShip::MicroUpdateParallel` (`0xdb38f0`) by const reference, and destroys it. The patch at
`0x2edbe8` is `lea r8, [rbx+10h] ; xor ebx, ebx ; jmp 0x2ede05`. The callee gets the table's own object, and the
destructor flag (bit 0 of `r14d`) stays clear.

Their pattern matches 4.6.0 exactly once. Tail and join are checked as they check them.

### The framework they share

A reviewed **code patch** is a manifest entry (`code_patches`): the whole routine that holds the site (address, size,
SHA-256 and external references), the site, and the original and patched bytes. Pieces:

- `tools/code_patches.py` finds both sites by the structural rules above and writes the private fixture.
- The generator validates each entry. The site must lie inside its routine, the two images must have equal length
  and differ, there must be no overlap, and every qualified patch feature needs at least one patch.
- `src/code_patch.*` writes a patch only when the routine holds its reviewed bytes. All other threads are suspended
  while it writes, and it refuses while any of them is stopped inside the patched bytes.

`tests/code_patch_test.cpp` runs the engine's own instructions on both sides of each patch. The extracted routines
run outside the game through `tests/relocated_routine.hpp`, which points each external call at a stub and each global
at a stand-in.

### Bit 16384 `render_cap`

Their two settings (`tick_render_fps=10`, `render_cap_between_ticks=1`) become one rule. While the simulation runs,
`RenderFrame` draws at most 10 frames a second. "Running" means a micro update started in the last 250 ms. Paused,
in a menu or while loading, every frame is drawn.

| What | Where on 4.6.0 | How it was found |
| --- | --- | --- |
| `RenderFrame` | `0x2e6fb0` | Their rule: the one function called by all 35 inlined render-if-due sites (the `+0x5d0` gate) |
| The micro update | `0x2ee400` | The only routine that calls `UpdateShipParallel` |

Both hooks are safe for the same reason. `RenderFrame` reads no argument as data and returns nothing its callers use.
The micro-update hook only stamps the time and calls through.

`tests/render_cap_test.cpp` runs the engine's own `RenderFrame`, relocated, behind the production detour on a fake
clock:

| Phase | Frames drawn |
| --- | --- |
| Paused | 50 of 50 |
| Running | 20 of 400 asked over 2 s |
| Within 250 ms of the last tick | at most 3 |
| After that window | every frame |

Each drawn frame sets and restores `RenderFrame`'s own `+0x5d0` byte. The micro update's entry is hooked and restored
byte for byte. Five mutations were caught.

## The GUI caches

Their GUI caches recognise the GUI by context: a thread-local depth set by hooks on the per-frame GUI update and the
fleet windows' update functions. 4.6.0 names none of those, so our ports recognise the GUI by the **call site**
instead. Each port hooks the engine function and answers from its cache only the calls that return into reviewed GUI
call sites (each a call inside a routine whose bytes are checked at start-up), on the one thread that runs the GUI.
Every other caller, the AI and the simulation included, gets the engine's computation. The shared pieces (site
matching, the GUI thread, key and mouse input) are `src/gui_cache.*`.

### Bit 8388608 `fleet_power_cache` (their `ui_power_cache` and `fleet_manager_cache`)

`CFleet::CalcMilitaryPower` is `0xd947d0` (244 bytes): `(fleet, out, type, cached) -> out`. It sums the per-ship power
`0xdd0890` over the fleet's ship array (`+0x320`, count `+0x32c`). It was found from the script trigger:
`"Invalid scope for fleet power trigger in %s"` marks the trigger's value getter, which calls it for a fleet scope
with the cached flag set.

It has 43 call sites. The manifest lists 19 in GUI routines, each with its evidence: the fleet tooltip and its wrapper,
the federation fleet entry, the fleet window, the fleet manager's fleet rows and templates, the outliner's fleet rows,
the military power widget, and the eight calls of the hover tooltip's fleet lists. Three more call sites sit in
routines that name no GUI string, so they are not listed. The AI and simulation callers are not listed either.

A kept answer is reused for the same fleet, type and flag, ship array and ship count, on the same game day, for less
than a second. `tools/fleet_power_cache.py` writes the discovery report and the fixture.

The AI's and the simulation's calls are not cached, and there is nothing to gain there.
- **They are cheap.** Every one of them passes the cached flag (1). Each ship's power is then the value the ship keeps
  (`ship+0x1018` on 4.6.1), and CalcMilitaryPower is a walk over the ship array.
- **Measured.** In the late-game capture `split_p` (4.6.1, 2260 to 2265 at the fastest speed, 300 s, 20 ms samples),
  CalcMilitaryPower and the per-ship routine were on the stack in 24 of 137,751 samples: 0.08 to 0.13% of each of the
  busiest threads, about 0.26 ms per game day.
- **It could not be exact.** An exact answer would have to read every ship's kept value, which is the routine's whole
  cost.

The feature's activity line counts only the GUI sites' calls (kept, computed, and GUI calls it could not take).

`tests/fleet_power_cache_test.cpp` runs the engine's own routine behind the production detour. 40,000 differential GUI
calls over 300 fleets were all equal to the engine's answer, and about three in four were kept. 14 source mutations and
8 fingerprint and layout mutations were caught.

### Bit 16777216 `fleet_upgrade_cache` (their `fleet_upgrade_cache`)

`NFleetUtil::CanAffordUpgrade` is `0xf92820`: `(fleet, reason) -> bool`. It is the only routine that names both
`FLEET_UPGRADE_CANT_AFFORD_NOW_TOOLTIP` and `_EVER_TOOLTIP`. It has two callers:

- the upgrade button's validity check, `0x16cc911` (it names `SHIPS_NOT_UPGRADABLE`), which is cached;
- the upgrade command's own check, `0xb4e53c`, which never is.

The engine writes the reason by appending to the CString with `0x1ce2220`; the text is an MSVC string at `+0x10`. A
cached answer is used only when the reason arrives empty. It is written back with that same append, so the result is
byte for byte what the engine would have written.

A kept answer is reused for the same fleet, ship array and count, on the same game day, while no key or mouse button
has changed since it was computed, for less than a second. An answer computed within 100 ms of an input is not kept.

### Bit 33554432 `fleet_reinforce_throttle` (their `fleet_manager_reinforce_ms`)

`CFleetManagerView::Update` is `0x125b660` on 4.6.0, the routine that names `FLEET_MANAGER_NEW_TEMPLATE` and
`NAVY_LIMIT_VALUE`. The pattern is theirs:

- It stores its expensive-frame flag at view `+0x32f0` from a clock test that is true one frame in eight (`0x125b814`).
- It calls the template grid update `0x15f85d0` with the grid controller at view `+0x690` (`0x125b837`).
- It reads the flag twice: the reinforcement pass `0xf6ea30` with its text `0x125d640`, and the navy usage text.
- It clears the flag at the end (`0x125c375`).

The hook is on the grid update, from that one call site only. It clears a set flag when the last pass was let through
less than a second ago. `tools/fleet_reinforce_throttle.py` checks each of these instructions.

## The GUI caches

### Bit 2^26 `tooltip_cache` (their `tooltip_cache`)

`CTooltipManager::Update` is `0x11432b0` on 4.6.0: the one routine that reads the globals of all three defines
`TOOLTIP_TIME`, `TOOLTIP_DELAYED_TIME` and `TOOLTIP_TIMER_LOCK_TIME`. Each frame it resets the static tooltip
`0x2a997c0` with `0x2d9590` and asks for its content again:

| What | Where on 4.6.0 |
| --- | --- |
| The tooltip | four CStrings 0x30 apart (the MSVC string at +0x10), then 16 bytes of state at +0xc0 |
| The hovered object's handler getter | `call [rax+0x230]` at `0x1143536`; the handler's GetToolTip is `call [rax]` at `0x114356f` |
| The idler's BuildToolTip | `call [rax+0x100]` at `0x11435a6`, on the idler global `0x3341138` |
| The mouse, as Update reads it | idler +0xf8, `call [rax+0xc8]` at `0x1143353` |
| The CString assign | `0x173dd0`, the one Update itself uses |

Their design is kept: the getter's site hands out a stand-in handler whose slot 0 is the cache, the idler's site
reaches the cache directly, and each site keeps what its provider wrote, keyed on the provider, its virtual, the object
and its class, the tooltip's text lengths before the call, the game day, the input epoch and the mouse. Nothing is kept
within 100 ms of an input, and nothing lives past 250 ms.

The redirect differs. They hook each call instruction with a jump to a `push ; jmp` thunk, so the provider returns to
an address no call pushed. Here each six-byte call becomes `call rel32 ; nop` to a relay near the image
(`src/call_redirect.*`): the engine still makes a real call, its return address stays inside Update, and its unwind
data and any hardware shadow stack stay right. The sites are written with the code-patch rules (every other thread
suspended, none inside a site, all or nothing).

`tools/tooltip_cache.py` finds every value above by rule. `tests/tooltip_cache_test.cpp` runs the engine's own assign
and reset, relocated, behind the production redirects of a driver that holds Update's two call instructions, and
compares 6,000 random frames with the unredirected driver.

### Bit 2^40 `cursor_path_cache` (their `cursor_path_cache`)

`CFleetMovementManager::CalcCanMoveTo` is `0xf53010` on 4.6.0, `(manager, target, AI cache, reason) -> bool`. Of the
three routines that name `FLEET_NO_PATH_SYSTEM_LOCKED`, it is the one called with the fleet's movement manager
(`lea rcx, [fleet+0x510]`), at 37 sites. Two are GUI sites, both with no AI cache and no reason:

| Site | Routine | Evidence |
| --- | --- | --- |
| `0xa31203` | the in-game idler's cursor update `0xa30f50` | called from the idler update `0xa321e0`, which also calls `CheckTick`; walks the selection (+0xb10, count +0xb1c) and reads the mouse |
| `0x178d193` | the map icon's hover indicator `0x178cb30` | its only caller `0x178dc40` is the galactic object map icon's hover text; walks the in-game idler `0x3341140`'s selection |

The 4.5 addresses of their SDK sit at the same places relative to their neighbours: the cursor site 0xfdd bytes before
the idler update, the hover site in the map icon code. A kept answer is reused for the same movement manager and
target, on the same game day, for less than 500 ms. `tools/cursor_path_cache.py` finds the routine and both sites by
rule.

### Not reached

- The outliner every 500 ms. `CCountryTabbedOutliner::Update` is not located on 4.6.0. The class has no RTTI. Its rows
  (`0x160e300`, `0x1612690`, `0x1617bf0`, the fleet power cache's outliner sites) are reached only through widget
  vtables, and the engine reads its clock through `QueryPerformanceCounter` at 101 places, so the timer cannot be found
  from its import. The define `OUTLINER_UPDATE_EVERY_N_FRAMES` (`0x33412cc`) is still read by no instruction. They
  measured −0.1 % and did not ship it.

### Outliner, tried from the widget side

Still not located. What was tried, so the next attempt starts further on:

- **The GUI type strings.** The outliner's rows are named in `.rdata` (181 strings, from
  `outliner_member_fleet_entry_window` `0x26385a0` to `outliner_title_entry_window` `0x26384e0` and the `OUTLINER_*` keys).
- **The window.** `outliner_title_entry_window` is used only by `0x1623a40` (2,284 bytes, six uses), which builds the
  group title rows. Its one caller, `0x13f8a20` (766 bytes), reads `outliner_min_size` and `outliner_window_margin`,
  calls `0x1623a40` for 27 groups, and is the only pointer at `0x26105b8`. It is the outliner window's set-up.
- **Its vtable.** There is no RTTI, and `.rdata` holds vtables back to back. Lined up against the fleet manager view's
  vtable (start `0x25f3178`, its `Update` `0x125b660` in slot 55), the best match is a vtable at `0x2610410`, with
  12 shared base slots. Set-up is in slot 53, as the fleet view's set-up is.
- **Slot 55 is not the outliner's update.** It is a five-byte thunk (`0x13f8d20`: `xor edx, edx ; jmp [vtable+0xe0]`)
  to a 50-byte base routine (`0x1df1c90`) that forwards to the window's child. `0x13f8d30` (1,634 bytes, next to the
  set-up) makes about 40 virtual calls; it looks like layout, not a timed refresh.
- **The fleet rows.** `OUTLINER_FLEET_STATUS` is read by `0x160f140`, `0x1610bc0` and `0x1613110`, each held in a vtable
  of the row widgets (`.rdata` `0x2639a00`, `0x263bec0`, `0x263c288`, `0x263c758`). Lined up the same way, none of
  those vtables shares more than four slots with the fleet view, so the row's update slot cannot be read off them.

Checked the window's own vtable routines and their direct callees for a clock read and found none, and it found a
per-frame fleet path search behind the cursor's ETA text instead. Both are in `research/Fleet Performance.md` (C9 GUI
targets).

Next step: find which of the row routines the frame loop reaches, by walking from the GUI's per-frame update
(`CTooltipManager::Update`'s caller) down to the outliner window's child. Then throttle that call at its site,
as `fleet_reinforce_throttle` does.
