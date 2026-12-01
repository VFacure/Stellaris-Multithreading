# Updating Stellaris Multithreading to a new Stellaris build

Stellaris updates often. The extension checks the exact `stellaris.exe` it is loaded into, and on a build it does not
know it switches every feature off: the game runs normally, only without the speedup. This guide is how anyone, for
example someone who forked this repository, ports the extension to the new build. Most of the work is one command and a
review of what it reports.

[`VERSION_MAINTENANCE.md`](../VERSION_MAINTENANCE.md) holds the background: why addresses are never copied blindly, the
build-adapter design, and the record of every build ported so far.

## What never goes into the repository

The game's executable and its code belong to Paradox. The repository publishes what was learned about a build
(hashes, addresses, offsets, review decisions), never the game's bytes:

- `research/builds/<build id>/` is public: the manifest, the review, the port report and the recovery record.
- `research/private/` is git-ignored: executables, extracted routines, disassembly, routine diffs and fixtures. Every
  file in it is regenerated from the executables by the tools below, so a fresh clone does not need it.

A build id is the game version with underscores and the first 8 hex digits of the executable's SHA-256, for example
`4_6_1_9b78ebc2`.

## 1. Set up once

You need Windows 10 or 11 (64-bit), Git, Python 3.11 or later, PowerShell 7 (`pwsh`, which the porter's `--build` and
`--suite` call), and Stellaris from Steam. Then, from the repository:

```powershell
powershell -ExecutionPolicy Bypass -File tools\bootstrap.ps1
```

It creates `.venv` with the Python packages in `requirements.txt` (pefile, capstone, psutil, numpy) and downloads the
portable LLVM-MinGW compiler into `.tools\`. Nothing is installed system-wide.

## 2. Get both executables

The port compares the build the extension already supports (the *previous* build) with the new one.

- **The new executable** is the one Steam just installed: `<Steam library>\steamapps\common\Stellaris\stellaris.exe`.
- **The previous executable**, in this order:
  1. The extension's installer keeps a copy of every supported build it saw, in
     `Documents\Paradox Interactive\Stellaris\stellaris_mt_exe_archive\<build id>.exe`.
  2. Otherwise download it from Steam. Each `research/builds/<build id>/manifest.json` records the build's depot
     manifests under `executable.steam_depots`, for example
     `BuildID 26639410: 281991 4115377393055625901, 281992 8098094127569220956`. Open the Steam console
     (`steam://open/console` in a browser or the Run dialog) and type, for the depot that holds the executable:

     ```text
     download_depot 281990 281991 4115377393055625901
     ```

     Steam prints the folder it downloaded into; `stellaris.exe` is there. Check its SHA-256 against the manifest's
     `executable.sha256` before you use it (`Get-FileHash stellaris.exe`). Download the build's other depot the same
     way if `common\defines` is not already in that folder, and copy `common\defines` beside that `stellaris.exe`: one feature's test data is read from the
     game's defines file.

Put the previous executable anywhere outside the repository, or in `research\private\<previous build id>\exe\`, which
git ignores. Steam's `logs\content_log.txt` lists the depot manifests of every update ("finished update ... mounted
depots"): record the new build's line, because you will need it the next time the game updates.

## 3. Port in one command

The game is never started by any of this.

```powershell
.\.venv\Scripts\python.exe tools\port_new_build.py `
    --new-exe '<Steam library>\steamapps\common\Stellaris\stellaris.exe' `
    --version 4.6.2 --label 'Corona Borealis v4.6.2 (abcd)' `
    --old-build 4_6_1_9b78ebc2 --old-exe '<path to the previous stellaris.exe>' `
    --depots 'BuildID <n>: 281991 <manifest>, 281992 <manifest>' `
    --checks --fixtures
```

- `--old-build` is the newest folder in `research\builds\`.
- `--label` is the version text the launcher shows (`launcher-settings.json` beside the game has it).
- `--checks` runs every feature tool's check and discovery mode; `--fixtures` extracts each feature's test fixtures
  from the new executable.

It maps every routine of the previous build onto the new one by its instruction shapes and writes:

| File | What it is |
|---|---|
| `research\builds\<new id>\manifest.json` | The draft manifest: every address translated and re-measured. |
| `research\builds\<new id>\port_report.md` | Per section and per feature: `unique`, `review` or `changed`. |
| `research\private\<new id>\routine_diffs.md` | The instruction diff of every routine that changed (private). |
| `research\private\<new id>\*_discovery.json`, fixtures | What each feature tool found and extracted (private). |
| `tests\ported_addresses.json` | Where each fixture test's addresses moved, for the suite. |

A feature that is not `unique` is off in the draft, with the reason. Run this first pass before you write a
`review.json`: the review can take facts from the discovery reports it leaves in `research\private\<new id>\`.

## 4. Review the report

Open `port_report.md`. Every `review` and `changed` entry needs a decision; `unique` entries need none. For each, read
its routine in `routine_diffs.md`. A changed stretch is one of:

- **a source line number** (an assertion's line moved): harmless;
- **an operand**: a moved field or constant. The porter updates it when the routine's own diff proves the move, and
  lists it otherwise;
- **real code**: read it against what the feature does. If the feature's contract no longer holds, leave the feature
  off and write down why.

Record each decision in `research\builds\<new id>\review.json` (the format is in `VERSION_MAINTENANCE.md`, step 3, and
`research\builds\4_6_1_9b78ebc2\review.json` is a complete example), then run the step 3 command again. The porter
applies the review on top of the draft. Repeat until every feature is decided.

**Never make a build work by adding its hash to a list or copying the old addresses.** A matching routine is a lead;
the review is what makes it safe.

## 5. Build and test

```powershell
.\.venv\Scripts\python.exe tools\port_new_build.py <the same arguments> --adapters --build --suite
```

or the steps by hand:

```powershell
.\.venv\Scripts\python.exe tools\generate_build_adapters.py
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -OutputDirectory build-merged -ReleaseBuildId <new id>
powershell -ExecutionPolicy Bypass -File tools\test.ps1 -BuildId <new id> -FixtureDirectory research\private\<new id> -BuildDirectory build-merged
powershell -ExecutionPolicy Bypass -File tools\test.ps1 -BuildId <previous id> -FixtureDirectory research\private\<previous id> -BuildDirectory build-merged
```

The suite must pass in full on the new build **and** on every build still supported. A suite reads each build's
fixtures from `research\private\<build id>\`. A fresh clone has none for the builds you did not port yourself, so
regenerate them once from that build's executable, in its game folder with `common\defines` beside it (the tool only
reads the public manifest):

```powershell
.\.venv\Scripts\python.exe tools\refresh_build_fixtures.py --build <previous id> --exe '<that build''s stellaris.exe>' --checks
```

Then point the suite at them: `tools\test.ps1 -BuildId <id> -FixtureDirectory research\private\<id> -BuildDirectory build-merged`.

## 6. Test in the game

Copy the three player files from `build-merged` (`winmm.dll`, `stellaris_mt.dll`, `stellaris_mt.ini`) next to
`stellaris.exe`, after backing up any you already have there. Then start the game normally:

1. Load a save (a copy, not an Ironman game you care about), unpause at the fastest speed, and let a few game months
   pass. Save, and load that save again.
2. `stellaris_mt.log` beside the game must end with `status 0 (ok)`, name the new build id, and list the features
   you expect on.
3. No new folder appears under `Documents\Paradox Interactive\Stellaris\crashes`.

To undo, close the game and delete the three files (or restore your backup).

## 7. Publish

1. Write `research\builds\<new id>\RECOVERY.md`: what changed, what was reviewed, and what was left off and why. The
   4.6.1 record is an example.
2. Add the build to the baseline table in `VERSION_MAINTENANCE.md` and to the supported builds in `README.md`, add a
   `CHANGELOG.md` entry, and bump `VERSION` (a new game build is a patch or minor version).
3. Check that nothing private is staged: `git status` must not list `research\private\`, any `.exe`, or any extracted
   `.bin`.
4. Commit and push. Make the release folder with
   `tools\package_release.ps1 -BuildDirectory build-merged -BuildId <new id>` (it refuses a build without a passing
   suite record) and attach its files to a GitHub release named for every game version it supports, for example
   "Stellaris Multithreading 1.2 for Stellaris 4.6.0, 4.6.1 and 4.6.2".

## When the port is not routine

A hotfix usually shifts routines without changing them, and the porter carries nearly everything. A larger update can
change a data layout or rewrite a routine. Then the report shows `changed` entries across several features. Each
feature's tool in `tools\` has a docstring explaining what it looks for, and `research\builds\<id>\RECOVERY.md` of an
earlier build shows how a feature was first found. Leaving a feature off for a build is always safe: the extension
runs the rest.
