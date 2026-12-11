<!-- A port to a new Stellaris version? Keep this checklist and fill it in. Anything else: say what it fixes and how
you tested it, and delete the checklist. The rules are in CONTRIBUTING.md and docs/PORTING_FOR_AGENTS.md. -->

## Port to Stellaris <version>

- Which AI agent made this port (required: the agent and its model):
- Store and platform (Steam, GOG, Microsoft Store or Game Pass; Windows, Mac or Linux):
- Game version (the launcher's text):
- `stellaris.exe` SHA-256:
- Build id (`<version>_<first 8 hex of the hash>`):

### Proof

- [ ] Every feature in the new build's `stable` list is `unique` in the port report (ported, in `PORT_REPORT.md`), or
      `review.json` records why it is safe (the diff lines, and what its tool's check said).
- [ ] Every feature tool passes its check mode on the new manifest (`--checks`).
- [ ] The suite passes on the new build. Its summary line:
- [ ] The whole-start test started the stable set together on this executable.
- [ ] In the game: the `extension:` line of `stellaris_mt.log` says `status 0 (ok)`, `stellaris_mt_start.txt` names
      this build with every feature injected, a save loads again, and no new crash folder appeared. Both files are
      attached.
- [ ] `RECOVERY.md` says what changed, what was reviewed, and what was left off and why.

### Left off on this build

<!-- Every feature that is not in the new build's stable list, and why. "None" if none. -->

### A build we cannot get ourselves (another store, Mac or Linux)

<!-- Only for such a build: a Steam build of the Windows game we verify ourselves. The row then joins the
supported-versions table marked "verified by contributor". -->

- [ ] The executable's SHA-256, its store and its platform are given above.
- [ ] `stellaris_mt_start.txt` from a real launch is attached: every feature located and injected, and the status ok.

### Never in this pull request

- [ ] No `.exe`, `.dll` or `.bin` file, no extracted game bytes, nothing under `research/private/`, no save.
- [ ] No other build's manifest changed, no feature's behaviour changed, no test's expectation changed.
- [ ] Generated files (`src/adapters/`, `FEATURES.md`) come from their generators, not from hand edits.

<!-- We verify every port on that game version ourselves before it joins a release (CONTRIBUTING.md, How we accept a
port). -->
