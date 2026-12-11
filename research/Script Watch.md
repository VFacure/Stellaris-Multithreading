# Script watch

## Result

`script_watch` (second mask word, bit 28; on by default) names the mod events that cost a game the most per game day,
while you play, without the engine's script profiler. Every `every_days` game days (30 by default) it writes two lists
to `stellaris_mt_script.log` beside `stellaris.exe`: the `top` events (10 by default) by time per day and by runs per
day, each with the mod that defines it and that mod's Workshop id. It only watches: the game runs exactly as without
it. Nothing else is needed to read it: no tool, no Python.

It costs 15 to 30 ns per event trigger check or event run (`tests/script_watch_test.cpp` measures it on every test
run: 15 to 18 ns alone on the reference machine, up to 31 ns while the rest of the suite loads it). The 61-mod capture
below runs about 1,700 such calls a game day, so the watch adds about 0.05 ms at most to a game day that spends 256 ms
in script. Naming the mods costs one read of the playset's event files at start-up, on a background thread the game
never waits for: 263 ms for the 61-mod playset below (211 ms when the files are cached).

## 1. Why not the engine's profiler

The engine has a script profiler (`script_profiling` in the console; its flag byte is `0x338e1e3` on 4.6.1 and
`0x3382023` on 4.6.0). It is the right tool for a deliberate measurement, and `profiler/` reads its logs. It is no
good as a watch that stays on: while it runs the game can look frozen, the console command turns achievements off,
and it names neither on_actions nor scripted effects as their own nodes (an on_action shows as the events it fires; a
scripted effect is inlined into its caller).

## 2. What is hooked

Every event goes through two engine routines, found and proven on each build by `tools/script_watch.py`. The tool
finds each from the literal strings it uses, checks the instructions the DLL relies on, and writes or checks the
`script_watch` section of the build's manifest.

| | 4.6.1 | 4.6.0 | Called as | The event's id |
|---|---|---|---|---|
| Event trigger | `0x9f8f00`, 463 bytes | `0x9f75c0`, 463 bytes | (event, scope) -> bool | an MSVC `std::string` at `this+0x10` |
| Event run (immediate, options, after) | `0x9f9d40`, 4396 bytes | `0x9f8400`, 4396 bytes | `this` = event+0x68, scope type in `r8d` | the same string, at `this-0x58` |

Both use no fourth argument and no stack argument, and return with a plain `ret`, so a generic four-register detour
passes everything through unchanged. The DLL refuses to start the feature (status `modified_code`) unless both
routines hold their reviewed bytes.

## 3. What is counted

For each event: how many times its trigger was checked and how many times it ran, and the time each took. Time is
self time: when an event's effects fire another event, the inner event's time is subtracted from the outer, so a
chain is counted once. Counts live in per-thread tables of atomics, keyed by the event's id object, so the parallel
parts of the engine never contend. Every few thousand calls one thread tries a lock and, when a window of
`every_days` game days is complete, writes the report. A load (a new game, or another save) restarts the window.

## 4. Which mod

At start-up the DLL reads, and never writes, the playset's event files once, on its own thread
(`src/script_watch_mods.cpp`), and keeps which mod defines each event id. It reads them the way the game does, with the
same rules as `profiler/msp/mod_index.py`:

- `dlc_load.json` gives the order, after the base game;
- each mod's folder comes from its descriptor (`path=`, relative to the user folder), else `mod/<descriptor name>`;
- a later mod's file at the same path under `events/` replaces the earlier one (ignoring case);
- the remaining files are read in path order, and the last definition of an id wins, ignoring case;
- an id is `id = x` directly inside a top-level block whose name ends in "event".

Zip mods (`archive=` in the descriptor, a few old Workshop items) are not read; the log names each one skipped. Their
events show as `(mod not known)`.

When the names are ready, one line in the log says how many mods, files and ids were read and how long it took. A
report written before then names event ids only and says so; the next one names the mods.

**What it reads, and what it never does.** The rule is that the product never adds, changes, moves or deletes a game
script or mod file. Reading is allowed, and this is the one place the product reads them. `tools/i3_audit.py` holds
it to that:

- the reader's file calls are listed one by one;
- it opens files for reading only, with no write access, no create or truncate and no delete on close;
- only it may name `dlc_load.json`, `Paradox Interactive` or `.txt`;
- the binaries still import nothing that creates, deletes, moves, copies or renames a file.

## 5. The report

The shape of a report (the numbers here are only an illustration):

```
script_watch: game days 31-60 (30 days): 640 events ran, 1650 runs and 15.4 ms a day in all
  by time per day:
   1. pirate.48                                         0 runs/day      1.84 ms/day (trigger 0.02 ms, run 1.82 ms)  Stellaris (base game)
   2. giga_tradition.1                                  1 runs/day      0.84 ms/day (trigger 0.01 ms, run 0.83 ms)  Gigastructural Engineering & More (4.6) [1121692237]
  by runs per day:
   1. paragon.3120                                     43 runs/day      0.30 ms/day (trigger 0.30 ms, run 0.00 ms)  Stellaris (base game)
```

Runs count trigger checks and runs together; the two times split them.

An event high on the time list is expensive when it runs. One high on the runs list is checked or fired far more
often than it needs to be: the usual cause is an on_action, or an event polled with a trigger that is almost always
false.

## 6. What it cannot see

- **Whether a run changed anything.** Telling a run that "changes nothing" apart would mean comparing every effect's
  writes. That is not cheap, so it is not done.
- **Script outside events**: decisions, technologies, AI weights, job and modifier triggers. In the capture these are
  most of the script time (events are about 1.7 s of 28.6 s). The engine's profiler and `profiler/` name them.
- **Scripted effects and triggers on their own.** They count inside the event that calls them; on_actions count as
  the events they fire.
- **Mean time to happen** polling, which the engine evaluates outside these two routines.

## 7. Checked against a real capture

`2260_twenty_minutes` (61 mods, 112 game days, engine profiler on) names 1,985 event ids. The DLL's index, built on
the same playset, names the same owner as `profiler/` for all 1,985, Workshop ids included. The comparison also
found a profiler bug, fixed in this change: when a mod defined an id both before and after another mod in read order,
the profiler charged the other mod. That was `bio.1075`, which Ethics and Civics Classic redefines in
`events/Z_EaC_origin_events_biogenesis.txt`.

Ranked by event:

| By time | Mod | By trigger checks or runs | Mod |
|---|---|---|---|
| `pirate.48` | base game | `paragon.3120`, `.3125`, `.3130` | base game |
| `giga_tradition.1` | Gigastructural Engineering | `giga_eawaf.3004`, `.3005` | Gigastructural Engineering |
| `ancrel.9999` | base game | `gpm_mega.1`, `.2`, `.4` | Guilli's Planet Modifiers |
| `wtm_ps.1` | Visible Planetary Shields | `utopia.3323` | base game |
| `shroud.1500` | base game | `crisis.106` | base game |
| `giga_mega.8000` | Gigastructural Engineering | | |
| `vfb.20` | VF's Buildings | | |
| `acot_orbital_defense_events.1` | Ancient Cache of Technologies | | |
| `shipsinscaling.3`, `.4` | Real Space - Ships in Scaling | | |

So the same save played with the watch on should name, among the mods: Gigastructural Engineering and Guilli's
Planet Modifiers on both lists, Ancient Cache of Technologies and Ships in Scaling on the time list, and the base
game's own pirate, paragon and shroud events. Planetary Diversity, Ethics and Civics Classic and most of Ancient Cache
of Technologies' cost come from decisions and pop triggers, not events (section 6), so the watch will rank them low
or not at all.

## 8. The sampled section

Events are about 1% of script time on a modded game (0.2–1.5 ms a day against about 256 ms), so the watch also
samples what the main thread is inside.

It is off by default: `sampled = 1` under `[script_watch]` turns it on. A test game on a 2026-12-04 build with it on crashed with heap
corruption under the Windows heap (`mimalloc_heap = off`). The stress test `tests/script_sampler_stress_test.cpp` runs
the marks, the sampler and a report every game day from 13 threads under that heap, validating it every 20 ms, with
objects kept and with objects freed after use; it finds no damage. Off, no sampler thread starts and none of the hooks
below are added.

- **Marks.** The event hooks, the scripted trigger evaluation and the on_action runner mark the calling thread with
  the object they run (`src/script_mark.hpp`: one packed 64-bit word, restored on the way out). No clock, no table.
  - **Scripted triggers:** the evaluation is already hooked by `scripted_trigger_cache`; its engine call is marked.
  - **on_actions:** the runner is already hooked by `pulse_spread`; its engine calls are marked.
  - When either feature is off, the watch hooks that routine itself, since a routine is hooked once.
- **The sampler** (`src/script_sampler.cpp`): a hidden thread wakes every 1 ms on a high-resolution waitable timer
  and adds a tick to the main thread's mark. The latch stops it, and it ends by itself.
- **Names.** These are proven by `tools/script_watch.py` on each build:
  - a scripted trigger call site keeps its name in an engine string at +0x40, so its string is at **+0x50** (the
    factory's assignment);
  - an on_action's id string is at **+0x20** (the runner reads it there, capacity at +0x38).
- **Mods.** The index reads `common/scripted_triggers`, `common/scripted_effects` and `common/on_actions` beside
  `events/`. The last definer of a scripted trigger or effect owns it; an on_action lists every mod that adds to it.
- **Not covered: scripted effects.** Their call sites forward through six virtual slots to an instantiated block
  at +0x118. Those slots' argument lists are not proven, so no wrapper is placed there. An effect's time counts in
  its caller.
