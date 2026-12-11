# Phase clock

The subsystem clock times the main thread's work per game day, by phase of the engine's tick. It has three parts:
- the span core: the counter, the per-phase accumulators, the waits, the summary line and the daily CSV, and the
  clock's own overhead;
- the phase map: where the spans go (this file's first section, below);
- the profile-only mode, the reader (`tools/bench_report.py`) and the bench integration.

Each part keeps its own section here.

## The phase map: where the spans go

**What it is.** The build adapter's `phase_map` (`PhaseMapLayout`, `src/build_adapter.hpp`), generated from each
manifest's `phase_map` section. `tools/phase_map.py` finds every phase on the executable and checks every byte;
`tests/phase_map_test.cpp` checks the adapter against each build's fixture. Both 4.6.0 and 4.6.1 carry the same 21
phases, in the same order, with 175 call sites each. `SUBSYSTEM_OF` in `tools/phase_map.py` maps each phase to its
subsystem (the reader imports it; the manifests must agree with it).

**One phase** is one engine routine, plus every direct call (`E8 rel32`) of it in the executable:

| Field | Meaning |
|---|---|
| `name` | The phase's path, for example `day/countries` (it runs inside `tick/day`, inside `tick`) |
| `subsystem` | The latency budget's subsystem the phase's own time counts toward |
| `routine` | The phase's routine (RVA, size, SHA-256) |
| `sites` | Every direct call of `routine`: the call's RVA and its caller routine (RVA, size, SHA-256) |
| `entry_owner` | The features that already detour `routine`'s entry (from `tools/hook_overlaps.py`), or empty |
| `calls_per_day` | A late-game order of magnitude, for the clock's overhead budget |

### How the span core uses it

- **Where a span goes.**
  - When `entry_owner` is empty, time the routine at its entry: one detour covers every caller, tail calls included.
  - Otherwise time it at its sites. A site is a 5-byte `call rel32`; redirect it to a relay that starts the span,
    calls the routine and ends the span. That leaves the owner's entry detour alone. The relay must forward the
    caller's registers and stack untouched, and it must keep unwind data, as the existing call redirects do
    (`src/call_redirect.hpp`).
  - `save` has no direct call (it is reached through a pointer). Time it from inside its owner's detour
    (`save_split`, or the watch's `save`), with a span call the core exports.
- **Main thread only.** `parallel_for` and `modifiers/flush` also run on workers. Count only the main thread.
- **Nesting.** Phases nest at run time: a `parallel_for` inside `day/countries`, a `modifiers/flush` inside `tick/day`.
  Keep a per-thread stack, and book each span's time less its children's to its own phase. The `name` path is the
  usual nesting, not a rule.
- **Tail calls.** `tick` is also reached by one tail call. Its entry is free, so an entry span covers it.
- **The frame.** The main thread's time outside `tick` is the frame: the GUI, the draw, the input and the idle loop.
  - The idler frame and its per-frame slot run only a few times a game day at the fastest speed (`tick_batch` counts
    about 7 late in an 800-star game). The draw runs once per drawn frame. All three are spans: `frame/idler`,
    `frame/gui`, `frame/draw`. No phase is named `outside`, `total`, `cpu`, `wait`, `clock`, `day` or `frame`: the
    first six are the clock's own CSV columns (`outside` is the time with no span open).
  - `RenderFrame` itself (4.6.1 `0x2e7760`) must not be spanned. The tick asks it from its render-if-due points
    (inside the daily, monthly and micro updates) about 225,000 times a game day, and `render_cap` turns almost all of
    them away. Its draw, `frame/draw`, runs only when a frame is drawn, inside the tick or inside the frame.
  - The per-frame slot calls `CheckTick`, so ticks can run inside `frame/gui`; the per-thread stack books them to
    `tick`.
  - What is left outside every span is the game loop itself.
- **Overhead.** About 7,700 spans a late-game day, from the `calls_per_day` column. At two counter reads each, well
  under 1 ms a day.

### The phases (4.6.1, and 4.6.0)

| Phase | Subsystem | 4.6.1 | 4.6.0 | Sites | Entry hooked by | Calls a day | What it is |
|---|---|---|---|---:|---|---:|---|
| `tick` | other | `0x2ed5d0` | `0x2ecf40` | 1 (+1 tail) | | 10 | `CGameState::HandleTurnTick`, ten sub-ticks a day |
| `tick/micro` | fleets, movement and pathing | `0x2eea90` | `0x2ee400` | 2 | render_cap | 20 | The micro update: movement and combat rounds |
| `tick/ai` | AI planning | `0x300820` | `0x300080` | 1 | | 1 | The AI update: the AI's parallel update, then its queued actions |
| `tick/day` | other | `0x2f8e00` | `0x2f8660` | 1 | | 1 | `CGameState::DailyUpdate`; its own time is the unlisted stretches |
| `day/countries` | countries and diplomacy | `0x7bf460` | `0x7bdd90` | 1 | | 100 | `CCountry::DailyUpdate`, per country |
| `day/country_pulses` | scripts, triggers and events | `0xa77770` | `0xa75e30` | 1 | pulse_spread | 100 | A country's daily pulse work |
| `day/jobs` | pops and jobs | `0xf68640` | `0xf66ae0` | 1 | weekly_jobs | 1 | The daily colony job pass |
| `day/fleets` | fleets, movement and pathing | `0xd77b40` | `0xd76150` | 1 | | 3,000 | The per-fleet daily update (`fleet.cpp`) |
| `day/wars` | countries and diplomacy | `0x9e8340` | `0x9e6a00` | 2 | | 20 | A war's daily update (`war.cpp`) |
| `day/galactic_community` | countries and diplomacy | `0x6cd310` | `0x6cbec0` | 1 | | 1 | The galactic community (`galactic_community.cpp`) |
| `tick/month` | other | `0x2fd760` | `0x2fcfc0` | 1 | | 1 | `CGameState::MonthlyUpdate` |
| `tick/year` | other | `0x2ff0a0` | `0x2fe900` | 1 | | 1 | The yearly update |
| `parallel_for` | worker waits | `0x1d02390` | `0x1cfac90` | 120 | | 200 | The parallel-for run-and-wait: the main thread's share and its wait |
| `modifiers/flush` | modifiers and their cascade | `0x33c5a0` | `0x33be00` | 13 | colony_monthly_batch, task_trace | 1,000 | The modifier flush |
| `script/events` | scripts, triggers and events | `0x9f8f00` | `0x9f75c0` | 13 | script_watch | 2,000 | An event fired from script |
| `fleets/paths` | fleets, movement and pathing | `0xf4ac70` | `0xf49110` | 12 | cursor_eta_throttle, path_day_cache, route_line_throttle | 1,000 | A general path request |
| `textures` | texture loads | `0x1e97530` | `0x1e8fe30` | 1 | asset_read_ahead | 50 | A texture loaded on the main thread |
| `save` | saving | `0x2e1430` | `0x2e0c80` | 0 | country_write_watch, save_split | 1 | The gamestate writer |
| `frame/idler` | GUI and outliner | `0x3ceca0` | `0x3ce320` | 0 | | 10 | The in-game idler's frame (through its vtable) |
| `frame/gui` | GUI and outliner | `0xa33b20` | `0xa321e0` | 0 | | 10 | The per-frame slot: map scene objects, outliner, windows |
| `frame/draw` | drawing | `0x1c05f50` | `0x1bfe850` | 2 (+1 tail) | | 50 | The framework's draw of one frame (the GPU hand-off) |

The subsystems are the latency budget's (`Latency Budget.md`), plus three it implies: `countries and diplomacy`,
`worker waits` and `drawing`.

### How each phase is found

The rules are in `tools/phase_map.py`. Every phase is anchored on a routine some feature's manifest section already
reviews, or found from one by a rule that must match exactly once:
- `tick/ai` is the turn tick's one callee that calls the country AI constructor.
- `day/fleets`, `day/wars` and `day/galactic_community` are the daily update's one callee that loads that engine
  source-file string.
- `parallel_for` is the last call of at least 16 of the daily update's callees (its parallel-for launchers), and of
  more than twice as many as any other routine.
- `frame/draw` is RenderFrame's one direct callee.

On 4.6.0 the rules land on the addresses the earlier static maps named by hand (`Work Ahead.md`,
`Weekly AI.md` and a development note on serial stretches).

### Not split out yet

These stay inside their parent's own time:
- **Inside `tick/day`:** peace offers, armies, ships and the parallel-for launchers' own set-up.
- **Inside `tick/month`:** the market.
- **Inside `frame/gui`:** the map's scene objects (4.6.1 `0x1078c10`), the galaxy map's system entries (prepared and
  updated in two parallel-fors, which `parallel_for` times), the system view's objects, effects and animation, and the
  outliner. Splitting these needs rules that match once on both builds; the bench's low and high graphics runs will
  first show whether `frame/gui` and `frame/draw` grow late in the game.

Each can become a phase when its routine has a rule that matches once on both builds.

### Why `galaxy_offscreen_skip` did no work in the 800-star run

It skipped entries in 1 of 749 windows (3 entries). Its line counted only skips, so it could not say why. The cause is
one of three, and the feature now logs the two counts that tell them apart:
- **The map was not shown.** The prepare runs only for the galaxy map's entries. In system view, or with the map
  hidden, nothing reaches it.
- **The whole map was in view.** In observer mode with the galaxy zoomed out, every system projects inside the
  viewport, so there is nothing off screen to skip. The new count `due entries prepared on screen` is then large.
- **The camera could not be read.** The test treats an unreadable view, camera or viewport as on screen. The new count
  `camera or viewport unreadable, prepared as on screen` would then be large: a defect to fix.

The next bench run reads it from the feature's activity line. If the map is all in view at the bench's camera, the
feature has nothing to do there, and the low/high graphics comparison has to come from `frame/gui` and `frame/draw`.

### The engine's own phase timer

The executable carries Paradox's own tick timer, and it is not a substitute for spans:
- **What is there** (4.6.1):
  - a 43-name phase table at `0x2515cd0` (`COUNTRY_SERIAL`, `POPS_SERIAL`, `FLEET_SERIAL`, `MODIFIERS`, `ECONOMY`,
    `MARKET`, `AI_PARALLEL`, `AI_COMMANDS`, … `TICK_TIME`);
  - a timer object at `[0x3738e60]`, turned on by the game's own `-timer` launch argument (`0x166bc0` matches `timer`
    and calls `0x1c4fe0`, which sets `+0x244`);
  - one row of 43 nanosecond values per day, dumped to `logs/timer_dump_*.txt` at exit (`0x1c50a0`).
- **What the retail build records:** only the day's total (`0x1c5b10`). That routine stores the day's elapsed time,
  less the sum of the 42 phase slots, in `TICK_TIME`, and no instruction in the executable writes those slots. So
  `TICK_TIME` holds the whole day.
- **Use:** the developers' phase names, and an independent day total. Not the split.

## The span core: the counter, the accumulators and the files

`src/phase_clock.hpp` and `.cpp`, `src/phase_relay.S`, and `src/phase_clock_install.hpp` and `.cpp`.

**The switch.**
- Feature2 bit 48, `phase_clock`. It is an observer: off by default, and on with `phase_clock = on` under
  `[features]`.
- `profile_only = on` starts it alone (`profile_features`).
- A build offers it where its adapter has a phase map, which today is 4.6.0 and 4.6.1.

**Placement.** The clock installs last in SMT_Initialize, after every feature, so it sees the code they left. For each
phase:
- **The checks.** The routine must hold its reviewed bytes. Each call site's caller must hold its reviewed bytes, and
  the site must still be `call rel32` to the routine.
  - **Beneath our own patches.** Features write inside routines the clock times: `ship_step_skip` puts two runs in
    the micro update (`tick/micro`). Every range the DLL writes into code goes through `apply_live_patches`, which
    records it with its before- and after-image until it is put back (`src/code_patch.hpp`). A routine or caller passes
    when every recorded range inside it still holds the after-image we wrote, and putting their before-images back
    gives the reviewed hash. Any other byte, ours included once someone else changes it, still fails. The order the
    features install in does not matter, and the start-up line counts the routines and callers read this way.
  - A range of ours in an entry's first 16 bytes moves that phase to its call sites (the detour library would copy the
    range into its trampoline), and a site under a range of ours is left out. `tools/hook_overlaps.py` refuses both
    layouts statically, and it fails when a feature writes inside a routine the clock checks without the install test
    writing it too (`CLOCK_COVERED`).
  - Before this, the clock checked the bare reviewed bytes. With `ship_step_skip` on (runs H and I) it left
    `tick/micro` out: 19 of 21 phases armed instead of 20.
- **Where the span goes.** The manifest's `entry_owner` decides it, not the features that happen to run. Runs A and B
  therefore use the same instrument.
  - With `entry_owner` empty, the span is a detour on the entry. It goes through the detour library's queue, enabled
    with the other hooks. The thunk's page is executable before the detour is created, because the library refuses a
    detour that is not executable memory. The pages lose their write right at the end of the install.
  - Otherwise every direct call site's displacement is redirected to a thunk within 2 GB of the site. The sites are
    written all or nothing, with every other thread suspended (`apply_live_patches`), and restored at shutdown.
- **What is left out.** A phase that keeps no span is left out with a log line, and its CSV cells stay empty, never 0.
  - `save` has no direct call, and features own its entry, so it is left out in every run.
  - Tail calls are not redirected. `tick` and `frame/draw` are covered anyway, by their entry spans.
  - **Without `tick`, the clock is off.** A day closes only at an entry of `tick`, and the main thread is the one that
    enters it, so without that span no day could close. The clock then removes its queued detours, writes no site,
    logs `phase_clock: off: ...`, and the feature reads as declined, never as on and idle.
- **The thunk and the relay.** A thunk loads its slot into r11 and jumps to the relay. The relay is an ordinary
  function with unwind data, so an exception or a stack walk passes through it. It saves the argument registers, opens
  the span, copies twelve stack-argument slots under a fresh shadow space, calls the routine, closes the span, and
  returns rax and xmm0.
- **The caller a feature sees.** A feature that owns a phase's entry is reached through the relay, so its return
  address is the relay's. The path cache and the pulse spread pick their work by their engine caller, so in the first
  2026-12-05 build they did nothing behind the relay (bench run B: `path_day_cache` 0, `pulse_spread` held pulses and fired none).
  - Around its call of the routine, the relay records for its thread the engine return address it was called from
    (`smt_phase_caller_swap`), and restores the one recorded before when the routine returns.
  - `engine_caller` (`src/engine_caller.hpp`) turns the relay's return point into that engine site; any other
    address is returned as it is. Every caller a detour reads in `src/` goes through it.
  - Proof: `tests/engine_caller_test.cpp` drives the real relay and detour library, directly, through nested relays
    and on two threads at once. `tests/test_engine_caller.py` fails on a caller read without `engine_caller`.

**Accounting.**
- **Main thread only.** The main thread is the one that first enters `tick`. On any other thread a span costs one
  thread-id compare.
- **Booking.** At every span event, the time since the previous event goes to the phase on top of the span stack, or to
  `outside` when no span is open. The event's own bookkeeping goes to `clock`.
  - The counter is `rdtsc`, converted against QueryPerformanceCounter.
  - The day therefore partitions exactly: Σ phases + outside + clock = wall.
- **The tick.** Time with `tick` anywhere on the stack is the tick's inclusive time.
- **A game day.**
  - It closes when the game day changes at an entry of `tick`.
  - Its CPU time is the main thread's QueryThreadCycleTime, read once a day. Waiting is wall minus CPU: blocked, mostly
    on the workers. Waiting overlaps the parts; it is not one of them.
  - A day over 10 s of wall time (paused, loading) gets no row.
- **An exception.** If an exception unwinds through a span, the enclosing span's close drops the stale entry.

**Files.** The main thread writes them every 5 game days, and that write is booked to `clock`. They need no other
thread or feature: profile-only runs have neither the race guards nor a merge task. The core does no file I/O itself; a
sink writes beside the DLL through `src/dll_files.cpp`.
- **`stellaris_mt_clock.csv`**, beside `stellaris_mt.log`, rewritten at each game start.
  - The first line is `# phase_clock 1; phases: <name>=<subsystem>;...`.
  - Then a header, and one row per timed day: `day` (engine_day), `<phase>_us`, `outside_us`, `total_us`, `cpu_us`,
    `wait_us`, `clock_us`, and `<phase>_calls`, all in main-thread microseconds.
  - The phase names `outside`, `total`, `cpu`, `wait`, `clock` and `day` are refused, because they are the CSV's own
    columns.
  - `tools/subsystem_clock.py` is its only parser. Its docstring holds the format.
- **Every 30 days, a line in `stellaris_mt.log`:**
  `clock days a-b (30): wall X ms/day = CPU Y + waiting Z; clock W (P% of wall); tick T; outside O; phases: <phase> ms, ...`
- **Start-up lines.** One line says how many phases are armed, how many sites were left out, and names the phases left
  out. One line per left-out phase gives its reason, with the detour library's status for an entry it refused.

**Cost.**
- Measured by `tests/phase_clock_test.cpp`: one span through the relay, bookkeeping included, costs about 41 ns.
- The map's late-game day is about 7,700 spans, so about 0.31 ms, about 0.1% of a 300 ms day.
- The clock's own cost is also measured every day, in `clock_us`.

**Proof.**
- `tests/phase_clock_test.cpp`:
  - ten arguments (six on the stack, integer and floating) and both kinds of result go through the relay unchanged;
  - an exception unwinds through it;
  - over 40 days, each phase gets its own time;
  - phases + outside + clock = wall, exactly;
  - wall minus the measured sleeps equals the thread's CPU within 5%;
  - an unarmed phase is empty;
  - a reserved name is refused;
  - a day's spans cost under 0.5% of a 300 ms day.
- `tests/test_subsystem_clock.py` reads back the files that test writes.
- Four source mutations are caught: the stack copy, the outside booking, the CPU difference, and the relay's unwind
  data.
- `tests/phase_clock_install_test.cpp`, on each build: the build's own phase routines and call sites, laid at their
  RVAs in a stand-in image, are installed as SMT_Initialize installs them, with the real detour library, thunk pages
  and site patches.
  - With `tick`'s routine changed, the clock declines, says why, and leaves no detour and no site behind.
  - With the reviewed code, every phase with a span place is armed, and every entry and site is in place.
  - With every feature that writes inside the fixture's routines turned on by its real writer (the code patches there,
    `ship_step_skip`'s and `aura_apply_skip`'s runs through their own specs, and `fleet_prefetch`'s redirected calls
    through its own preparation), every phase with a span place is
    still armed, no site is left out, and everything goes back to the reviewed bytes on restore.
  - Beside them: a byte not ours in `tick/micro` leaves it out; a range of ours in `modifiers/flush` that someone else
    changed leaves it out; a range of ours on `tick/year`'s entry moves it to its call site; a range of ours on a call
    site of `script/events` leaves that site out; a range of ours in a caller of `fleets/paths` is read beneath.
  - Game days close through the real `tick` and `tick/day` entries (detour, thunk, relay, trampoline), one CSV row per
    day with both phases' time and calls.
  - The sites go back to their reviewed bytes.
  - It catches the install that left every entry phase out: thunk pages not yet executable when the detours were
    created.

## The baseline, the reader and the bench

### Profile-only mode (the baseline)
- **The switch.** One line under `[features]` in `stellaris_mt.ini`: `profile_only = on`. The loader then starts exactly
  `profile_features` (`src/feature_names.hpp`), whatever the other lines say. `profile_only = off`, or no line, starts
  the features set on, as before.
- **What runs.** `profile_features` holds the measurement alone: every member is an observer, which changes nothing in
  the game (`tests/settings_file_test.cpp` checks it). The clock's bit joins this set when it lands.
- **What does not run.** No behaviour feature, so none of their detours, code patches or game-epoch hooks. The engine
  race guards (`heap_guards`) stay out too: SMT_Initialize installs them only when a feature outside `profile_features`
  is requested. With nothing requested at all, the DLL still starts nothing, as before.
- **The log says so.** The loader writes `settings: profile only: features 0x..., second word 0x...`, and the DLL writes
  `profile only: the measurement alone (...); no behaviour feature, race guard, game-epoch hook or code patch is
  installed`.
- **Proof** (`tests/test_profile_only.py`): on every reviewed build, the profile set alone installs only its own detours
  and writes (`tools/hook_overlaps.py`), and one behaviour feature brings the race guards back. The source rules it
  rests on are each broken in memory and caught. The clock's own spans must return the engine's results unchanged;
  that is the span core's test.

### The reader: `tools/bench_report.py <run dir> [--vs <run dir>] [--budget <json>] [--last-date YYYY.MM.DD]`
- **Reads**, from one run folder: `watch/watch.csv` (ms per game day after the 60 warm-up days, up to --last-date),
  `threads.csv` (the busiest thread and the process), the clock's CSV, and the activity lines of `stellaris_mt.log`.
- **The clock** is read only through `tools/subsystem_clock.py` (`read_clock_csv`, `per_subsystem`; its docstring holds
  the format). The reader groups the phases by the map the CSV's first line carries: the run's own build adapter map,
  which `SUBSYSTEM_OF` in `tools/phase_map.py` checks. Every row is a part of the day except `waiting` (blocked, mostly
  on the workers), which overlaps them. `outside` (no span open) and `clock` (the clock's own cost) are parts, and the
  parts add up to the main thread's day; a day whose parts do not is reported.
- **The measured days** run from the first date + 60 to --last-date. The clock's window ends at its file's last day,
  because the clock writes its file every 5 game days; a file that stops 5 or more days early is reported.
- **Prints and writes `REPORT.md`** in the run folder:
  - the run's ms per game day, the main thread's wall, CPU and waiting, the clock's own cost and its share of the day,
    the busiest thread and the process, each against --vs;
  - per subsystem, by cost: ms per game day, share of the day, the delta against --vs, the distance to the budget;
  - the top 5 by cost, and with --vs the top 5 by gain;
  - each phase with its subsystem, ms and calls per game day;
  - each feature's work over the measured days (a detour or patch in place shows as its state).
- **Missing is not zero.** A file, a day, or a phase the clock did not arm reads `missing` and is listed under
  "Missing data".
- **The budget** is a JSON object of subsystem -> ms per game day (`total` for the whole day), from
  `Latency Budget.md` once its numbers exist.
- The earlier reporter for the long runs is `tools/long_run_report.py`.

### The bench (`research/private/bench/burst.sh`)
- Single-year contract unchanged: load 2377.01.22, stop at 2378.01.22, ms per day from 2377.03.22.
- The clock is on in every run, the baseline included (run A: `profile_only = on`).
- It refuses to start unless the game's `stellaris_mt.ini` has `phase_clock = on` or `profile_only = on`.
- The 120 s main-thread capture (`smt_sample`, 1 ms) runs only after the timed year. The watch and the thread sampler
  stop first, so the capture slows no measured day.
- At the end it copies the clock's CSV and the ini beside the log, and runs the reader with `--last-date 2378.01.22`
  into `REPORT.md`, against run A when this run is not A and A exists.
