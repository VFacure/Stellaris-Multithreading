# Porting brief for coding agents

The project: https://github.com/VFacure/Stellaris-Multithreading. If you were handed only this page, clone it first.

You are porting Stellaris Multithreading to a Stellaris executable it does not support yet, for a person who wants to
open a pull request with the result. Read this whole page before you run anything. Then follow
[`NEW_GAME_BUILD.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/NEW_GAME_BUILD.md) (the order of work) and [`UPDATING.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/UPDATING.md) (each step's detail).
Those two pages are the method. This page is the rules and the proof.

## What the project is

A DLL that loads with the game and changes the game's own code in memory: hooks, patched instructions and work moved
to other threads, in about 80 places. Every one of them is keyed to the exact `stellaris.exe` by its SHA-256. On an
executable it does not know, the extension starts nothing and shows one warning. A port re-finds every engine routine
the extension touches in the new executable, proves each patch is still exact there, and records the proof in
`research/builds/<build id>/`. The executable on disk is never changed.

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

Run each from the repository root, in PowerShell 7. The commands are in [`UPDATING.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/UPDATING.md).

1. **Set up:** `tools\bootstrap.ps1` (the compiler and a Python environment, inside the repository).
2. **Triage:** `tools\port_triage.py --new-exe <path>`. It writes nothing, and tells you how big the port is.
3. **Get the previous executable**, the newest build in `research\builds\`. The ways to get it are in
   [`UPDATING.md`, step 2](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/UPDATING.md#2-get-both-executables). Check its SHA-256 against that build's manifest.
4. **Port:** `tools\port_new_build.py ... --checks --fixtures`
   ([`UPDATING.md`, step 3](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/UPDATING.md#3-port-in-one-command)). It writes the draft manifest and `port_report.md`.
5. **Review** every row of `port_report.md` that is not `unique`
   ([`UPDATING.md`, step 4](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/UPDATING.md#4-review-the-report)):
   - read the routine's diff in `research\private\<new id>\routine_diffs.md`;
   - run the feature's own tool in check mode, then write mode;
   - record the decision in `research\builds\<new id>\review.json`, then run step 4 again.
   Repeat until every feature is decided.
6. **Regenerate, build and test:**
   - run `tools\generate_build_adapters.py` and `tools\features_table.py`;
   - run `tools\build.ps1`;
   - copy the new `stellaris.exe`, unchanged, into `research\private\<new id>\exe\` (git ignores it): the suite's
     whole-start test maps it;
   - run `tools\test.ps1` for the new build only, with its fixtures
     ([`UPDATING.md`, step 5](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/UPDATING.md#5-build-and-test)). The maintainers run the other builds;
   - add the build's `stable` list to its manifest (the previous build's list, less any feature left off), then
     regenerate and build again.
7. **The person's in-game test** ([`UPDATING.md`, step 6](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/UPDATING.md#6-test-in-the-game)). They copy the three files
   from the build folder beside their `stellaris.exe`, load a copy of a save, and let a few game months pass. Then they
   save and load that save again, and give you `stellaris_mt.log` and `stellaris_mt_start.txt` from the game folder.
8. **Write `research\builds\<new id>\RECOVERY.md`**: what changed, what you reviewed, and what you left off and why. The
   4.6.1 record is an example.
9. **Open the pull request** with the template's checklist filled in (below).

A one-command porter, `tools\port.py <stellaris.exe>`, is being built. If the clone has it, run it in place of steps 3
to 5. It needs only the new executable, writes `research\builds\<new id>\PORT_REPORT.md` (attach it to the pull
request), and exits 0 when every stable feature is ported, or 2 when some need review (the report names them). Review
those as in step 5. The rules and the proof on this page do not change.

## What counts as proof

The pull request is ready when every line holds:

- every feature in the new build's `stable` list is `unique` in `port_report.md`, or its decision in `review.json`
  names the evidence (the diff lines and what its tool's check said);
- every feature tool passes its check mode on the new manifest (`--checks` in step 4);
- the suite passes on the new build, and its summary line says so;
- the whole-start test (`tests/start_all_test.cpp`, in the suite) starts the stable set together on the new
  executable;
- the person's game test: `stellaris_mt.log` ends with `status 0 (ok)` and names the new build, a save loads again,
  and no new folder appeared under `Documents\Paradox Interactive\Stellaris\crashes`;
- `git status` lists nothing under `research/private/`, and no `.exe`, `.dll` or `.bin`.

## What the pull request contains

- `research/builds/<new id>/`: `manifest.json` (with its `stable` list), `review.json`, `port_report.md`,
  `port_report.json` and `RECOVERY.md`;
- `tests/ported_addresses.json`, and the regenerated `src/adapters/` and `FEATURES.md`;
- a source change only where a tool required one, each explained;
- in the description: the game version and the executable's SHA-256, the features left off and why, the suite's
  summary line, and the two files from the game test (`stellaris_mt_start.txt` and `stellaris_mt.log`) attached.

## What happens next

The maintainers run the port again on the same executable (Steam keeps every version's files), rerun every tool and
the suites, test in the game and run the benchmark. Your build joins the stable release only after that. Questions go
in the pull request.
