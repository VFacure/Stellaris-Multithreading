<!-- Porting to a new Stellaris version? Fill in this checklist. Anything else: say what it fixes and how you tested it,
and delete the checklist. The rules are in CONTRIBUTING.md and docs/PORTING_FOR_AGENTS.md. -->

## Port to Stellaris <version>

- AI agent and model that made this port (required):
- Store and platform (Steam, GOG, Microsoft Store or Game Pass; Windows, Mac or Linux):
- Game version (as the launcher shows it):
- `stellaris.exe` SHA-256:
- Build id (`<version>_<first 8 hex of the hash>`):

### Proof

- [ ] Every feature in the build's `stable` list is ported in `PORT_REPORT.md` (or `unique` in `port_report.md`), or
      `review.json` says why it's safe: the diff lines and what its tool's check said.
- [ ] Every feature tool passes its check mode on the new manifest.
- [ ] The suite passes on the new build. Its summary line:
- [ ] The whole-start test started the stable set together on this executable.
- [ ] Game test: the `extension:` line of `stellaris_mt.log` says `status 0 (ok)`, `stellaris_mt_start.txt` names
      this build with every feature injected, a save loads again, and no new crash folder appeared. Both files
      attached.
- [ ] `RECOVERY.md` says what changed, what was reviewed, and what was left off and why.

### Left off on this build

<!-- Every feature that isn't in the new build's stable list, and why. "None" if none. -->

### Builds we can't get (other stores, Mac, Linux)

<!-- Skip this for a Steam build of the Windows game: we check those ourselves. These builds are listed as
"verified by contributor". -->

- [ ] The executable's SHA-256, store and platform are given above.
- [ ] `stellaris_mt_start.txt` from a real launch is attached, showing every feature located and injected and the
      status ok.

### Not in this pull request

- [ ] No `.exe`, `.dll` or `.bin` file, no extracted game bytes, nothing under `research/private/`, no save.
- [ ] No other build's manifest, feature behaviour or test expectation changed.
- [ ] Generated files (`src/adapters/`, `FEATURES.md`) come from their generators, not hand edits.
