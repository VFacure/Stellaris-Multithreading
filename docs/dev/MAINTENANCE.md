# Maintenance

The runbook for after a release. Each section points to the guide with the details.

1.0, the stable release, holds the last feature work (the features of 1.4.9). From here the job is keeping it running
on new game builds and fixing what players report. Any other change needs a reason, and if the AI or the simulation can
see it, an A/B test (the last section).

## When Stellaris patches

On a build it doesn't know, the mod either finds all the code it needs or switches itself off, so players lose nothing
but speed until the port ships.

Follow [`NEW_GAME_BUILD.md`](NEW_GAME_BUILD.md), which starts with `tools/port_triage.py` and links to
[`UPDATING.md`](UPDATING.md) for each step. A port also writes `research/builds/<new id>/RECOVERY.md`, a row in the
[supported builds](VERSION_MAINTENANCE.md#supported-builds) table and in `README.md`, and ships as a patch release
(below).

## When a player reports a problem

1. Ask for the files next to `stellaris.exe`:
   - `stellaris_mt.log`;
   - `stellaris_mt_start.txt`;
   - if the game crashed, `stellaris_mt_crash.log` and `stellaris_mt_crash.dmp`;
   - from a development build only, `stellaris_mt_script.log` and `stellaris_mt_script.previous.log`.

   Ask for their Stellaris version, their mod list (a launcher playset export is fine) and what they did just before the
   problem. Ask for the crash dump only when the report below says so: dumps can be large and hold memory from the
   player's game.
2. Run `python tools/triage_logs.py <the folder they sent>`. It says whether the mod started, which features were on,
   where a crash happened, which runaway loops were cut and which mods cost the most script time, then what to do.
   [`TRIAGE.md`](TRIAGE.md) explains the report.
3. Decide whose bug it is.

   | What the report shows | Whose | What to do |
   |---|---|---|
   | A crash in `stellaris_mt.dll` | Ours | Get the dump. Reproduce it with the fixtures, fix it, and ship a patch release. |
   | A crash in `stellaris.exe`, inside a routine a feature hooks | A suspect | Some hooks exist to guard an engine bug, so this proves nothing yet. Ask for one try without the mod (move `winmm.dll` out). If the crash goes away, reproduce it on a development build with that feature off in `stellaris_mt.ini`. If it's ours, fix the feature or take it out of the stable set. |
   | A crash in `stellaris.exe`, outside every routine the mod touches | Most likely the game or a mod | Ask for one try without the mod. If it still crashes, it isn't ours. |
   | A crash in another DLL | Another program | An overlay, a recorder or an antivirus loaded into the game. |
   | The mod didn't start: another program changed the executable or installed its own `winmm.dll` | A conflict | Two engine mods can't both own `winmm.dll`. The player picks one. |
   | The spam guard cut a loop | A mod's bug, which the guard contained | The report names the loop and the empire or call site. The player can send `stellaris_mt.log` to that mod's author. The game stays playable. |
   | A mod costs several milliseconds a game day in the script log | A mod's cost | Not a bug. Its author may want the script log. |

   When you write to a mod's author, send only what the logs show (the loop, the event, the on_action) and don't judge
   the mod. A slow game isn't a bug report by itself: the script log usually names the cost.

The stable release has no settings file, so a player can't switch one feature off. The only switch they have is the
whole mod.

## How to cut a patch release

A patch release is a port or a fix, never a new feature.

1. Version. Bump `VERSION`. It reads like `1.0` or `1.0.1` (`tools/build.ps1` checks the format). Patch releases of
   1.0 are `1.0.1`, `1.0.2` and so on ([`VERSIONING.md`](VERSIONING.md)). The loader starts only a DLL of its own
   version, so the files always ship together.
2. Changelog. Add a dated section to `CHANGELOG.md`: what was ported or fixed, which builds are supported, and anything a
   player must do (usually nothing but replacing the mod's files).
3. Build and test:

   ```powershell
   pwsh -File tools\build.ps1 -OutputDirectory build-merged
   pwsh -File tools\test.ps1 -BuildId <id> -FixtureDirectory research\private\<id> -BuildDirectory build-merged -ReportPath research\private\<id>\validation_build-merged.json
   ```

   Run the suite once for each supported build. Each run writes the record the packager needs.
4. Package the stable release:

   ```powershell
   pwsh -File tools\package_release.ps1 -BuildDirectory build-merged -Stable
   ```

   It needs a passing suite record on every build with a stable set. It copies `stellaris_mt.dll` and the stable loader
   (as `winmm.dll`) byte for byte, with no settings file, and writes `RELEASE_README.md` and `SHA256SUMS` into
   `release\`. Without `-Stable`, add `-BuildId <id>` to package a development build, settings file included.
5. Checksums. Inside `release\`, `sha256sum -c SHA256SUMS` must pass. Players compare these hashes, so never replace a
   published file without a new version. The build is reproducible: anyone can rebuild the tag with the pinned
   toolchain and get the same hashes, and the suite's reproducible build test checks it every time.
6. Publish:
   - commit and push;
   - tag the commit the files were built from (`git tag -a v<version>`) and push the tag;
   - create a GitHub release with every file in `release\`, titled with every game version it supports;
   - delete the older GitHub releases, so the page shows only the current one. Save each one's notes and asset hashes
     under `research/private/` first. Tags stay.

   Never force-push, and never move or delete a published tag.
7. Rollback. If a release turns out bad, mark it a pre-release and publish the previous version again from its tag.
   The build is reproducible, so the files match the hashes you saved. Ship the fix as the next version.

## What not to change without an A/B test

Some features change when or how often the AI thinks, or what the simulation does. A change to them can make the game
easier or harder without anyone noticing. None of them changes, in code or in its default, without an A/B test that
reads clean:

- The AI's cadence: `weekly_ai`, `ai_unmet_monthly`, `weekly_jobs`, `research_cadence`, `war_front_cadence`,
  `pulse_spread`, `ai_threat_day_cache`, `ai_ship_regen_weekly`, `ai_decisions_weekly`.
- The AI's caches and fixes: `ai_weight_cache`, `rule_cache`, `scripted_trigger_cache`, `ai_war_plan_check`,
  `ai_opportunist_wars`, `ai_war_distance` and the other `ai_*` fixes.
- The simulation: `fleet_ceiling`, `fleet_hibernate`, `define_tuning`, and the evidence-gated features that are still off
  (`FEATURES.md`).

Features that only compute the same thing faster need their tests, not an A/B test.

The A/B test runs on a development build, since it swaps settings files:

1. Profiles. `tools/ab_profiles.py <installed stellaris_mt.ini> <folder>` writes one settings file per profile: `all_on`,
   `all_off`, and one `off_*` for each group of features that can touch war, peace and fleets.
   `tools/ab_swap_ini.ps1` puts a profile in the game folder while the game is closed, with a backup and a hash check.
   Make the profiles again after every new install.
2. Runs. Start every run from the same save and playset, in observer mode at the fastest speed, to the same end date.
   Keep each run's autosaves in their own folder. Run each profile at least twice; one run against one says nothing.
3. Compare.
   - `tools/game_facts.py extract`, then `compare` with `--baseline` runs of one setting. It flags any ratio of AI
     military, economy or tech power outside the spread the baseline runs show between themselves.
   - `tools/war_table.py compare` lines up every war: start, end and exhaustion.
   - `tools/long_run_report.py` gives each run's speed, with the same difficulty flags.
4. Decide. A feature whose runs fall outside the baseline spread stays off by default until a fix reads clean. Write the
   result into the changelog entry that changes the default.
