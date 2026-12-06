<!-- A port to a new Stellaris version? Keep this checklist and fill it in. Anything else: say what it fixes and how
you tested it, and delete the checklist. The rules are in CONTRIBUTING.md and docs/PORTING_FOR_AGENTS.md. -->

## Port to Stellaris <version>

- Game version (the launcher's text):
- `stellaris.exe` SHA-256:
- Build id (`<version>_<first 8 hex of the hash>`):

### Proof

- [ ] Every feature in the new build's `stable` list is `unique` in the port report, or `review.json` records why it is
      safe (the diff lines, and what its tool's check said).
- [ ] Every feature tool passes its check mode on the new manifest (`--checks`).
- [ ] The suite passes on the new build. Its summary line:
- [ ] The whole-start test started the stable set together on this executable.
- [ ] In the game: `stellaris_mt.log` ends with `status 0 (ok)` and names this build, a save loads again, and no new
      crash folder appeared. `stellaris_mt_start.txt` and `stellaris_mt.log` are attached.
- [ ] `RECOVERY.md` says what changed, what was reviewed, and what was left off and why.

### Left off on this build

<!-- Every feature that is not in the new build's stable list, and why. "None" if none. -->

### Never in this pull request

- [ ] No `.exe`, `.dll` or `.bin` file, no extracted game bytes, nothing under `research/private/`, no save.
- [ ] No other build's manifest changed, no feature's behaviour changed, no test's expectation changed.
- [ ] Generated files (`src/adapters/`, `FEATURES.md`) come from their generators, not from hand edits.

<!-- We verify every port on that game version ourselves before it joins a release (CONTRIBUTING.md, How we accept a
port). -->
