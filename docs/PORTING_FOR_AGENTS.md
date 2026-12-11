# Porting brief for coding agents

The project: https://github.com/VFacure/Stellaris-Multithreading. If you were handed only this page, clone it first.

You're porting Stellaris Multithreading to a `stellaris.exe` it doesn't support yet, for a person who will open a pull
request. Read this whole page before you run anything. The full method is in
[`NEW_GAME_BUILD.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/NEW_GAME_BUILD.md) and
[`UPDATING.md`](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md).

## What the project is

A DLL that changes the game's code in memory in about 80 places, each keyed to the exact `stellaris.exe` by its
SHA-256. The features a release runs are its stable set. On an unknown executable the DLL looks for their routines by
exact bytes (self-location) and starts only if it finds them all. A port finds every routine in the new executable,
proves each patch is still exact there, and records the proof in `research/builds/<build id>/`. The executable on disk
is never changed.

## The rules

1. **Exact, or off.** Every patch must leave the game exactly as the engine's own code would, down to the registers
   and memory the engine reads next. The few features that change how often the AI thinks have a written contract,
   and it must still hold. Matching bytes are a lead, not a proof. Never add a hash to a list, copy addresses or
   offsets from another build, loosen a check, or edit a test's expectation to make it pass.
2. All or nothing. A feature you can't prove stays off for this build: state `disabled`, the reason in `review.json`,
   out of the `stable` list, and named in the pull request. A smaller proven set is fine. Its manifest sections, and
   every feature that needs it, go too. `tools\port.py` does that for you. By hand, the adapter generator names each
   problem in turn.
3. Never commit the game: no `.exe`, `.dll` or `.bin`, no extracted bytes or disassembly, nothing under
   `research/private/`, no save. The repo only holds hashes, addresses, offsets and review decisions.
4. Change only the port. Leave alone how features behave, what the tests mean, other builds' manifests, `VERSION`, the
   version numbers in `CHANGELOG.md`, and generated files (run their generators). If a tool refuses because the update
   moved a field, the fix may touch that feature's source: stop and explain it in the pull request.
5. Don't start the game. The in-game test is the person's (step 6). Never open a window.
6. Stop and ask the person when a routine's code really changed (not just moved), when a tool refuses and its message
   and docstring don't say why, when the suite fails in a test your port didn't touch, and before you leave a feature
   off. "I couldn't prove X because Y" is a good result.

## The steps

Work from the repo root in PowerShell 7. Run Python tools with `.\.venv\Scripts\python.exe tools\<tool>.py`, since a
bare `tools\<tool>.py` runs whatever Windows opens `.py` files with.

1. Set up: `tools\bootstrap.ps1`.
2. Port: `tools\port.py '<stellaris.exe>' [--old-exe '<previous stellaris.exe>']`.
   - It takes the version from `launcher-settings.json` beside the executable, or `--version`.
   - Alone, it ports the stable set by self-location. With the previous build's executable (`--old-exe`, or the
     loader's archived copy) it also ports the other features and cross-checks every stable value. That's the newest
     build in `research\builds\`, checked against its manifest's SHA-256
     ([how to get it](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md#2-get-both-executables)).
   - It writes `research\builds\<new id>\manifest.json` with its `stable` list, `PORT_REPORT.md` (attach it), the
     adapters, the fixtures in `research\private\<new id>\`, and with the previous executable
     `tests\ported_addresses.json`. It never copies the executable or writes outside the repo.
   - A feature it can't port is left off with its dependents, and the manifest keeps only what the rest read. The full
     draft is `research\private\<new id>\draft_manifest.json`, for a feature tool's `--manifest`.
   - Exit 0: every stable feature ported or reviewed. Exit 2: some left off, or a fixture tool failed (see the
     report's Fixtures table). Exit 1: an error. If the generator refused the manifest, stop and open a draft pull
     request with `PORT_REPORT.md`. A run takes 10 to 15 minutes.
3. Review each NEEDS REVIEW feature. Compare its new and reviewed code (side by side in the report when it had both
   executables), and run its tool's check mode, then its write mode, where it has them (see its docstring). Record
   the decision in `research\builds\<new id>\review.json` and run `tools\port.py` again: it applies the review and
   ports over its own earlier port. Repeat until nothing needs review.
4. Run `tools\generate_build_adapters.py` and `tools\features_table.py`, then `tools\build.ps1`.
5. Copy the new `stellaris.exe`, unchanged, into `research\private\<new id>\exe\` (git ignores it). Write the
   self-location plan with
   `tools\self_locate.py plan --build <new id> --exe research\private\<new id>\exe\stellaris.exe` and build again.
   Run `tools\test.ps1` for the new build only, with its fixtures
   ([commands](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md#5-build-and-test)).
6. The person's game test
   ([details](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md#6-test-in-the-game)):
   they copy `winmm.dll`, `stellaris_mt.dll` and `stellaris_mt.ini` from the build folder next to `stellaris.exe`, play
   a few game months on a copy of a save, save and load again, and give you `stellaris_mt.log` and
   `stellaris_mt_start.txt`.
7. Write `research\builds\<new id>\RECOVERY.md`: what changed, what you reviewed, what you left off and why. The 4.6.1
   record is an example.
8. Open the pull request with the template filled in.

The older porter, `tools\port_new_build.py`
([details](https://github.com/VFacure/Stellaris-Multithreading/blob/main/docs/dev/UPDATING.md#3-port-in-one-command)),
needs both executables and leaves the `stable` list to you. Use one porter, not both: on Windows its `port_report.md` is
the same file as `PORT_REPORT.md`, and it replaces the manifest.

## What counts as proof

- Every feature in the `stable` list is ported in `PORT_REPORT.md` (or `unique` in `port_report.md`), or its
  `review.json` decision names the evidence: the diff lines and what its tool's check said.
- Every feature tool passes its check mode on the new manifest.
- The suite passes on the new build, including the whole-start test (`tests/start_all_test.cpp`), which starts the
  stable set together on the new executable.
- The game test: `stellaris_mt.log`'s `extension:` line says `status 0 (ok)`, `stellaris_mt_start.txt` names the new
  build with every feature injected, the save loads again, and no new folder appeared under
  `Documents\Paradox Interactive\Stellaris\crashes`.
- `git status` shows nothing under `research/private/`, and no `.exe`, `.dll` or `.bin`.

## What the pull request contains

`research/builds/<new id>/` (the manifest, `review.json`, the port report and `RECOVERY.md`),
`tests/ported_addresses.json`, the regenerated `src/adapters/` and `FEATURES.md`, and any source change a tool required,
explained. The template's checklist covers the description, with the game test's two files attached.

## What happens next

The maintainers redo the port on the same executable (Steam keeps every version), rerun the tools and suites, test in
the game and run the benchmark before the build joins a release. A build they can't get is taken in good faith
([CONTRIBUTING.md](https://github.com/VFacure/Stellaris-Multithreading/blob/main/CONTRIBUTING.md#how-we-accept-a-port)).
Questions go in the pull request.
