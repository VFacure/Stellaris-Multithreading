# Script watch

## Result

`script_watch` (second mask word, bit 28; on by default) names the mod events that cost a game the most per game day,
while you play, without the engine's script profiler. Every `every_days` game days (30 by default) it writes two lists
to `stellaris_mt_script.log` beside `stellaris.exe`: the `top` events (10 by default) by time per day and by runs per
day. `python -m msp script-watch` (in `profiler/`) then adds the mod that defines each event and its Workshop id. It
only watches: the game runs exactly as without it.

It costs 15 to 30 ns per event trigger check or event run (`tests/script_watch_test.cpp` measures it on every test
run: 15.3 ns alone on the reference machine, 19 to 31 ns while the rest of the suite loads it). The 61-mod capture
below runs about 1,700 such calls a game day, so the watch adds about 0.05 ms at most to a game day that spends 256 ms
in script.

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

The DLL names event ids only. The product promises that it reads no game script or mod file, and imports no API that
lists folders or finds the user's folders (`tools/i3_audit.py` checks both), so it cannot read the playset itself.

`python -m msp script-watch` (in `profiler/`; with no path it reads the log beside `stellaris.exe`) adds the mods. It
reads the playset with the profiler's own index, the way the game does: `dlc_load.json` gives the order, after the base
game; each mod's folder comes from its descriptor; a later mod's file at the same path replaces the earlier one; and
the last definition of an id wins, whatever its case. It appends `Mod name [Workshop id]` to each row, or
`(mod not known)`. Run it with the same playset the game ran.

## 5. The report

The shape of a report, after `python -m msp script-watch` (the numbers here are only an illustration; in the raw log
the mods are missing and a line says how to add them):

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

`2260_twenty_minutes` (61 mods, 112 game days, engine profiler on), ranked by event. A log in the DLL's row format
holding those events, run through `python -m msp script-watch` on the same playset, names every one of them:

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
