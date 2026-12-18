# Versioning

Every build that reaches the game gets its own number, so no step of the work is lost between releases.

- Releases are numbered from `1.0`. Fixes and ports to new game builds are patch releases: `1.0.1`, `1.0.2` and so
  on. A new feature set would raise the minor number.
- Each build deployed for testing takes the next patch number, in the same commit:
  - set `VERSION` to the number (the loader prints it as `Stellaris Multithreading loader 1.0.N`);
  - push an annotated tag `v1.0.N` on that commit;
  - add one row to the table below.
- A build that fails its test keeps its number, and the fix takes a new number. Numbers are never reused.
- A release for players takes the last good patch number. When it's published, the older GitHub releases and their
  tags are deleted, so the page shows only the current one. Save each one's notes, asset hashes and tag commit under
  `research/private/` first ([`MAINTENANCE.md`](MAINTENANCE.md#how-to-cut-a-patch-release), step 6).

The bench is one game year (2368.03 to 2368.12) of the canon save, `BENCH_2368`, my late-game benchmark save, run at
the fastest speed and compared with vanilla on the same window. The commit is the one the version's tag marks.

| Version | Commit | What changed | Bench result (canon save, 1 year) |
|---|---|---|---|
| 1.0 | 5e2f780 | The first release: 82 features in one package for 4.6.1 and 4.6.0, with no settings file; a start report (file and console) at every start; on an unknown build the mod starts only when it finds every piece of code it needs, exactly as reviewed; `tools/port.py` ports to a new build; contributor guides, pull request checklist and issue forms | The same feature set, benched on the last development build (run P): 299.2 ms/day on BENCH_2368 (2.28x vanilla's 681.5), process CPU 455%; AI health equal to vanilla |
| 1.0.1 | this row's commit | Adds 4.6.2 (Corona Borealis v4.6.2, 9281): the same 82 features in one package for 4.6.2, 4.6.1 and 4.6.0 | Not benched again: the features are 1.0's |
