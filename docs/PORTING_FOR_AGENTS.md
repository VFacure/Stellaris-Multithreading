# Porting brief for coding agents

The project: https://github.com/VFacure/Stellaris-Multithreading. If you were handed only this page, clone it first.

You are porting Stellaris Multithreading to a Stellaris executable it does not support yet, for a person who wants to
open a pull request with the result. Read this whole page before you run anything. Then follow
[`NEW_GAME_BUILD.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/NEW_GAME_BUILD.md) (the order of work) and [`UPDATING.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md) (each step's detail).
Those two pages are the method. This page is the rules and the proof.

## What the project is

A DLL that loads with the game and changes the game's own code in memory: hooks, patched instructions and work moved
to other threads, in about 80 places. Every one of them is keyed to the exact `stellaris.exe` by its SHA-256. On an
executable it does not know, the extension looks for the stable set's routines by their exact bytes (self-location: the
same code, only moved) and starts only if it finds every one; otherwise it starts nothing and shows one warning. A port
re-finds every engine routine the extension touches in the new executable, proves each patch is still exact there, and
records the proof in `research/builds/<build id>/`. The executable on disk is never changed.

## The rules

1. **Exact, or off.** Every patch must leave the game exactly as the engine's own code would: the same results, the
   same registers and memory where the engine's code goes on to read them. The few features that change how often the
   AI thinks have their own written contract, and the contract must still hold on the new build. A routine whose bytes
   match is a lead, not a proof.
   - Never add a hash to a list.
   - Never copy addresses or offsets from another build.
   - Never loosen a check.
   - Never edit a test's expectation to make it pass.
2. **All or nothing.** The extension starts its whole stable set, or none of it. If you cannot prove a feature on the
   new build, leave it off for that build: its state `disabled`, the reason in `review.json`, and it is not in that
   build's `stable` list. Say so in the pull request. A smaller proven set is fine; an unproven feature is not.
   Leaving a feature off also means removing its own sections from the manifest and leaving off every feature that
   needs it: the adapter generator refuses anything else. `tools\port.py` does both for you, by the generator's own
   rules. By hand, the generator names one at a time (`… present while … is not qualified`, or `<feature>: needs …`);
   fix that one and run it again.
3. **Never commit the game.** No `.exe`, `.dll` or `.bin` file, no extracted bytes or disassembly, nothing under
   `research/private/`, no save. The game belongs to Paradox. The repository holds only what was learned about a build:
   hashes, addresses, offsets and review decisions.
4. **Change only the port.** Leave alone:
   - how features behave and what the tests mean;
   - every other build's manifest;
   - `VERSION`, and the version numbers in `CHANGELOG.md` (the maintainers set those);
   - every file marked generated, except by running its generator.
   If a tool refuses because the update moved a field, the fix can touch that feature's source. Then stop and explain
   it in the pull request.
5. **Do not start the game.** The in-game test is the person's. Ask them to run it (step 7 below) and to give you the
   two files it writes. Run every other command without opening a window.
6. **Stop and ask the person when:**
   - a routine's code really changed (not only moved);
   - a tool refuses and you cannot tell why from its message and docstring;
   - the suite fails in a test your port did not touch;
   - you are about to leave a feature off.
   Write down what you found. A clear "I could not prove X because Y" is a good result.

## The steps

Run each from the repository root, in PowerShell 7. The commands are in [`UPDATING.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md).
Run every Python tool with the repository's own Python, `.\.venv\Scripts\python.exe tools\<tool>.py`: a bare
`tools\<tool>.py` runs whatever Windows opens `.py` files with.

1. **Set up:** `tools\bootstrap.ps1` (the compiler and a Python environment, inside the repository).
2. **Triage:** `tools\port_triage.py --new-exe <path> --old-exe <the previous executable>` (step 3 gets it). It
   writes nothing, and tells you how big the port is. Without `--old-exe` it shows 0 routines in place for every
   feature.
3. **Get the previous executable**, the newest build in `research\builds\`. The ways to get it are in
   [`UPDATING.md`, step 2](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md#2-get-both-executables). Check its SHA-256 against that build's manifest.
4. **Port:** `tools\port_new_build.py ... --checks --fixtures`
   ([`UPDATING.md`, step 3](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md#3-port-in-one-command)). It writes the draft manifest and `port_report.md`, in about
   20 minutes, and prints nothing until it ends when its output is redirected.
5. **Review** every row of `port_report.md` that is not `unique`
   ([`UPDATING.md`, step 4](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md#4-review-the-report)):
   - read the routine's diff in `research\private\<new id>\routine_diffs.md`;
   - run the feature's own tool: its check mode, then its write mode, where it has them (its docstring says; some
     tools only discover, and some sections are written by hand);
   - record the decision in `research\builds\<new id>\review.json`, then run step 4 again.
   Repeat until every feature is decided.
6. **Regenerate, build and test:**
   - run `tools\generate_build_adapters.py` and `tools\features_table.py`;
   - run `tools\build.ps1`;
   - copy the new `stellaris.exe`, unchanged, into `research\private\<new id>\exe\` (git ignores it): the suite's
     whole-start test maps it;
   - run `tools\test.ps1` for the new build only, with its fixtures
     ([`UPDATING.md`, step 5](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md#5-build-and-test)). The maintainers run the other builds;
   - add the build's `stable` list to its manifest (the previous build's list, less any feature left off), then
     regenerate and build again.
7. **The person's in-game test** ([`UPDATING.md`, step 6](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md#6-test-in-the-game)). They copy the three files
   from the build folder (`winmm.dll`, `stellaris_mt.dll` and `stellaris_mt.ini`) beside their `stellaris.exe`, load a
   copy of a save, and let a few game months pass. Then they
   save and load that save again, and give you `stellaris_mt.log` and `stellaris_mt_start.txt` from the game folder.
8. **Write `research\builds\<new id>\RECOVERY.md`**: what changed, what you reviewed, and what you left off and why. The
   4.6.1 record is an example.
9. **Open the pull request** with the template's checklist filled in (below).

A one-command porter, `tools\port.py`, does steps 3 and 4 for you, and needs only the new executable. Run it
in their place:

```powershell
.\.venv\Scripts\python.exe tools\port.py '<path to stellaris.exe>' [--old-exe '<previous build's stellaris.exe>']
```

- It reads the game's version from `launcher-settings.json` beside the executable; pass `--version` if that file is
  missing.
- It needs only the new executable: without the previous one it ports the stable set by self-location. With the
  previous one (`--old-exe`, or the loader's archived copy) it also ports the other features, and cross-checks every
  stable value.
- It writes `research\builds\<new id>\manifest.json`, `PORT_REPORT.md` beside it (attach it to the pull request), the
  regenerated adapters, the fixtures into `research\private\<new id>\`, and, with the previous executable,
  `tests\ported_addresses.json`. It never copies the executable, never writes outside the repository, never starts the
  game, and downloads nothing.
- A feature it cannot port is left off: `disabled`, with the reason, and out of the `stable` list. So is every feature
  that needs it or whose tool reads its sections, and the manifest keeps only the sections and routines that the
  features it keeps read, so the adapter generator accepts it. The report lists what was left off and why. The whole
  draft, every section before anything is left off, is `research\private\<new id>\draft_manifest.json`: give it to a
  feature tool as `--manifest` while you review.
- It reads `research\builds\<new id>\review.json` when there is one, and applies it before anything is left off: a
  feature the review qualifies counts as reviewed, and one it disables stays off with its note as the reason. Run it
  again after each decision: it knows its own port by `PORT_REPORT.md` and ports again, where a build in the
  repository that it did not port is left alone.
- It exits 0 when every stable feature is ported or reviewed and every fixture was written; 2 when some features are
  left off, or a fixture tool failed (the report's Fixtures table says which); and 1 on an error. Each feature that
  needs review is a NEEDS REVIEW row in the report, with the new code beside the reviewed code when the previous
  executable is at hand. It takes about 10 minutes with only the new executable, and about 15 with the previous
  one, the fixtures included.
- If the generator still refuses the manifest (exit 1, the message at the end of the report), stop, and open the pull
  request as a draft with `PORT_REPORT.md`.
- `tools\port_new_build.py` writes `port_report.md` into the same folder, which on Windows is the same file as
  `PORT_REPORT.md`, and replaces the manifest. Use one porter, not both.

Then review each NEEDS REVIEW feature as in step 5, with the report's code listings for the diff, and run
`tools\port.py` again after each decision in place of step 4. When none is left, write the build's self-location plan
(`tools\self_locate.py plan --build <new id> --exe <path>`, step 7b of `docs/dev/NEW_GAME_BUILD.md`), and go on from
step 6. The rules and the proof on this page do not change.

## What counts as proof

The pull request is ready when every line holds:

- every feature in the new build's `stable` list is `unique` in `port_report.md` (or ported in `PORT_REPORT.md`, when
  `tools\port.py` made the port), or its decision in `review.json` names the evidence (the diff lines and what its
  tool's check said); the generator refuses a `stable` list that names a feature left off;
- every feature tool passes its check mode on the new manifest (`--checks` in step 4);
- the suite passes on the new build, and its summary line says so;
- the whole-start test (`tests/start_all_test.cpp`, in the suite) starts the stable set together on the new
  executable;
- the person's game test: the `extension:` line of `stellaris_mt.log` says `status 0 (ok)`, `stellaris_mt_start.txt`
  names the new build with every feature injected, a save loads again, and no new folder appeared under
  `Documents\Paradox Interactive\Stellaris\crashes`;
- `git status` lists nothing under `research/private/`, and no `.exe`, `.dll` or `.bin`.

## What the pull request contains

- `research/builds/<new id>/`: `manifest.json` (with its `stable` list), `review.json`, the port report (one
  porter's: `PORT_REPORT.md` from `tools\port.py`, or `port_report.md` and `port_report.json` from
  `tools\port_new_build.py`) and `RECOVERY.md`;
- `tests/ported_addresses.json`, and the regenerated `src/adapters/` and `FEATURES.md`;
- a source change only where a tool required one, each explained;
- in the description: the game version and the executable's SHA-256, the features left off and why, the suite's
  summary line, and the two files from the game test (`stellaris_mt_start.txt` and `stellaris_mt.log`) attached.

## What happens next

The maintainers run the port again on the same executable (Steam keeps every version's files), rerun every tool and
the suites, test in the game and run the benchmark. Your build joins the stable release only after that. Questions go
in the pull request.
