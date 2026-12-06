# Triaging a player's logs

When a player reports a crash, a slow game or something odd, ask for what the player pages ask for (README.md and
RELEASE_README.md, "Reporting a problem"): the launch warning's text if one appeared, the game version, whether mods are
used, and the files beside `stellaris.exe`:

- `stellaris_mt.log`: start-up, the active features, and the extension's own reports (the spam guard, the fleet
  ceiling, the map end guard and the others);
- `stellaris_mt_crash.log` and any `stellaris_mt_*.dmp`, if the game crashed;
- from a development build only: `stellaris_mt_script.log` (and `stellaris_mt_script.previous.log`, if present), the
  script watch's reports. The stable release does not run the script watch, and it reads no `stellaris_mt.ini`: its
  log's `settings:` line says `none`, and the fleet ceiling, the map's frame cap and the tuned defines cannot be
  changed in it.

Then run, from the project folder:

```
python tools/triage_logs.py <the folder they sent, or the files>
```

It reads only those files (standard library only; it never starts the game) and prints a short report in plain
words.

## What the report says

**Start-up.**
- The loader's version, and whether the extension started.
- When it did not start, why:
  - the Stellaris version is not supported yet;
  - the game executable was changed by another program (often another engine fix that also installs a
    `winmm.dll`);
  - the loader and the DLL are from different releases;
  - the settings file could not be read.

**Features.** How many are active, and which active ones are not the release defaults. `piece_projects` or
`piece_diplomacy` being on is called out: they are off by default, because they race the engine (new games crashed with
`piece_projects` on).

**Crashes.** The faulting module and address, then where it is:
- **in `stellaris_mt.dll`:** the extension's own code. Ask for the dump.
- **in `stellaris.exe`, inside an engine routine the extension hooks or changes:** the routine is looked up in both
  supported builds' reviewed manifests (`research/builds/*/manifest.json`), and the feature is named. That makes the
  extension a suspect, not the proven cause, because some hooks exist to guard an engine routine against a known
  engine bug. Ask for the dump, and suggest one try with that feature off.
- **in `stellaris.exe`, outside every routine the extension touches:** most likely the game or a mod. Suggest one try
  with the extension off (rename `winmm.dll`); if the crash goes away, ask for the dump.
- **in another DLL:** another program loaded into the game (an overlay, a recorder, an antivirus).

**Runaway loops (the spam guard).** Which loop was cut and for which empire or call site:
- the ethics repair loop points at a mod that changes ethics;
- the name and trait retry loops point at name-list and species mods.

The game stays playable. The player can send the log to that mod's author.

**The fleet ceiling.** How many countries reached 4,000 naval capacity, and how many warship orders were not queued.
In a development build, `naval_capacity = 0` under `[fleet_ceiling]` turns it off; the stable release has no setting.

**Script cost.** The script watch's last report: the costliest events, scripted triggers and on_actions, and the mods
behind them. A mod costing several milliseconds a game day on the main thread is worth reporting to its author. Logs
from before 1.4 name no events.

**What to do.** The list of actions the findings call for, each once.

## Keeping it current

- The tool reads the feature names from `src/smt_api.hpp` and the routines from the reviewed manifests, so a new
  feature or a ported build is covered without changes.
- A new log line worth reporting (a new guard, a new detector) needs a few lines in `main_findings`.
- The list of features that are not release defaults (`NOT_DEFAULT`) follows `src/feature_names.hpp`.
