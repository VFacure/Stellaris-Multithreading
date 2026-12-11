# Triaging a player's logs

When a player reports a crash, a slow game or something odd, ask for what the player's guide asks for
([`RELEASE_README.md`, Reporting a problem](../RELEASE_README.md#reporting-a-problem)): the launch warning's text if one
appeared, the game version, whether they use mods, and these files from next to `stellaris.exe`:

- `stellaris_mt.log`: start-up, the active features, and the mod's own reports (the spam guard, the fleet ceiling, the
  map end guard and the rest);
- `stellaris_mt_start.txt`: the start report, with the game's version and hash, the mod's version, one row per feature
  and the verdict;
- `stellaris_mt_crash.log` and any `stellaris_mt_*.dmp`, if the game crashed.

A development build also writes the script watch's reports, `stellaris_mt_script.log` and
`stellaris_mt_script.previous.log`. The stable release has no script watch and no settings file (its log's `settings:`
line says `none`), so nothing in it can be switched off.

Then run, from the project folder:

```
python tools/triage_logs.py <the folder they sent, or the files>
```

It reads only those files, needs nothing outside the standard library, and prints a short report. It skips
`stellaris_mt_start.txt`, so read that one yourself.

## What the report says

Start-up: the loader's version and whether the mod started. If it didn't, why:

- the Stellaris version isn't supported yet;
- another program changed the game's executable (often another engine fix that also installs a `winmm.dll`);
- the loader and the DLL come from different releases;
- the settings file couldn't be read (development builds only).

Features: how many are active, and which active ones aren't release defaults.

Crashes: the faulting module and address, then where it is.

- In `stellaris_mt.dll`: the mod's own code. Ask for the dump.
- In `stellaris.exe`, inside an engine routine the mod hooks or changes: the tool finds the routine in the supported
  builds' manifests and names the feature. That makes the mod a suspect, not the proven cause, since some hooks guard
  a routine against a known engine bug. Ask for the dump and for one try without the mod. The tool's advice to turn the
  feature off in `stellaris_mt.ini` only works on a development build.
- In `stellaris.exe`, outside every routine the mod touches: most likely the game or a mod. Suggest one try without the
  mod (move `winmm.dll` out). If the crash goes away, ask for the dump.
- In another DLL: another program loaded into the game, such as an overlay, a recorder or an antivirus.

Runaway loops (the spam guard): which loop was cut, and for which empire or call site. The ethics repair loop points at
a mod that changes ethics; the name and trait retry loops point at name-list and species mods. The game stays playable,
and the player can send the log to that mod's author.

The fleet ceiling: how many countries reached 4,000 naval capacity, and how many warship orders weren't queued. On a
development build, `naval_capacity = 0` under `[fleet_ceiling]` turns it off. The stable release has no setting.

Script cost (development builds): the script watch's last report, with the costliest events, scripted triggers and
on_actions and the mods behind them. A mod costing several milliseconds a game day on the main thread is worth reporting
to its author. Logs from older development builds name no events.

What to do: the actions the findings call for, each listed once.

## Keeping the tool current

- It reads the feature names from `src/smt_api.hpp` and the routines from the reviewed manifests, so a new feature or a
  newly ported build needs no change.
- A new log line worth reporting (a new guard or detector) needs a few lines in `main_findings`.
- `NOT_DEFAULT`, the features that aren't release defaults, follows `src/feature_names.hpp`.
