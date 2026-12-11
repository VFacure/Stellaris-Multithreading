# Maintaining Stellaris Multithreading

The one-page runbook for after a release. Each section points to the guide that has the details.

The stable release, 1.0, holds the last feature work (the features of 1.4.9). From here the work is keeping it running
on new game builds and fixing what players report. A change that is not a port or a fix needs a reason and, for
anything the AI or the simulation sees, an A/B test (the last section).

## When Stellaris patches

On a build it does not know, the extension switches every feature off and the game runs normally, only without the
speed-up. Players lose nothing but speed until the port ships.

The order of work, from the warning to a stable release for the new build, and the proof that release needs:
[`NEW_GAME_BUILD.md`](NEW_GAME_BUILD.md). It starts with `tools/port_triage.py`, which lists the features whose
routines changed, and links to [`UPDATING.md`](UPDATING.md) for the detail of each step. A port also writes its
record: `research/builds/<new id>/RECOVERY.md`, the baseline table in `docs/dev/VERSION_MAINTENANCE.md`, and the supported
builds in `README.md`. It ships as a patch release (below).

Background: `docs/dev/VERSION_MAINTENANCE.md` explains why addresses are never copied blindly.

## When a player reports a problem

1. **Ask for the files beside `stellaris.exe`:**
   - `stellaris_mt.log`;
   - `stellaris_mt_script.log` and `stellaris_mt_script.previous.log`;
   - if the game crashed, `stellaris_mt_crash.log` and `stellaris_mt_crash.dmp`.

   Ask too for their Stellaris version, their mod list (a launcher playset export is fine), and what they did just
   before the problem. Ask for the crash dump only when the report below says so. Dumps can be large and hold memory
   from the player's game.
2. **Run `python tools/triage_logs.py <the folder they sent>`.** It reads only those files and says, in plain words:
   - whether the extension started, and why not;
   - which features were on;
   - where a crash happened;
   - which runaway loops were cut;
   - which mods cost the most script time.

   It ends with what to do. `docs/dev/TRIAGE.md` explains each part of the report.
3. **Decide whose bug it is.**

   | What the report shows | Whose | What to do |
   |---|---|---|
   | A crash in `stellaris_mt.dll` | **Ours** | Get the dump. Reproduce it with the fixtures, fix it, and ship a patch release. |
   | A crash in `stellaris.exe`, inside a routine a feature hooks | **A suspect** | Some hooks exist to guard an engine bug, so this is not proof. Ask for one try with that feature `off` in `stellaris_mt.ini`. If the crash goes away, it is ours: fix the feature, or ship it off by default. |
   | A crash in `stellaris.exe`, outside every routine the extension touches | **Most likely the game or a mod** | Ask for one try with the extension off (rename `winmm.dll`). If it still crashes, it is not ours. |
   | A crash in another DLL | **Another program** | An overlay, a recorder or an antivirus loaded into the game. |
   | The extension did not start: another program changed the executable, or installed its own `winmm.dll` | **A conflict** | Two engine mods cannot both own `winmm.dll`. The player chooses one. |
   | The spam guard cut a loop | **A mod's bug**, which the guard contained | The report names the loop, and the empire or call site. The player can send `stellaris_mt.log` to that mod's author. The game stays playable. |
   | A mod costs several milliseconds a game day in the script log | **A mod's cost** | Not a bug. Its author may want the script log. |

   - **Reporting to a mod's author:** send only what the logs show, such as the loop, the event or the on_action. Do
     not judge the mod.
   - **A slow game is not a bug report by itself.** The script log usually names the cost. `README.md`, "If your
     modded game is slow", is the player's own guide.

## How to cut a patch release

A patch release is a port or a fix, never a new feature.

1. **Version.** Bump `VERSION`. It reads like `1.4` or `1.4.1` (`tools/build.ps1` checks it), and by the rule in
   `docs/dev/VERSIONING.md` a patch release of `1.0` is `1.0.1`, then `1.0.2`. The loader starts only a DLL of its
   own version, so the files always ship together.
2. **CHANGELOG.** Add a dated section: what was ported or fixed, which builds are supported, and anything a player must
   do. Usually that is nothing but replacing the three files.
3. **Build and test.**
   - Build: `tools/build.ps1 -OutputDirectory build-merged`.
   - Test: `tools/test.ps1` on every supported build. Each run writes the validation record the packager needs.
4. **Package:**
   ```
   tools\package_release.ps1 -BuildDirectory build-merged -BuildId <the newest supported build id>
   ```
   - It refuses a build without a passing suite record.
   - It copies the three player files byte for byte.
   - It writes `RELEASE_README.md` and `SHA256SUMS` into `release\`.
   - For the stable release, add `-Stable` and leave out `-BuildId`: one package is for every build with a stable set,
     so it needs a passing record on each, and its readme names them all.
5. **Checksums.** Inside `release\`, `sha256sum -c SHA256SUMS` must pass. Players compare these hashes, so never replace
   a published file without a new version. The build is reproducible, so anyone can rebuild the tag with the pinned
   toolchain and get the same hashes; the suite's reproducible build test checks it on every build.
6. **Publish:**
   - commit and push;
   - tag the commit the files were built from (`git tag -a v<version>`), and push the tag;
   - create a GitHub release with every file in `release\`, titled with every game version it supports.

   Never move or delete a published tag, and never force-push.
7. **Rollback.** If a release turns out bad, mark it a pre-release, mark the previous release as latest again, and ship
   the fix as the next version.

## What not to change without an A/B test

Some features change when or how often the AI thinks, or what the simulation does. A change to them can make the game
easier or harder without anyone noticing, so none of them changes, in code or in its default, without an A/B test that
reads clean:

- **The AI cadence:**
  - `weekly_ai`, `ai_unmet_monthly`, `weekly_jobs`, `research_cadence`, `war_front_cadence`;
  - `pulse_spread`, `ai_threat_day_cache`, `ai_ship_regen_weekly`.
  - `ai_decisions_weekly`.
- **The AI's caches and fixes:**
  - `ai_weight_cache`, `rule_cache`, `scripted_trigger_cache`;
  - `ai_war_plan_check`, `ai_opportunist_wars`, `ai_war_distance`;
  - the other `ai_*` fixes.
- **The simulation:**
  - `fleet_ceiling`, `fleet_hibernate`;
  - `define_tuning`;
  - the evidence-gated features that are still off (`FEATURES.md`).

The A/B test:

1. **Profiles.** `tools/ab_profiles.py <installed stellaris_mt.ini> <folder>` makes one settings file per profile:
   - `all_on`;
   - `all_off`;
   - one `off_*` per group of features that can touch war, peace and fleets.

   `tools/ab_swap_ini.ps1` puts a profile in the game folder while the game is closed, with a backup and a hash check.
   Make the profiles again after every new install.
2. **Runs.**
   - Start every run from the same save, with the same playset, in observer mode at the fastest speed, to the same end
     date.
   - Keep each run's autosaves in their own folder.
   - Run each profile at least twice: one run against one says nothing.
3. **Compare.**
   - `tools/game_facts.py extract` then `compare`, with `--baseline` runs of one setting. It flags a ratio of AI
     military, economy or tech power outside the spread the baseline runs show between themselves.
   - `tools/war_table.py compare` lines up every war: start, end and exhaustion.
   - `tools/long_run_report.py` gives the speed of each run, with the same difficulty flags.
4. **Decide.** A feature whose runs fall outside the baseline spread stays off by default until a fix reads clean. Write
   the result into the CHANGELOG entry that changes the default.

Features that only make the same computation faster (the exact speed-ups, the caches proven equal by their tests) need
their tests, not an A/B test. The suites prove them equal.
