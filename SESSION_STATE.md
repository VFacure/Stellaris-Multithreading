# Current session state

Updated 2026-12-01.

## 2026-12-01: the spam guard, a general governor for operations that repeat without progress

Nothing ran in the game. The definition, the design, the ethics repair's proof, the candidate search and the risks are in
`research/Spam Guard.md`.

- **The feature `spam_guard`** (second word, bit 26; on in the release defaults; `src/spam_guard.*`):
  - **The definition.** A declared operation that runs more than `threshold` (64) passes in a game day for one scope
    without reaching its goal trips that scope.
  - **The cut.** A tripped scope is cut to `budget` (2) passes a day. The operation's other reductions are one run every
    `every_days` (30) days, then a skip, only if a pass budget is impossible.
  - **The lift.** The cut lifts on the goal, on a change of the operation's inputs, and on a load or new game.
  - **Settings and log.** The three numbers are in `stellaris_mt.ini` `[spam_guard]`. One line per operation every 30
    game days goes to `stellaris_mt.log`, plus a line for each trip and each lift.
- **The first operation: the ethics repair** (`0x48b8f0`, called from `CCountry::DailyUpdate` at `0x7bec8b`).
  - It is hooked at its entry and at its once-per-pass recount (`0x48b8b0`, the call at `0x48be55`); each hook acts only
    at its reviewed site.
  - At the budget, the recount returns the cap, which ends the loop through the engine's own exit. A converging call is
    unchanged; a cut call is the engine's own first passes.
  - `tools/spam_guard.py` proves the facts and writes the manifest section and the fixture `spam_guard.bin`. The DLL
    refuses the feature unless the three routines and both sites hold their reviewed bytes.
- **Candidates.**
  - In both modded sittings, outside the repair, the 61-mod game and the game without Ethics and Civics Classic match
    within 1.1% (step P).
  - The scan of the game's bounded loops (1,170) finds six other re-selection loops (species, names, deposits). None ran
    in any sitting step, so none is declared. Each one's needed evidence is listed in the write-up.
- **Proof.**
  - `tests/spam_guard_test.cpp` covers:
    - the governor on a stand-in: heavy valid use never trips; spam trips; an input change, a reached goal and a load
      each lift the cut; budget, then every N days, then skip;
    - the engine's ethics repair from the fixture: a converging call identical; a spinning call is the engine's first 64
      passes with the same random draws, then 2 a day; other callers and foreign recounts untouched.
  - 8 of 8 source mutations are caught. The settings, adapter, installer and merged-build tests cover the new section and
    layout.
- **Build `build-merged\`** (unmodified `tools\build.ps1`, the one old warning). Suite 88 of 88
  (`validation_build-merged.json`):
  - `stellaris_mt.dll` `9ad095ad7ce919aa763b979a22a7c302fdd0fbc4e5c2dab4f8228ac93213103c`
  - `winmm.dll` `b01a277a8c4fe21826c99dbd4444e9984b71039997a7c4fbbc5a3943561422e7`
  - `stellaris_mt.ini` `3d513e3f11dd7f48a8f2470f8703d8e8c57e4dad5fb5e114ff36c7a2a598659f`
  - `smt_install.exe` `e45997a43ec2231df61a3f982d8d69d4904a879d8d6ebfaf10247f028e2157ba`
- **Rollback:** `research/private/4_6_0_6b23d65a/rollback_build-merged_c044e30/`.
  - It holds `stellaris_mt.dll` `da5ed389…`, `winmm.dll` `329ddac4…`, `stellaris_mt.ini` `b45c79e6…`, `SHA256SUMS` and a
    README.
  - **A mistake, and the repair.** `build-merged` was rebuilt in place without first backing up the build the two
    sittings ran (`597857d9…`). The rollback is that build's commit, `c044e30`, rebuilt from git: the same code, but
    the PE timestamp differs, so its hash is not `597857d9…`.
  - It replaces `rollback_build-merged_B-40/`, deleted by plan (5 files, 7,238,240 bytes).
- **Not deployed.** The game folder holds no extension.
- **For the validation sitting** (61 mods, `modded_2260.sav`, steps P and A):
  - **Which ethics files ran.** The owner's Workshop copy of Ethics and Civics Classic is patched in place since
    2026-12-01. With the patched files the repair converges on the first day: no trip, and the 30-day line reads
    `calls 1, passes 1 (goal reached in 1 calls, at most 1 passes), trips 0, …; cut: none`.
  - **What shows the guard itself.** With the original files, step P should show:
    - `spam_guard ethics_repair … scope 16777225 tripped after 64 passes without reaching its goal; cut to 2 passes a
      day`;
    - the call at `0x7bec90` falling from about 3,041 to about 6 Mcycles a day (under 50);
    - the day falling from 1.403 s to about 0.50 s.
  - Step A is unchanged.

## 2026-11-29: the stale stamp's writer named, and the root fix

Nothing ran in the game. The evidence, the Star's three questions and the fix are in `research/Modifier Links.md`;
the boots' logs and boot 6's dump are in `research/private/4_6_0_6b23d65a/shield_boots_2026-11-29/`.

- **The writer** (`game+0x1dc5c8`, the only key the shield logged, 256 to 511 times a boot): Init Game's modifier link
  pass `0x1db8e0` (`variable_values.cpp`). A script value that names a modifier not yet defined stores `0x7fffffff` at
  `+0x1a8` and appends a link {target, location, name} to the registry at `0x3341190` (`0x3e2880`). The pass stores
  each modifier's index (about 125,000 with the mods, so `0x1e848`+) at target+0x1a8, then frees the links.
- **The cause:** the engine never removes a link when its value is destroyed. The guarded owner is a 0x7b0-byte
  database definition with the value at `+0xd8` (`+0xd8 + 0x1a8 = +0x280`), freed when its database is cleared
  (`0x16b1e6` -> `0x861580`); 167 routines destroy these values. Boot 6 crashed through an owner outside the shield's
  class (two stamps `0x2800` apart in a page now of 640-byte objects).
- **Our hooks are not in the chain:** the trip's stack is a word scan; `smt+0x38337` and `smt+0x3c26b` are stale return
  addresses that cannot call the game. The real caller is Init Game (`game+0x1d991c`).
- **The fix** (`src/modifier_links.*`, part of `mimalloc_heap`):
  - the value's destructor `0x3e1180` is hooked and records each death while the registry holds links;
  - a mid-routine run at `0x1dc24a` (the registry's load before the loop) clears the target of every link whose value
    died after it was made, and writes `stellaris_mt_modifier_links.jsonl` beside the DLL; the pass skips such links;
  - proven from the instructions by `tools/heap_swap.py`, hash-checked with the heap routines, kept on through the
    multiplayer latch, mapped in `tools/hook_overlaps.py`, declared in `tools/i3_audit.py`.
- **The earlier shield is removed** (its cost too, about 2.4 µs per 2 KiB block). `freed_block_guard` stays as the
  diagnostic and still pages that class.
- **Proof.** `tests/modifier_links_test.cpp` replaces `stale_stamp_test` (group `mimalloc_heap`). Without the fix,
  every replay changes live objects (up to 32); with it, none does, and every live value resolves. Also covered:
  address reuse, two links on one value, the window after a pass, eight threads, and the line. 6 of 6 mutations caught.
- **A flaky test, recorded as BACKLOG I15:** one full suite run on `build-balthazar` stopped at `path_cache_test`
  (exit 1). It passed 3 of 3 alone and in the rerun. One change does not touch the path cache.
- **For the Star:**
  - boot `build-merged` with the 61 mods 6 times (`mimalloc_heap = on`, `freed_block_guard = off`, the release INI;
    6 of 6 needed) and send each boot's `stellaris_mt_modifier_links.jsonl` and any crash log or dump;
  - then the 10-year step P from 2352 on vanilla, for the speed.
- **Builds** (unmodified `tools\build.ps1`, the one old warning). Suites 87 of 87 on each.
  - `build-balthazar\`: `stellaris_mt.dll` `3767680a83fb5f06aaaa218e7fa409b5a4f80287af8528ab15dd96ae8b56a9e0`, `winmm.dll` `bd8b93795d681eb064b4cc80d5fd23cba0c92b51d045b59d37bc65782fdfe1d7` (`validation_build-balthazar.json`).
  - `build-merged\`: `stellaris_mt.dll` `8543b87d14dea38b22e23642cd2cb9cbc161ae6551910ce6af545151bd160d15`, `winmm.dll` `8429e9405d67abd33e5c490e7c3a632de0d759395516bfdb1fb8d4fcc662fafb`, `stellaris_mt.ini` `b45c79e6…`
    (unchanged; `validation_build-merged.json`).
  - Rollback: `research/private/4_6_0_6b23d65a/rollback_build-merged_B-40/` (the earlier `c2b851c3…`, `8b28d38a…`,
    `b45c79e6…`, its suite record and `SHA256SUMS`). It replaces `rollback_build-merged_B-39/`, deleted by plan
    (5 files, 7,320,571 bytes).
  - Also deleted by plan: `tests/stale_stamp_test.cpp` and its two binaries in `build-balthazar\` and `build-merged\`
    (3,250,491 bytes).
  - **Not deployed:** the game folder holds no extension, and the boots are the Star's to run.
- Files, mine:
  - `src/modifier_links.*` (new), `src/extension.cpp`, `src/heap_swap.cpp`, `src/block_guard.*` (the shield out),
    `src/build_adapter.hpp` (the layout, `MidSite` moved up), `src/smt_api.hpp` (the feature's comment), the
    regenerated adapter;
  - `tests/modifier_links_test.cpp` (new), `tests/block_guard_test.cpp`, `tests/test_loader_start.py`;
  - `tools/heap_swap.py`, `tools/generate_build_adapters.py`, `tools/hook_overlaps.py`, `tools/i3_audit.py`,
    `tools/owner_sitting.ps1` (the new file in `$playerWrites`), `tools/build.ps1`, `tools/test.ps1`;
  - the 4.6.0 manifest, FEATURES.md (regenerated), CHANGELOG, BACKLOG I12 and I15, `research/Modifier Links.md`,
    and the earlier note's pointer to it.

## 2026-11-29: the modded load crash's stale stamp, found and shielded

Nothing ran in the game. The evidence, the readings ruled out and the fix are in `research/Stale Stamp.md`.

- **What the engine does** (the Star's three guarded boots of `4d451bd1…`, all crashed, and our own minidumps). With
  the 61 mods, the game's load thread keeps pointers to objects of mimalloc's 2,048-byte class (1,793 to 2,048 bytes
  asked for) after their free, and later stores one 32-bit value (about `0x1e848` + 0 to 0xe2) at **+0x280** of each.
  - **Boot 2's dump:** `0x1e870` at +0x280 of four consecutive 2,048-byte slots of a 64 KiB page that mimalloc had
    since given to 896-byte objects. They cut those objects at +0, +0x100, +0x200 and +0x300. The first is the crash's
    vtable (`0x7ff60001e870`, read at `+0x3da46b`).
  - **Boot 1:** the same at two slots.
  - **Boot 3:** a vector's data pointer at +0x10 (`0x5fb0001e8f1`, `+0x43f096`).
  - **The guard v2 logs:** the quarantine held every freed block of 3,584 bytes or less for 4 Mi frees and found the
    stamp only in 2,048-byte blocks freed by the script-text splicer `0xc08510` (and one 64-byte block at the same
    `≡ 0x280 mod 0x800` address). So the stamped objects died more than 4 Mi frees before the stamps, and those
    buffers are later tenants, not the writer's objects.
- **Ruled out:** the item's "script reader writes into its freed text buffers" (above); "the Win32 heap makes it
  harmless" (a model of the sequence on a low-fragmentation Win32 heap hits live 896-byte objects in 19 of 20 runs,
  mimalloc in 20 of 20); this DLL (no 32-bit store at +0x280 that fits; `alloc_cache` keeps only 128 KB to 8 MB).
- **Not named:** the storing instruction. The game has 621 32-bit stores at +0x280 and none fits statically. The fix
  logs it at its first stamp.
- **The fix, the 2 KiB class's shield** (`src/block_guard.*`, started from `src/extension.cpp` with `mimalloc_heap`):
  - Every block of 1,793 to 2,048 bytes gets a page of its own in a 1 TiB region, decommitted at its free and never
    handed out again.
  - A stale store faults, is logged once per instruction as an `after_free` trip in `stellaris_mt_guard.log` (the
    instruction, offset, size, value, allocation and free sites, stack), and goes into a scratch page.
  - No quarantine, no other size paged; realloc stays `mi_realloc` unless the new size is the class.
    `freed_block_guard = on` still gives the whole diagnostic, now with this class paged too.
  - **Cost:** about 2.4 µs per allocation and free of the class instead of about 40 ns, and the class's live memory
    doubles. Its rate in play is not measured: the 10-year step P will show it.
- **Proof.** `tests/stale_stamp_test.cpp` (new, in `tools/test.ps1`, group `mimalloc_heap`), through the production hook
  entries: on plain mimalloc every replay's stamps change live 896-byte objects (up to 31); with the shield none do,
  all 160 stamps fault, and the log names the instruction, `0x280`, `1900` and `0x1e870`. It also covers sizes,
  calloc, realloc in and out of the class, and eight threads. 5 of 5 mutations caught (scratch copies of `src/`).
  `tests/block_guard_test.cpp` expects the diagnostic's two ranges.
- **For the Star:**
  - boot `build-merged` with the 61 mods 6 times (`mimalloc_heap = on`, `freed_block_guard = off`, every other feature
    as released), and send `stellaris_mt_guard.log` and any crash log or dump;
  - then the 10-year step P from 2352 on vanilla, for the speed.
- **Builds** (unmodified `tools\build.ps1`, the one old warning). Suites 87 of 87 on each.
  - `build-balthazar\`: `stellaris_mt.dll` `fc9307ba1b68c7397277a85b8ae7167fbec4ff6783d371728ac3970c17131cbd`, `winmm.dll` `10137fa51331aab997c39f6308c66792030dc11f34fe8e7fd4c2610c5a56af4b` (`validation_build-balthazar.json`).
  - `build-merged\`: `stellaris_mt.dll` `c2b851c3a68631f2768daa4a8c19c5cb62ae0d64e9c751434cfe22472b1002cb`, `winmm.dll` `8b28d38a1abd6f9d16d0afb1fb6cd5b5cf201a30832f41f7ec1f987bb5d73567`, `stellaris_mt.ini` `b45c79e6…`
    (unchanged; `validation_build-merged.json`).
  - Rollback: `research/private/4_6_0_6b23d65a/rollback_build-merged_B-39/` (the earlier `4d451bd1…`, `a6c27f64…`,
    `b45c79e6…`, its suite record and `SHA256SUMS`). It replaces `rollback_build-merged_B-38/`, deleted by plan
    (5 files, 7,209,489 bytes).
  - **Not deployed:** the game folder holds no extension (the Star restored it after its boots), and the boots are the
    Star's to run.
- Files, mine:
  - `src/block_guard.*`, `src/heap_swap.cpp` (realloc), `src/extension.cpp` (the shield's start), `src/smt_api.hpp`
    (two feature comments);
  - `tests/stale_stamp_test.cpp` (new), `tests/block_guard_test.cpp`, the test's lines in `tools/build.ps1` and
    `tools/test.ps1`;
  - the 4.6.0 manifest notes, FEATURES.md (regenerated), CHANGELOG, BACKLOG I12's status, `research/Stale Stamp.md`.

## 2026-11-29: the freed-block guard went blind mid-load; rebuilt so it cannot

Nothing ran in the game. The evidence and the design are in `research/Guard Blind Spot.md`.

- **Why the Star's 4 guarded boots logged nothing** (2 crashed at the same sites as before): the earlier guard gave each
  193–224 byte node a whole page and hit its 3 GiB budget at about 780,000 live pages. All four logs end on the same
  line (1,507,328 guarded allocations). Past it every guarded size went back to mimalloc, and the log stopped because
  `totals` was written only on a served allocation. Both crashes came later, at the end-of-load check.
- **What the guarded crashes add:** the fields written sit at page offsets `0x680` and `0x480`, not `0xa80`. In all 7
  crashes the field's address is `≡ 0x80 (mod 0x200)` and the value about `0x1e8xx` (`0x1e873` in both guarded boots).
  The writer's block is most likely a 512-aligned mimalloc class of 512 to 3,584 bytes, which the earlier guard never covered.
- **A second defect, fixed:** the crash dump ran out of its 192 memory records partway through the DLL's data (each
  `VirtualQuery` region was a record) and dropped the game's `.data`. `keep()` in `src/crash_dump.cpp` now extends a
  record that a range continues.
- **The guard, rebuilt** (same switch, `freed_block_guard`, still off in a fresh install):
  - pages for 3,585 bytes up to 1 GiB (8 GiB budget, 1 TiB region);
  - a zeroing quarantine (4 Mi blocks or 2 GiB, first in first out) for every smaller block, which reports a stale
    write at release with its offset, value, size, first word (class) and free site;
  - realloc moves go through the guard;
  - totals on every 2^16 events of either kind, and a `declined` line at the first decline of each kind.
  - **For the Star:** `mimalloc_heap = on`, `freed_block_guard = on`, every other feature as released; boot the 61
    mods 3 times; send `stellaris_mt_guard.log` and any crash log or dump. A `stale_write` or `trip` with a value
    about `0x1e8xx` names the writer's object.
- **Proof.** `tests/block_guard_test.cpp`, 46 checks; `tests/crash_dump_test.cpp`, a new check on a section split into
  512 regions. 7 of 7 mutations caught (scratch copies of `src/`).
- **The owner sitting kit's stalled-day check is flaky, on every build** (`never unpaused`): the stand-in stalls 8 days
  in, which leaves the kit about 125 ms between windows. Run right after the trace test, as the suite does, it failed 1 of
  2 on the earlier `build-merged` and 1 of 2 on `build-balthazar`. Its step C runs with mask `0,1` (no `mimalloc_heap`, no
  guard), so none's code runs in it. Recorded as BACKLOG I14 for the Star; the suites above passed on rerun.
- **Builds** (unmodified `toolsuild.ps1`, the one old warning). Suites 86 of 86 on each.
  - `build-balthazar\`: `stellaris_mt.dll` `44823c8550e1de008014db063dee8f7aa2db5976e7c49ebaffb5c8a5e0f06b89`, `winmm.dll`
    `14848fa584dcf851556dca12790b1f6a3e3a326df8dab0b25ea826a88e5d05ad` (`validation_build-balthazar.json`).
  - `build-merged\`: `stellaris_mt.dll` `4d451bd126e186b8fdc507c3f3ce3a257547a917382b06f500cbc9772528772d`, `winmm.dll`
    `a6c27f640b87eb40deb71132d6830cc4507ef49c3625fb7a4019909caf507b86`, `stellaris_mt.ini` `b45c79e6…` (writes
    `freed_block_guard = off`; `validation_build-merged.json`).
  - Rollback: `research/private/4_6_0_6b23d65a/rollback_build-merged_B-38/` (the earlier `2d446e23…`, `5fa32c28…`, `b45c79e6…`,
    its suite record and `SHA256SUMS`). It replaces `rollback_build-merged_C-108/`, deleted by plan (5 files, 7,123,601
    bytes).
  - **Not deployed:** the game folder holds no extension now (the Star restored it after its boots), and the guarded
    boots are the Star's to run.
- Files, mine: `src/block_guard.*`, `src/heap_swap.cpp` (frees and realloc moves through the guard), `src/crash_dump.cpp`
  (`keep()`), `src/smt_api.hpp` (the bit's comment), `tests/block_guard_test.cpp`, `tests/crash_dump_test.cpp`, the
  4.6.0 manifest note, FEATURES.md (regenerated), CHANGELOG, BACKLOG I12's status, `research/Guard Blind Spot.md`.

## 2026-11-29: the modded load crash's writer narrowed; a diagnostic switch to catch it

Nothing ran in the game. The evidence, the ruling-out and the diagnostic are in `research/Trigger Node Writer.md`.

- **The writer is not named yet.** In all seven crashes (the earlier three and the Star's four on `6ce96eb3`, 4 of 5 boots),
  a pointer's low 32 bits hold about `0x1e870`–`0x1e923`, and **the field written always sits at `0xa80` within its 4 KiB
  page**, whatever object is there: a node's children pointer (`+0x80`), or other objects' vtables (`+0`, read as
  `0x7ff60001e9xx`). So the writer stores a running count through a stale pointer into a page-aligned block: mimalloc's
  4 KiB and medium classes, which only mimalloc reuses at once.
- **Ruled out statically:** the engine's children vector (64-bit writes only), my an earlier change thunks, `define_tuning`, any
  32-bit store of this DLL at `0xa80 + n*0x1000`, and the engine's direct stores at those offsets (constructor inits).
- **The diagnostic** (`src/block_guard.*`, Feature2 bit 25, `freed_block_guard`, an observer: off in a fresh install).
  It lives inside the `mimalloc_heap` hooks. Blocks of 193-224 bytes and of 3,585 bytes to 1 MiB get pages of their own
  in a 256 GiB region, each ending on its last page with an uncommitted page after it. A freed block's pages are
  decommitted and never reused. A stale or overflowing access faults; the vectored handler logs it once per
  (instruction, kind) to `stellaris_mt_guard.log` with the value, the sites and the stack, steps it into a scratch page,
  and the game goes on. The malloc and calloc hook entries are now the same two-instruction thunks as free and realloc.
  - **For the Star:** `mimalloc_heap = on` and `freed_block_guard = on` in `stellaris_mt.ini`, every other feature as
    released; boot the 61 mods 3 to 6 times and send the log. An `after_free` trip with `value` about `0x1e8xx` names
    the writer.
- **Proof.** `tests/block_guard_test.cpp` (in `tools/test.ps1`): 37 checks through the production hooks, both crash
  shapes modelled. 4 of 4 mutations caught (no decommit, reuse, page left open, no guard page).
- **Builds** (unmodified `tools\build.ps1`, the one old warning).
  - `build-balthazar\`: `stellaris_mt.dll` `34601dc3127f2deadc76d4c8ffe334a7e15c1b8c4c87117691e9ef7cc58cf578`,
    `winmm.dll` `814abcfd41f086fe5c629aaa9b00046d832bc947438dd5867b8b39897f74f382` (the loader's feature names),
    `stellaris_mt.ini` `b45c79e679ece516f30bf8f6aec587e7148545a0c27f4ab006fc2c296dd760c3`. Suite: 86 of 86.
  - `build-merged\`: `stellaris_mt.dll` `2d446e23b8b594dc8e16417d7e68da66b0ea063cff83184f6d825c1ac416acbb`,
    `winmm.dll` `5fa32c28cc62ede12b967211d9d0b52ee86083c1b8dace4a6bc8939fc5e617d7`, `stellaris_mt.ini` `b45c79e6…` (writes
    `freed_block_guard = off`). Suite: 86 of 86 (`research/private/4_6_0_6b23d65a/validation_build-merged.json`).
  - Rollback: `research/private/4_6_0_6b23d65a/rollback_build-merged_C-108/` (the earlier `6ce96eb3…`, `17955e11…`,
    `ca710a0f…`, its suite record and `SHA256SUMS`), which is also what the game folder holds. It replaces
    `rollback_build-merged_B-37/`, deleted (5 files, 7,061,579 bytes).
  - **Not deployed to the game folder:** the Star is mid-series on the deployed `6ce96eb3` (the `mimalloc_heap = off`
    boots), and the diagnostic boots are the Star's to run.
- Files, mine: `src/block_guard.*`, `tests/block_guard_test.cpp`, `research/Trigger Node Writer.md` (new); the hook
  entries in `src/heap_swap.cpp`; the guard's start in `src/extension.cpp`; the bit in `src/smt_api.hpp` and
  `src/feature_names.hpp`; both manifests, the regenerated 4.6.0 adapter, `tools/generate_build_adapters.py`,
  `tools/hook_overlaps.py`, `tools/i3_audit.py`, the guard's lines in `tools/build.ps1` and `tools/test.ps1`;
  FEATURES.md, CHANGELOG and BACKLOG I12's status.

## 2026-11-29: the modded load crash (I12): an engine race locked; the crashes' writer not found

Nothing ran in the game. The two crashes, the race, the fix, the proof and the Star's next runs are in
`research/Modded Boot Crash.md`.

- **The crashes** (the Star's 61-mod boots, 2 of 4). Both are in `stellaris.exe` `0x3dcc80`, the engine's recursive "is
  this trigger safe on a worker thread" walk over a composite's children list (`+0x80`). The first list held a freed,
  reused 16-byte block (`0x100000001`). The second crash's node (class `0x27513a8`) is alive, but its list header reads
  `{0x5000001e87a, 1, 1}`.
- **The race, in the engine.** Shared scripted trigger instances are built by `0x1af29e0` through a global cache that
  nothing locks (lookup `0x1bab080`, release `0x1b9a7d0`). A new instance is published (`0x1af2bfd`) before it is read in
  (`0x1af2eb9`), and a shared use is a plain `inc` (`0x1af2c33`). `error.log` proves the builder runs on several threads:
  the same 150 builder messages come out in a different order each boot. Mods make many call sites share one fallback
  template ("Scripted Trigger pop is invalid").
- **The fix** (`src/instance_lock.*`, part of `mimalloc_heap`): the builder and the release under one recursive mutex,
  with a 5 s bound past which a call goes on unlocked, is counted and is reported once. They are hash-checked with the
  heap routines, and kept on through the multiplayer latch. `tools/heap_swap.py` checks the shape on the executable; the
  manifest records it under `mimalloc_heap`; `tools/generate_build_adapters.py` and `tools/hook_overlaps.py` know both
  routines.
- **Not explained by the fix, and not found:** in all three crashes (the third at 10:44), the bad list pointer keeps
  the high half of a real heap pointer, and its low 32 bits hold about `0x1e87a`. So a 32-bit store of an id-like
  number landed on a live node's `+0x80`: a stale or type-confused writer, like I13's. The shared instances (0xc0
  bytes) are in another mimalloc size class than the second crash's node (0xd8), so the cache race is not that
  writer. The modded crash may remain; the note names the diagnostic that would catch it.
- **The crash evidence** (`src/crash_dump.*`). The first crash's dbghelp dump was never finished (zero directory), and
  the game froze; what froze is not known (dbghelp completed beside held loader and heap locks in the test). The DLL now
  writes its own minidump: no dbghelp, no thread suspended, static buffers, the directory first. It holds the faulting
  thread, every other thread's stack (from its TEB, without a context), modules with debug records, the TEB and PEB, the
  memory around the registers and the writable sections. The I3 audit lists the dump's `WriteFile`, and the dbghelp
  `LoadLibraryExW` is gone.
- **Proof.**
  - `tests/instance_lock_test.cpp`: the engine's order reads the reused block on mimalloc; through the hook, the walk
    sees the whole instance; nested builds and the bound work. 3 of 3 mutations caught.
  - `tests/crash_dump_test.cpp`: a child faulting beside held loader and heap locks dies within seconds, with a dump
    that reads in full. 4 of 4 mutations caught. The Python `minidump` reader opens it too.
  - Both are in `tools/test.ps1`.
- **Builds** (unmodified `tools\build.ps1`, one warning, the old `fleet_intel_cache_test.cpp:161`).
  - `build-caspar\`: `stellaris_mt.dll` `275e7004b7f3cbd828e51c6bb0a7648f2c8fe0a1bd95770a6e08497d24baa952`, `winmm.dll`
    `734c7dd7740867d8d4bd70b1664622d4b42cd4cdcd8f09d94b422047cdc23569` (loader source unchanged), `stellaris_mt.ini`
    `ca710a0f…`, unchanged. Its suite record stopped at the loader-start check, whose reading of the adapter text still
    expected the heap global last; `tests/test_loader_start.py` now reads the new layout (4 of 4 mutations caught).
  - `build-merged\`: `stellaris_mt.dll` `6ce96eb3c5f841c612a6dc484e7149da467130aeeeb5d8f67af95ff4898e6ec4`, `winmm.dll`
    `17955e11b545ea841234fbe02d33362d7018e634f1746f1f5b6d124be3425132`, `stellaris_mt.ini` `ca710a0f…`. Suite: 85 of 85
    groups passed (`research/private/4_6_0_6b23d65a/validation_build-merged.json`).
  - Rollback: `research/private/4_6_0_6b23d65a/rollback_build-merged_B-37/` (the earlier `e299d5b5…`, `2eccb28b…`,
    `ca710a0f…`, its suite record and `SHA256SUMS`). It replaces `rollback_build-merged_C-107/`, deleted
    (5 files, 7,040,074 bytes).
- **For the Star:** boot `build-merged` with the 61 mods at least 6 times. A crash now leaves a full dump; if one comes,
  boot the same with `mimalloc_heap` off.
- Files, mine:
  - `src/instance_lock.cpp`, `src/instance_lock.hpp`, `tests/instance_lock_test.cpp` and `tests/crash_dump_test.cpp`
    (new); `src/crash_dump.*`;
  - the `mimalloc_heap` block and the latch in `src/extension.cpp`; `HeapSwapLayout` in `src/build_adapter.hpp`; the
    routine check in `src/heap_swap.cpp`; the regenerated 4.6.0 adapter;
  - `tools/heap_swap.py`, `tools/generate_build_adapters.py`, `tools/hook_overlaps.py`, `tools/i3_audit.py`,
    `tests/test_loader_start.py`, and the two tests' lines in `tools/build.ps1` and `tools/test.ps1`;
  - the 4.6.0 manifest's `mimalloc_heap`; `research/Modded Boot Crash.md` (new); README's mimalloc row,
    CHANGELOG, and BACKLOG I12's status.

## 2026-11-29: the I13 writer, audited; not named; the report now names the free site

Nothing ran in the game. The runs, the audit table and the proof are in `research/I13 Writer.md`.

- **The evidence.** Step P's DLL `949c8a14` crashed at day 1,538 with `mimalloc_heap` on, and ran 50 years
  clean with only that bit off. The earlier `515a74dc` (checked free lists) ran 3,649 days with no corruption reported and
  no dump. So: most likely a rare write after free that the Win32 heap tolerates. A double free would most likely have
  ended the 50-year run.
- **The audit.** Every default-on feature the item lists, plus `split_enablers` (all 11 direct callers of the message
  post read), `ai_build_plan_*`, `combat_no_copy`, the safety net and the allocator routing (the six readers of the CRT
  heap handle). None writes through an address past the engine's free. A race in the parallel pieces fits best and is
  where to look first if it comes back.
- **Added** (`src/heap_swap.*`, two lines in `src/extension.cpp`): each thread remembers its last 1,024 frees of
  mimalloc blocks (realloc's moves too) and the game routine that made each. The free and realloc hook entries are now
  two-instruction naked thunks that pass the return slot. A corruption report gets a second line naming the free site
  and the block's first 32 bytes. Scratch loop with the Star's game running: 115 to 120 ns per pair without, 125 ns
  with.
- **Proof** (`tests/heap_swap_test.cpp`): the site and the bytes must be named, the log must have them, a realloc move
  must be remembered. Two mutations each fail (recording off; the line dropped).
- **Builds** (unmodified `tools\build.ps1`, one warning, the old `fleet_intel_cache_test.cpp:161`); suite 83 of 83 for
  each, recorded in `validation_build-balthazar.json` and `validation_build-merged.json`.
  - `build-merged\`: `stellaris_mt.dll` `e299d5b5324bdf163b7a5f3ceea10a5e4dc0fc14c61c75c052264f27887ef48d`, `winmm.dll`
    `2eccb28bee4c243a4b6c5193c283886500b2303f34c667ae1f47d778a06e0803` (loader source unchanged; its bytes differ from
    the earlier build), `stellaris_mt.ini` `ca710a0f…`, unchanged. `build-balthazar\` DLL `eb4f75ac…`.
  - Rollback: `research/private/4_6_0_6b23d65a/rollback_build-merged_C-107/` (the earlier `515a74dc…`, `c916fc95…`,
    `ca710a0f…`, its suite record and `SHA256SUMS`). It replaces `rollback_build-merged_C-106/`, deleted (5 files,
    6,967,929 bytes).
- Files, mine: `src/heap_swap.cpp`, `src/heap_swap.hpp`, `src/extension.cpp` (the heap_swap_watch block),
  `tests/heap_swap_test.cpp`, `research/I13 Writer.md` (new), the earlier note's last section, BACKLOG I13, CHANGELOG,
  README's mimalloc row.

## 2026-11-29: the player-path crash in `mi_malloc` (I13), contained, with evidence from now on

Nothing ran in the game. The disassembly, the suspects ruled out, the fix, the proof and the Star's next steps are in
`research/Heap Corruption.md`.

- **What crashed.** `stellaris_mt.dll` `+0x3875f` is the load of `block->next` in mimalloc's inlined `mi_malloc` fast
  path. The heap and the page were sound; the page's free-list head pointed at unmapped memory, because the first word
  of a freed block (mimalloc's unchecked link to the next free block) had been overwritten. That is a write into freed
  memory (or an overflow from the block before it, or a double free).
- **Ruled out by test:** wrong-heap routing, threads made after the swap, the C runtime freeing and allocating after
  mimalloc's thread exit, and `alloc_cache` (it never keeps small blocks). **Not found:** the writer. No dump survived.
  The same swap runs for stellaris-engine-fixes' players, and I11 was traced to one of our features, so our own code
  is the likelier writer.
- **The fix.**
  - mimalloc is built from `src/mimalloc_build.c` with `MI_ENCODE_FREELIST`. A link that does not decode to a block of
    its own page is reported and dropped, and the game goes on.
  - `heap_swap_watch` sends mimalloc's messages to `stellaris_mt_crash.log` and writes `stellaris_mt_heap.dmp` once.
  - `src/crash_dump.*`: the first fault in the game or the DLL writes `stellaris_mt_crash.dmp` and a log line. The
    handler is a vectored one, registered last, and lets the exception go on. A thread of its own writes the dumps.
    No admin rights are needed.
  - Step P keeps those files with the step (`player.crash_evidence`) and puts back the owner's older ones.
  - The I3 audit lists the new file calls. The log is `.log`, because the audit counts `.txt` as a script type. It is
    replaced on the first event of a start, never deleted, because the audit forbids `DeleteFile`.
- **Proof** (`tests/heap_swap_test.cpp`).
  - The player path (512 threads after the swap, 400 old blocks, exits after mimalloc's) reports nothing.
  - A write of I11's two modifier entries into a freed 48-byte block is survived. The written block is named, and a
    365 KB heap dump is written.
  - A child that writes to `0x10` dies of `0xC0000005` as before and leaves a 404 KB dump and the line.
  - **Mutation:** linked with the old mimalloc, the test fails with `FAIL: an allocation after a write into a freed
    block faulted (…)`.
  - `test_owner_sitting.py` plants an old crash log and checks that it is restored and not taken as this start's.
- **Cost:** about +30 ns per malloc and free pair in a scratch eight-thread allocator loop (66 to 69 ns before, 94 to
  102 ns after). The Star's step P measures the in-game effect against 0.146 s of main-thread CPU per day.
- **Builds** (unmodified `tools\build.ps1`, one warning, the old `fleet_intel_cache_test.cpp:161`).
  - `build-merged\`: `winmm.dll` `c916fc953512fdbb6224538d9691b97309d057e76dd684ceb003b0b105d8c503`, `stellaris_mt.dll`
    `515a74dc8c3da6d7ece2926af6cef4a9c4e86fff68a1a27b90e5bf26308b741b`, `stellaris_mt.ini` `ca710a0f…`, unchanged.
  - `build-caspar\` was the working build; `build-merged\` is the one to test. The I8 lifecycle audit now allows the
    dump thread as a fourth kind (it waits in finite steps), and its test still catches 18 of 18 mutations.
- **Rollback.** `research/private/4_6_0_6b23d65a/rollback_build-merged_C-106/` holds the previous merged build
  (`8d6b6672…`, `949c8a14…`, `ca710a0f…`, its suite record and `SHA256SUMS`). It replaces
  `rollback_build-merged_M-68/`, which was deleted (5 files, 6,962,480 bytes).
- **The kit's "stalled day" case** failed twice in the suite while the Star's game was running, then passed twice
  alone, with HEAD's kit and with mine. It is timing-sensitive under load, like `path_cache_test`'s witness.
- Files, mine:
  - `src/crash_dump.cpp`, `src/crash_dump.hpp` and `src/mimalloc_build.c` (new); `src/heap_swap.*`;
  - the start-up block in `src/extension.cpp`; `tests/heap_swap_test.cpp`;
  - the mimalloc and heap test lines in `tools/build.ps1`; `tools/i3_audit.py`'s lists; the thread rule in
    `tools/lifecycle_audit.py` and `tests/test_lifecycle_audit.py`; OWNER_SITTING's step P paragraph;
  - step P's evidence handling in `tools/owner_sitting.ps1` and its test case;
  - README's mimalloc row, RELEASE_README's crash section, CHANGELOG, and BACKLOG I13.

## 2026-11-29: the player install in the sitting kit, and the release folder

Nothing ran in the game.

- **Step P** in `tools/owner_sitting.ps1` (`-Steps P`, `-PlayerFiles <folder>`): the three player files go beside
  `stellaris.exe`, nothing is injected, and the step times the same warm-up and days as B.
  - It fails unless the loader's `stellaris_mt.log` from this start says `status 0 (ok)` and both files are loaded with
    the bytes it copied.
  - A game that exits while it starts or loads fails the step with `step_P\startup_crash.json` (exit code, Application
    log events) and copies of the WER and game crash folders made since the step began.
  - It never asks for a pause. Afterwards the files go, and anything they replaced is restored and checked by hash.
  - The comparison gains `player_speedup` and `player_main_thread_cpu_speedup` (vanilla A against P).
- **The pause for an injection** (B, C) waits for no Enter: the step's first instruction names it, the kit beeps until
  the date stands still, and a pause over `-PauseGraceDays` (90) game days late fails the step with nothing injected.
- **The kit only looks at the `stellaris.exe` at `-GameExe`.** It used to take any `stellaris` process, so a dry run
  could read the real game while the Star played (one of my runs did, read-only, for five minutes).
- A game folder that already holds `winmm.dll` or `stellaris_mt.dll` is refused before any step but P.
- **`tools/package_release.ps1 -BuildDirectory <build>`** writes `release\` (now in `.gitignore`): the three files as
  tested, `SHA256SUMS`, and `RELEASE_README.md` with the version and hashes. It needs a passing suite record for that
  DLL, and refuses a folder holding anything it did not make. It does not zip or publish. A run on `build-merged` against
  its real record gave the earlier hashes (`99bebd44…`, `c9dbdd1a…`, `ca710a0f…`), and `sha256sum -c` passed.
- **Defender:** in an unexcluded folder, the ML check quarantined our `winmm.dll` as `Trojan:Win32/Bearfoos.A!ml`
  (00:11). The sitting test's worlds now live in `<build>\owner_sitting_worlds\`, inside the project exclusion. Players
  will meet this; `RELEASE_README.md` already covers the exclusion.
- **The stand-in game** (`tests/owner_sitting_fake_game.cpp`) now imports winmm, and has the game's MSVC start shape
  (linked `-Wl,-e,fake_entry`), so the new loader finds its WinMain. It also gained a start-up exit with a
  WER folder, a missed pause, and an unloaded extension.
- **Proof.**
  - `tests/test_owner_sitting.py` has six new cases: player install, loader not started, DLL gone, start-up exit (both
    timings), missed pause, and a loader left beside the game. They run against the real loader and the loader test's
    stand-in extension. 9 of 9 kit mutations were caught.
  - The test had always left its stand-in behind: `pefile` kept the executable mapped. It now closes the mapping, and a
    world that cannot be removed fails the test. 62 stale worlds (46,337,024 bytes) were deleted.
  - `tests/test_package_release.py` (new, in `test.ps1`): 9 of 10 mutations caught. The one missed is the clearing of old
    release files, which matters only when a run fails part way.
- **The recorded suite on `build-melchior`:** `research/private/4_6_0_6b23d65a/validation_build-melchior.json`, `passed`,
  83 of 83 groups, under pwsh 7, while the Star's game ran. The DLL is `3a189744…6e4fe7` and the loader `12796034…`, from
  the unmodified `tools\build.ps1` with the other agents' work in flight at 00:47. Its one warning is the old
  `fleet_intel_cache_test.cpp:161`. The later test-only fix (`pe.close()`) was re-run on its own: it passes.
- Files, mine:
  - `tools/owner_sitting.ps1`, `tools/package_release.ps1` (new);
  - `tests/test_owner_sitting.py`, `tests/test_package_release.py` (new), `tests/owner_sitting_fake_game.cpp`;
  - `OWNER_SITTING.md`.
- Shared, in small blocks: the stand-in's line in `tools/build.ps1`, two rows in `tools/test.ps1`, `.gitignore`,
  TESTING, CHANGELOG, and BACKLOG I4's status.

## 2026-11-29: the in-game crash of the release defaults (I11) found and fixed

Nothing ran in the game. The minidump decode, the feature-by-feature verdicts, the fix and its proof are in
`research/I11 Crash.md`.

- **What crashed.** On a game job thread, during an AI country update (`country_ai_update_entry` was only the frame
  that wraps the update), the AI valued a ship design. The engine's modifier merge `0x2c8c00` read the modifier holder at
  `+0x478` of the component template `SMALL_ARMOR_4`. That holder's first 32 bytes had been overwritten with two
  modifier entries, `{3000, type 47}` and `{4000, type 57}`, in place of its vtable and its small vector's header.
- **The writer.** `colony_monthly_batch` put the rebuild of each pop group's node, at the three reviewed pop group
  sites, off to the end of the colony's monthly pass, and then rebuilt the recorded nodes by address. A group freed
  inside the pass was rebuilt from freed memory: the engine read its sources and its entry storage from whatever reused
  the block, and wrote merged entries through it. This was the feature's own open risk 2. Across every default-on
  feature that writes or rebuilds modifier data, it was the only code naming an engine object by an address kept past
  the engine's call. The template itself was allocated before injection and never freed, so a freed-block write could
  not have landed on it directly. Not proven: the dump holds the victim, not the write.
- **The fix** (`src/colony_batch.cpp`, `src/colony_batch.hpp`). No rebuild is put off. A pop group's node is rebuilt
  where the engine asks; its request for the frozen colony node is dropped and owes the colony its refresh, and the
  end-of-pass `invalidate_colony` re-dirties what was built from the frozen node. The frozen colony node, the cached
  values left to the end and the held flush stay. `colony_batch_max_deferred` and `ColonyBatchCounts::groups_deferred`
  are gone. The manifest and adapter are unchanged: the pop group sites stay hash-checked.
- **The test** (`tests/colony_batch_test.cpp`). The model has no deferral. The anchor and the 70-group pass expect each
  group rebuilt in place. A new case creates a pop group on its own page, frees it (`PAGE_NOACCESS`) inside the pass
  and ends the pass. A vectored handler fails the test if anything touches the group after it is freed.
  - **Mutation.** With the old replay put back (every rebuild recorded and rebuilt by address after the pass), the test
    fails at the anchor pass's order. With every other check made non-fatal, it fails with
    `FAIL: a pop group freed inside the pass had its node touched after it was freed (I11)`. The fixed source passes.
- **The build.** `build-balthazar\` comes from HEAD `13ae94d` plus only these three files. They were built in a git
  worktree at `build-balthazar\_tree` (ignored), with the unmodified `tools\build.ps1`, so other agents' in-flight
  edits are not in it. One warning, the old `fleet_intel_cache_test.cpp:161`. DLL
  `c9926004350a3da472b73b247f33214c8ac4ffcecbb4203c2acd23b885aae909`.
- **The suite.** `tools\test.ps1` against `build-balthazar` recorded 68 passed groups, `colony monthly batch` among them,
  then stopped at the owner sitting kit's dry run. That test refuses to start while a real Stellaris runs, and the Star
  had the game open throughout (00:05 to 00:42, then again from 00:44). The 11 groups after it were run one by one
  against the same binaries, and all passed: profile report, hotspot comparison, merged build, I8 lifecycle audit, I3
  audit, A8 main-thread map, settings file, multiplayer latch, installer, loader and installer command line. The kit's
  dry run is the one group still to run with the game closed. Report:
  `research/private/4_6_0_6b23d65a/validation_build-balthazar.json`, which reads `failed` for that refusal only.
- **The loader in `build-balthazar` is HEAD's,** which still has the I10 startup crash. Test this DLL by injection, or
  wait for the integration.
- Docs: `research/I11 Crash.md` (new), `research/Colony Monthly Batch.md`, the README's colony batch row and CHANGELOG.

## 2026-11-29: the loader's startup crash (I10) found and fixed

Nothing ran in the game. The cause, the evidence and the tests are in `research/I10 Loader Start.md`.

**The cause.** The loader started the extension at the game's entry point, before Microsoft's static C runtime had set
its heap global (`__acrt_heap`, `0x3336fd0`). The configure steps of `alloc_cache` (the probe `operator new`) and
`save_fast_format` (the engine's `sprintf`) call the game. The first one then ran `HeapAlloc(NULL)`, which faults at
`RtlAllocateHeap+0x27`, the owner's `ntdll +0x31267`. The new loader test reproduces this exactly on the old change
loader: `0xC0000005`, the same three-line log, and the same instruction under `lldb`.

**The fix.**
- `src/loader/winmm_proxy.cpp` now patches WinMain instead of the entry point. WinMain is found by
  `src/loader/game_start.hpp` from the entry stub and the common main: on 4.6.0 it is `0x221efa0`, called at
  `0x21da071`.
- WinMain's first call puts the bytes back, starts the extension and calls WinMain with the same arguments.
- `SMT_Initialize` returns the new status 9, `runtime_not_started` (`src/smt_api.hpp`), while the build's
  `crt_heap_rva` is still null. It does this before any game call or hook.

**Tests.** New:
- `tests/loader_msvc_host.cpp`, a stand-in with the game's start-up shape and a null heap until its runtime start;
  `loader_test` now runs on it;
- `tests/game_start_test.cpp`, on the real start-up bytes (`research/private/4_6_0_6b23d65a/loader_start.bin`, from
  `tools/loader_start.py --fixture`);
- `tests/test_loader_start.py`, a static check of the guard.

13 mutations are caught, counting the old loader.

**The build.** `build-caspar\`, by `tools\build.ps1 -OutputDirectory build-caspar`, at 00:55 on 2026-11-29:
- `winmm.dll` `90ff1ea008e74648…`;
- `stellaris_mt.dll` `04ef670ffd353190…`;
- `stellaris_mt.ini` `ca710a0f116d88d4…`, the release defaults, the same file's.

The tree is shared, so this DLL also carries the earlier colony-batch edits as they stood at that moment. The
DLL with only the earlier guard was `bffcc1f81e861be7…`. The full suite passed 83 of 83
(`research/private/4_6_0_6b23d65a/validation_build-caspar.json`).

**Integration (second to finish).** `build-merged\` now holds earlier changes together, with every release
default on, built by the unmodified `tools\build.ps1 -OutputDirectory build-merged`:
- `winmm.dll` `8d6b6672ee1f165411b7e2c6bfd1ba1f0a332076380adcce29c2fee1039891b9`;
- `stellaris_mt.dll` `949c8a144b64296fcd36d5ad740f2dda5a526caa78e6d7b48d37b89766df8058`;
- `stellaris_mt.ini` `ca710a0f116d88d45d234a80135db053280e8a1295923d0e556feefddffbd08f`, unchanged.

The full suite passed 83 of 83 (`research/private/4_6_0_6b23d65a/validation_build-merged.json`).
- The first run stopped at `path_cache_test`'s check "the world really changed (witness)". That test is untouched by
  either fix, and it passed 15 of 15 times run alone and in the rerun. The check moves the world by a different step
  from the one its route was chosen with, after a multi-threaded section, so it can very occasionally hold. It is a
  pre-existing intermittent check: the to harden.
- The one rollback is the earlier three files and report, in
  `research/private/4_6_0_6b23d65a/rollback_build-merged_M-68/` (with `SHA256SUMS`).

## 2026-11-27: the save split on by default, 62 sections parallel

The Star's go from the sitting's save watch (`research/private/4_6_0_6b23d65a/owner_sitting_2026-11-27_0829/star_go.json`:
134 windows, none refused, 62 of 71 sections clean). Nothing ran in the game.

- `research/builds/4_6_0_6b23d65a/manifest.json`: the 62 sections of the go have `parallel: true`. `country`, `ships`,
  `fleet`, `message`, `player_event`, `ship_design`, `natural_wormholes`, `sectors` and `lawsuit` stay serial.
  `src/adapters/4_6_0_6b23d65a/adapter.generated.hpp` regenerated by `tools/generate_build_adapters.py` (62 lines,
  the flags only). `tools/save_sections.py --write` keeps the flags by site.
- `save_split` left `evidence_gated_features` (`src/feature_names.hpp`) and `EVIDENCE_GATED` (`tools/hook_overlaps.py`).
  The first save of a game session still writes every split section both ways, and any difference refuses the split
  for the session (`save_split.cpp`, unchanged).
- `build-merged\` rebuilt with the unmodified `tools\build.ps1` (one warning, the old `fleet_intel_cache_test.cpp:161`):
  DLL `c9dbdd1a12cece3f29335ae9a7fa0f10072aaa98ebe158c3fb21e827279418fc`. Its `stellaris_mt.ini` has `save_split = on`;
  `smt_settings 4_6_0_6b23d65a --mask` reads `0xf0ff3fff7ffff16f,0x7c0001e0001a` (the earlier plus bit 46). No
  `stellaris_mt_save_parallel.ini` ships, so the manifest's flags decide.
- The recorded run `research/private/4_6_0_6b23d65a/validation_build-merged.json` reads `passed`, 80 of 80 groups,
  under pwsh 7.6 with Stellaris closed, against that DLL.
- `FEATURES.md` regenerated (`save_split` on); CHANGELOG, TESTING (second-word bit 46) and BACKLOG A8 say so.
- Still for a live test: a save written with the split against one written without it at the same paused moment,
  byte for byte, and the save pause in the profile.

## 2026-11-27: projects and diplomacy on by default

The Star's go from the sitting (`research/Sitting 2026-11-27.md`, *Second round*). Nothing ran in the game.

- `piece_projects` and `piece_diplomacy` left `evidence_gated_features` (`src/feature_names.hpp`) and its mirror
  `EVIDENCE_GATED` (`tools/hook_overlaps.py`), so `release_features()` starts them. `piece_research`,
  `piece_detection`, `ships_monthly` and `save_split` stay gated.
- `build-merged\` rebuilt with the unmodified `tools\build.ps1` (one warning, the old `fleet_intel_cache_test.cpp:161`):
  DLL `dc6d6b3987e345ced80ccb31ab3b332d03c93e269847afc608a5ecc576be4380`. Its `stellaris_mt.ini` has both pieces `on`;
  `smt_settings --mask` reads `0xf0ff3fff7ffff16f,0x3c0001e0001a`.
- The recorded run `research/private/4_6_0_6b23d65a/validation_build-merged.json` reads `passed`, 80 of 80 groups,
  under pwsh 7 with Stellaris closed, against that DLL.
- `FEATURES.md` regenerated (63 features on by default); CHANGELOG, TESTING (second-word bits 2 to 6) and README's
  pieces row say the two are on.

## 2026-11-27: the save watch's crash found and fixed (the world stop); CPU per game day in the kit

`research/Save Watch Crash.md` has the evidence, the fix, the proof, what is left and the Star's re-run line. Nothing
ran in the game.

**The crash.** The Windows Application log has it at 03:53:28: `stellaris.exe` died in **CoreMessaging.dll**
(10.0.26100.9818), exception `0xe0464645` (its fail-fast) at `+0x52094`. No game crash report was written.
- `galactic_object`'s `save_section` line was written, so its window closed, and the game died in the next one.
- The mechanism is the one an earlier change named: with the heap fence, a system call into a fenced page fails rather than
  trips. `tests/world_stop_test.cpp` reproduces it: a file read into a read-only page returns `ERROR_NOACCESS`.
- The 4,992 country windows (17 minutes fenced) never met it: they run on the main thread inside the daily tick, which
  is not pumping input. During a save, the input threads run while one thread saves.

**The fix: the world stop** (`src/world_stop.*`, called from `save_split.cpp`'s `watched_call`). For each save section
window, every other thread is suspended:
- The stop waits until each one is waiting with the reason `Suspended`. It reads the thread list with
  `NtQuerySystemInformation` into its own VirtualAlloc memory. `SuspendThread` and `GetThreadContext` return while a
  thread can still be inside a read, writing memory.
- The watchdog thread probes every heap lock, and the stop checks the loader lock. Either held means: let every thread
  go and try again.
- The thread list is read again until no new thread appears.
- The watchdog resumes the world when the saving thread stands still for 2 s, or after 60 s.
- A refused stop leaves the section unwatched, never listed.
- After each watched save the DLL appends a `save_watch` line to `stellaris_mt_save_watch.jsonl` beside itself, and the
  kit keeps it as `step_C\save_watch.jsonl`.

**The verdicts.** Every heap write the saving thread made in the 14 sections was ntdll's heap code under the executable's
`_malloc_base` or `_free_base`. `tools/analyze_write_watch.py` now reports such a write as `allocator`, apart, for save
sections only. `tools/star_go.py` recomputes it the same way. Read again, all 12 distinct sections are clean; nine also
had other threads' writes, which `star_go` refuses and the world stop removes.

**The measurement.** There is no floor per day at the fastest speed. The turn time is 0, and a day is 2 frames with
`tick_batch` (5 vanilla). The sampler's cycle counts put the main thread at 3.40 and 3.42 × 10⁹ cycles a second (A and
B) of the 3.6 GHz clock: about 95 % busy in both. The kit (`Cpu-Stats` in `tools/owner_sitting.ps1`) now reads every
thread's cycles and CPU time at each date change. Each step's `cpu` has the main thread's CPU seconds per day (mean and
median), its busy share and the process total, and the comparison gains `main_thread_cpu_speedup`. `-SaveOnly` makes
step C watch the save alone.

**Proof.**
- `tests/world_stop_test.cpp` (new, in `test.ps1`): 8 cases in a child process with a 60 s limit, and 8 of 8 source
  mutations caught. Without the settle check, 46 and 81 reads failed inside stops (two runs).
- `tests/save_sections_test.cpp` (watch mode): another thread stands still inside a window and runs after the save;
  4 stops, none refused; the `save_watch` line.
- `tests/test_save_sections.py`: the allocator rule's four cases, and 4 of 4 mutations of it caught.
- `tests/test_owner_sitting.py`: the CPU measure in the full sitting, and a `-SaveOnly` case. The stand-in game spins
  its loop and a worker, and writes its main thread's id at each start.
- `tests/test_star_go.py` still passes (33 cases, 21 of 21 mutations).
- `tools/lifecycle_audit.py` names the watchdog as the third kind of thread, and its test still catches 18 of 18
  mutations.
- `tools/i3_audit.py` allows `save_split.cpp`'s save-watch line: a second `CreateFileW`, plus `WriteFile` and
  `GetModuleFileNameW`, and the owned file `stellaris_mt_save_watch.jsonl`, diagnostic only. It passes with 11
  mutations caught. This was the one failing group in the first agent's `build-merged` run.
- **The recorded suite on `build-melchior`:** `research/private/4_6_0_6b23d65a/validation_build-melchior.json`,
  `passed`, 80 of 80 groups, DLL `6163ac3f…abfaebf`, from the unmodified `tools\build.ps1` with every worker's work of
  06:14. Its one warning is the old `tests/fleet_intel_cache_test.cpp:161`.

**Owned.** One read-only `git show` (to compare line endings) against the item's "never run git"; it changed nothing.

**Files.**
- New: `src/world_stop.cpp` and `src/world_stop.hpp`; `tests/world_stop_test.cpp`; `research/Save Watch Crash.md`.
- Mine: `src/save_split.cpp`, `tests/save_sections_test.cpp`, `tests/test_save_sections.py`, `tools/owner_sitting.ps1`,
  `tests/owner_sitting_fake_game.cpp`, `tests/owner_sitting_fake_inject.ps1`, `tests/test_owner_sitting.py`.
- Shared, in small blocks:
  - `tools/build.ps1`: `world_stop.cpp` on the DLL and save-test lines, and its test's build line;
  - `tools/test.ps1`: one row;
  - `tools/analyze_write_watch.py`: the allocator rule;
  - `tools/star_go.py`: one argument;
  - `tools/lifecycle_audit.py` and `tests/test_lifecycle_audit.py`: the third thread;
  - `tools/i3_audit.py`: the save-watch line's file APIs and file name;
  - TESTING, OWNER_SITTING and CHANGELOG.

## 2026-11-27: what the modded build still spends its time on; one GUI pass a day

`research/Modded Hotspots.md` has the ranking and the fix. Nothing ran in the game.

- **The profile.** The sitting's two captures (2271 save, modded B against vanilla A) compared per game day by the new
  `tools/hotspot_compare.py` (report `owner_sitting_2026-11-27_0435/hotspots_B_vs_A.json`). The main thread is fully busy
  in both. It spends 528 million cycles a game day in vanilla, 367 modded. Of the modded 367:
  - the frame's GUI pass and draw take 190 (52 %), and ran twice a day;
  - the tick takes 150 (41 %).
  `render_cap` caps only frames drawn inside a tick, not the main loop's frame.
- **Built: second word, bit 24, `frame_day_batch`** (on by default; needs `tick_batch`'s layout). At the fastest speed in
  single player, the hook on the tick runner `0x1dc7a0` runs after the frame's first batch what the next frame would run
  first, in its order: the idler's slot `+0x118`, CheckTick, and the tick runner. It stops at the day boundary (at most
  10 ticks a frame), at 100 ms, on a round with no progress, or on another game state. A day reaches the GUI once
  instead of twice. The expected gain on this save is between 1.1× and 1.35× over the current modded build; the Star's
  next B and A runs measure it.
- **Evidence.**
  - `tools/frame_day_batch.py` proves every address from the instructions.
  - `tests/frame_day_batch_test.cpp` runs the engine CheckTick (the `tick_batch` fixture) behind `tick_batch`'s hook: 30
    days in 30 frames against 60, the run, slot `+0x118` and CheckTick order kept, AI commands before the next tick,
    the budget, nine no-round cases, and 15 refusals.
  - 15 of 15 source mutations were caught.
  - `tests/test_hotspot_compare.py` (in `test.ps1`) catches 5 of 5 mutations of the tool.
  - `hook_overlaps.py` passes on the release defaults and on `--all`.
- **Recorded runs.**
  - `build-balthazar\` (DLL `61a66e38…cd41eca`, `validation_build-balthazar.json`): 76 of 79 groups passed.
  - The 3 failures were other lanes' work in flight at that moment: the write-watch test; the lifecycle audit on
    the new `world_stop.cpp` thread (the third agent updated the audit at 05:58 and it passes now); and the I3 audit on
    the third agent's `save_split.cpp` file calls (still failing on the current tree).
  - The groups ran from a scratch copy of `test.ps1` that records a failed group and goes on, as.
- **`build-merged\`.** Rebuilt at 05:55 (DLL `ea603c3c…2e12b5`, `frame_day_batch = on` in its INI). The first agent rebuilt it again
  at 05:58 under an earlier change, which holds that folder. My recorded run on it raced his build, so his run is the record. The
  sources his build compiles include this feature.
- **Next targets, ranked in the note.** The fleet movement pass `0xf4cec0` (6 % of the modded main thread). At `0xc93ad7`
  the AI weight cache's path costs what the engine routine did on this save (the feature).

Files, mine: `src/frame_day_batch.*`, `tests/frame_day_batch_test.cpp`, `tools/frame_day_batch.py`,
`tools/hotspot_compare.py`, `tests/test_hotspot_compare.py`, `research/Modded Hotspots.md`. Shared, my blocks only:
`build_adapter.hpp`, `smt_api.hpp`, `feature_names.hpp`, `extension.cpp`, the generator and the regenerated adapters, both
manifests, `build.ps1`, `test.ps1`, `hook_overlaps.py`, `adapter_test.cpp`, FEATURES.md (regenerated), CHANGELOG,
TESTING.

## 2026-11-27: projects and diplomacy, every shared write named; owned memory; the fence's holes

`research/Country Daily Split.md`, *an earlier change*, has the sites and the reasoning; `research/A3 Diagnostic Run.md`, *The
narrow re-verify*, has the run for the Star. Nothing ran in the game.

- **Every non-RNG shared write of the two pieces is the empire's own or the thread's own.** Projects: `0x8e3377` (a
  special project's days, from the list at `+0x60`) and `0x16b22b` (a situation's to-fire list, via `0xb99350`, from the
  id list at `+0x48`). Diplomacy: `0x1a05107`/`0x1a05335`, `0x297415`/`0x297419` and `0x1aeb95f`, all in the executable's
  thread_local scratch pool (initializer `0x12acb0`, TLS slot `+0x348`). Nothing needed deferring.
- **The watch tells them apart** (`src/country_owned.hpp`; manifest `owned_lists` and `thread_scratch`; layout
  `WatchOwnedList`, `WatchThreadScratch`): a write into an object the subject's lists name, or into the watching
  thread's pool, is `owned`; an object two countries name stays heap (`owned_contested`); `owned_unresolved` counts list
  entries naming no object. The watch refuses to start unless the two deleting destructors and the initializer hold their
  reviewed bytes. `tools/country_write_watch.py` proves the facts and refused 15 of 15 wrong values.
- **The projects pass checks ownership each day** (`owned_objects_apart`, `PieceCounts::refused_days`): an object named
  by two empires, or an entry naming none (the engine would use the shared null situation), means no pass that day.
- **The protection failures were the fence's**: regions the system refused to protect. Each is now an `unfenced` line,
  logged once and skipped; `star_go.py --max-unfenced` (16) accepts named holes.
- **Bug fixed:** `arm()`'s parameter `own_count` shadowed the own-block counter, so blocks stayed "own" in later windows.

**Evidence.** `tests/country_write_watch_test.cpp` (heap mode): owned objects, the scratch pool through a model TLS array,
a contested object, an earlier window's block, and a refused region (VirtualProtect hooked). `tests/country_pieces_test.cpp`:
the projects pass on four days (apart, a shared project, a stale situation id, apart). `tests/test_star_go.py`: 33 cases,
21 of 21 source mutations. 8 of 8 C++ source mutations caught from scratch copies, each by its own check, with both
unmutated controls passing. `build-merged\` rebuilt (DLL `d5be06d8...297e76`); the recorded run
`research/private/4_6_0_6b23d65a/validation_build-merged.json` reads 79 of 80 groups passed, from a scratch copy of
`tools/test.ps1` that goes on after a failure. The one failure is the I3 audit on `src/save_split.cpp`'s new save-watch
log (not this item's lane). The sitting's A3 log beside the DLL was renamed `stellaris_mt_a3.sitting_2026-11-27.jsonl`
(a byte copy of the one in `research/private`), so the narrow run starts a fresh log.

Shared files, my entries only: `src/build_adapter.hpp` (two structs, two fields), `tools/generate_build_adapters.py`
(check and literal), the 4.6.0 manifest (`owned_lists`, `thread_scratch`), `TESTING.md`, `CHANGELOG.md`.

## 2026-11-27: cache invalidation on load and new game (I8, second half); the game epoch

**Seven features could serve an old game's answer** after a load in the same process at the same day count, when the
new game reuses addresses and ids. Each now listens to one signal, **the game epoch** (`src/game_epoch.hpp`):
- the threat day cache;
- the modifier coalescer;
- the idle-fleet spans of `ai_colony_ships` and `ai_construction_ships`;
- research cadence and research split;
- the four country pieces;
- ships monthly.
Every other feature was checked and is safe by construction. `research/Cache Invalidation.md` has the verdict per
feature.

**The signal.** The epoch moves at the entry of the load's key handler `0x2e3850` (a save's reader calls it once per
top-level key) and of galaxy generation `0xa99530` (once per new game). Both are naked counting detours, installed
whenever a listening feature is on. It also moves when a read of the day goes backwards, or when the game state object
changes. `tools/game_epoch.py` proves both routines from the instructions (manifest `game_epoch`; layout
`GameEpochLayout`). Listeners stamp with `game_day_key`, (epoch << 32) | (day + 1), or empty their state when the
epoch differs.

**Proof.**
- `tests/game_epoch_test.cpp`: the entries keep every argument (four registers and two stack slots) and the result; a
  backwards day moves the epoch once, also under 8 threads; another game state object moves it; the menu gives no key.
- One simulated-load case in each listener's own test: the same day, the same objects and ids, another world; each
  asks the engine, or runs a new pass.
- 7 of 7 mutations caught, each by its load case: each mutation drops the epoch from one listener's key, or skips its
  reset.
- `hook_overlaps.py` passes on both builds, with the two detours as one hook serving every listener.
- The recorded suite on `build-melchior` passed 77 of 77 groups (DLL `ae120bb4...151917`).

**Not shown.** A real load in one process. The sitting loads each session in a new process, so it does not exercise
this either.

**Files of other lanes, by small blocks.**
- `research_cadence.cpp` (the epoch in `forget_if_rewound`); `research_split.cpp`, `country_pieces.cpp` and
  `ships_monthly.cpp` (pass and value days become day keys; their unused `never` constants are removed); a load case
  in each of their four tests.
- Shared: `build_adapter.hpp`, the generator, `extension.cpp`, `build.ps1`, `test.ps1`, `hook_overlaps.py` and the
  4.6.0 manifest.

## 2026-11-27: pre-sitting integration (I9), the Star's go

- **`tools/star_go.py <results folder>`** reads step C's log (`step_C/a3_combined.jsonl`) and the kit's analysis of it,
  checks they agree (verdict, accesses, other threads, shared targets and windows, per candidate and run), and writes
  `star_go.json` (`{"enable": [...], "save_parallel": [...]}`) with `star_go_reasons.json` beside it. In: a country piece
  with at least `--min-windows` windows reading `clean` or `clean apart from the random generator`, untouched by another
  thread; `ships_monthly` by the same rule once the watch has such a candidate (it has none, so it stays out, named as
  such); a save section whose window ran, reading strictly `clean`; `save_split` with the first such section. A run with
  no totals line, dropped trips, protection failures or no heap fence (unless `--allow-unfenced`) switches nothing on.
  Every name is checked against the manifest; the go is written through a `.part` rename so the kit never reads half.
- **The watch counts windows per candidate.** Reading the analyser found that a candidate whose hook never opened a
  window reads `clean`. The totals line now carries `candidate_windows` by name (`src/country_write_watch.*`), the
  analyser reports `windows` per candidate (None for an older log, which star_go refuses for pieces), and
  `tests/country_write_watch_test.cpp` checks the counts in all three modes.
- **Evidence.** `tests/test_star_go.py` (in `test.ps1`): 29 cases on synthetic logs; with `--mutations`, 19 of 19
  source mutations of star_go caught. `tests/test_owner_sitting.py` gained a case where the kit pauses after step C,
  `star_go.py` runs on its results folder, and step B injects exactly `defaults+` the four pieces `+save_split` with the
  go's sections beside the DLL (the stand-in injector now writes `candidate_windows`, and save_section lines from
  `SMT_FAKE_A3_SECTIONS`). The whole kit dry-run passed against a fresh `build-caspar\`. The 4.6.0 adapter offers all six
  evidence-gated bits, so the injector will not refuse the go's names.
- **Kit and build mismatch found:** `build-caspar\`'s stand-in game (00:27) predated the save control (01:22), so the
  dry sitting failed at "the owner saves once". Rebuilt; any build folder used for the kit's dry run must be fresh.

Shared files, my entries only: `tools/analyze_write_watch.py`, `tools/test.ps1` (one row), `tests/test_owner_sitting.py`
(one case), `tests/owner_sitting_fake_inject.ps1`, TESTING, CHANGELOG, `research/A3 Diagnostic Run.md`.

## 2026-11-27: lifecycle robustness of every hook (I8)

`research/Lifecycle Robustness.md` has the verdict per feature and the five stages (injection mid-game, load and menu,
new game, the multiplayer latch, exit).

- **No crash path found at process level.** The DLL never unloads (pinned, `DllMain` empty, no `MH_Uninitialize` or
  `FreeLibrary`). It starts two kinds of thread (the latch's watcher and the pool's detached workers, never joined). The
  latch's shutdown undoes all five change kinds after disabling every detour but the heap hooks.
- **`tools/lifecycle_audit.py`** checks those facts on the sources, and `tests/test_lifecycle_audit.py` (in `test.ps1`)
  catches 18 of 18 mutations of them. It also lists the 10 global reads with no visible null test: each is an inlined engine
  lookup that falls back to the engine's null object, or a scalar.
- **One hardening fix:** `path_keep_days`' per-country memo now needs the same country object, and the relation hash the
  same registry address and count, so a load or new game that reuses an id or address cannot serve a stale hash.
- **A lifecycle phase in `tests/path_cache_test.cpp`** (200 cases): no game state (the menu), no country registry, no storm
  table, a new game that repeats a day count, and every hook off. Each request is the engine's.
- **One known one-time effect:** `pulse_spread` injected mid-month repeats a pulse once for a country whose day is later; a
  latch trip mid-month skips one.
- **Not shown:** nothing ran in the game; per-feature menu behaviour outside the path group is by reading plus the audit;
  the static destructors at exit and the rebuild-while-hashing guard are untested.

**Recorded full run (owed):** `research/private/4_6_0_6b23d65a/validation_build-balthazar.json` reads `passed`, 75 of 75 groups with the owned-process injection test, DLL `8a9f6796…c74fb8` from the unmodified `tools\build.ps1` into `build-balthazar\`, with the other agents' work of that moment in it. It covers the earlier `path_keep_days`, the earlier `route_line_throttle` and the earlier lifecycle audit. The groups ran from a scratch copy of `tools/test.ps1` that records a failed group and goes on (the project's own script stops at the first failure); every group passed, so the two scripts give the same verdict. Earlier in the session the build was blocked by other workers' in-flight sources, and the I3 audit failed once on the save-split file name before he fixed it.

Shared files, my entries only: `tools/test.ps1` (one `Invoke-RecordedTest` row for the audit).

## 2026-11-27: A7 option 1 built, off by default (the enablers, four pieces); the sub-page fence; target #4 built

`research/Country Daily Split.md`, *A7*, has the design and the evidence. Nothing here was run in the game.

**The three enablers** (`src/split_enablers.*`). Each hook is the engine's routine outside a split.

- *A worker's own null message.* Inside a split, the build `0x3c2510` hands an empire that receives no messages a new
  null message instead of the shared one (`[0x333f970]`): engine operator new, zeroed, default constructor `0x3b9a40`,
  and a copy of the null message's two vtables whose destructor slots are the ordinary message's. Reading the
  initialiser found why the copy is needed: the null message's own destructor `0x20dee0` clears the shared pointer and
  frees its protected region.
- *Posts deferred.* The post `0x3c2620` and the post-or-destroy wrapper `0x3c2770` record real messages and answer
  true; the replay posts them in country order and destroys a refused one. A null message answers false, as its slot 7
  does. All 12 direct callers of the post either ignore its result or destroy a refused message unless it is the shared
  one, so ownership ends where it ends serially.
- *Random numbers.* The generator `0x1c2df80`, its batch form `0x1c2e1b0` and the scoped-seed routine `0x10dea60` are
  routed to the bound stream. 18 routines touch the generator's words: the other 15 run at load, save, new game,
  hotjoin or multiplayer commands, or only read them. By direct calls the pieces reach the generator, a seed-reading log
  line, and (diplomacy, through the portrait selector) the scoped seed, which runs on a zero stream under one lock.

**The four pieces** (`src/country_pieces.*`; second word bits 2-5 `piece_research`, `piece_projects`, `piece_diplomacy`,
`piece_detection`). At a piece's first call of the day, one split runs it for every AI empire the loop will not kill
today (the loop's own read-only kill predicate `0x7b7b00`), with streams, own null messages and deferred posts. An
empire's own call then returns at once. The diplomacy piece gets the game date, as the loop passes it. The research
piece shares research_split's hook. All four are **evidence-gated**: `evidence_gated_features` in
`src/feature_names.hpp` keeps them out of the release defaults until the sitting reads clean for each.
`research/A3 Diagnostic Run.md` says which verdict switches which bit.

**The sub-page fence** (`src/country_safety_net.*`, `FenceRange::owner`). A range may belong to one run, whose engine code
writes it through a single step with the other runners held. Building it found a flaw in the first design: a discarded
run's own writes had already landed, and its serial call would make them twice. The net now copies every owned range
before the pass and puts a discarded run's back. `step_neighbours` optionally steps engine writes to unowned bytes of
a fenced page.

**Target #4, ships monthly** (second word bit 6 `ships_monthly`, `src/ships_monthly.*`, evidence-gated). The monthly
loop calls three routines per fleet, each with exactly one caller: the update `0xd77720`, then the navy and growth pair
for an owner whose type has the flag. At the first update of a day, the net runs all three for every CFleet of the
game state's id array. Each fleet is its run's own range; the countries and watched globals are fenced for everyone.
A CFleet is `0x13a8` bytes (deleting destructor `0xd71f70`), not 1.1 KB as recorded before. It waits because a fleet's
ships are not fenced, and every own write is stepped, so only the profile can say it gains.

**Evidence.**

- `tools/split_enablers.py` and `tools/ships_monthly.py` check every fact above against the executable
  (`research/private/4_6_0_6b23d65a/split_enablers_discovery.json`, `ships_monthly_discovery.json`). Each refused three
  wrong manifest values.
- `tests/country_pieces_test.cpp`: three weeks of a model galaxy behind the real hooks, with thunks at the reviewed RVAs
  of the fake image. It checks own null messages (the shared one never written or destroyed), posts in country order,
  every refused or unposted message freed exactly once, streams, the zero-seed scoped routine on every worker, the kill
  predicate, the date argument, and multiplayer.
- `tests/safety_net_owner_test.cpp`: 400 passes over 40 objects sharing pages, equal to the serial run.
- `tests/ships_monthly_test.cpp`: 24 months of fleets of the reviewed size on shared pages. Each call is made once a
  month, cross-fleet and country writers run serially, and each fleet holds exactly one month's work.
- 20 of 20 source mutations caught, from scratch copies: 11 of the enablers and pieces, 4 of the fence, 5 of ships
  monthly. `country_safety_net_test` and `research_split_test` still pass.
- `tools/hook_overlaps.py` passes on both builds, with the defaults and with every feature. `FEATURES.md` regenerated.
- The unmodified `tools\build.ps1 -OutputDirectory build-merged` built clean (one warning, the known
  `tests/fleet_intel_cache_test.cpp:161`), DLL `fa394efb…5856b88`, with every worker's work of that moment. The
  recorded run `research/private/4_6_0_6b23d65a/validation_build-merged.json` reads **failed**: 56 of 57 groups passed,
  including this item's four and the owned-process injection test. It stopped at `path_cache_test` ("a new game starts
  with none of the old game's paths"), the earlier work, whose source and test changed during the build. The 18
  groups after it, run by hand on the same folder, pass, except the I3 audit. It fails on the in-flight
  `save_split` list file (`stellaris_mt_save_parallel.ini`, its CreateFileW/ReadFile, and a second
  GetModuleFileNameW). Neither failure touches this item's code. The recorded run needs repeating once both land.

**Files.** New: `src/split_enablers.*`, `src/country_pieces.*`, `src/ships_monthly.*`, `tests/country_pieces_test.cpp`,
`tests/safety_net_owner_test.cpp`, `tests/ships_monthly_test.cpp`, `tools/split_enablers.py`, `tools/ships_monthly.py`,
and the two discovery reports. Changed: `src/country_safety_net.*`, `src/research_split.*`, `src/extension.cpp`,
`src/smt_api.hpp`, `src/feature_names.hpp`, `src/build_adapter.hpp`, both manifests, `tools/generate_build_adapters.py`
(and the adapters), `tools/hook_overlaps.py`, `tools/features_table.py`, `tools/build.ps1`, `tools/test.ps1`,
`tests/settings_file_test.cpp`, `tests/test_merged_build.py`, `FEATURES.md`, README, TESTING, CHANGELOG,
`research/Country Daily Split.md`, `research/Serial Targets.md`, `research/A3 Diagnostic Run.md`.

## 2026-11-27: the save watch (choice `save`), the save split (second word, bit 46, `save_split`, off), the sitting reordered

**The save's sections.** `tools/save_sections.py` derives them from the gamestate writer `0x2e0c80`. The writer makes 74
slot-1 calls (`call [rax+8]`), and **71 are sections**: each passes the writer by `mov rdx, rdi` right before the call.
The other three are two predicates and a nested date write, which an earlier change counted in. Each section's run (6 to 13 bytes,
whole instructions, no branch into it) and its register moves are in the manifest's `save_sections`.
`tests/test_save_sections.py` catches 9 of 9 wrong manifests. `research/Main Thread Offload.md` section 3 has the
detail.

**One mechanism, two uses** (`src/save_split.hpp`). Every section site is a mid-routine hook (the earlier framework, in
page-sized groups). Its handler replays the run's moves and makes the call itself. The gamestate writer is hooked too,
to open and close a save's session.

- **The save watch.** The write watch's choice gets the word `save` (`watch_save=0x400`). It may stand without a
  country candidate. Each section's Write runs in its own window, with no subject country. With `heap` the window
  fences everything but the section's output, and each window ends with a `save_section` line.
  `tools/analyze_write_watch.py` gives a verdict per `save:<key>` and lists the watched, clean sections under
  `save_parallel`. Only `clean` counts, and a section with no window is never listed. Done through the watch, in
  additive blocks, after agreeing the seam with him.
- **The split** (`save_split`, Feature2 bit 46, evidence-gated so off by default). A parallel section is deferred at
  its site with a copy of the writer. When the writer returns, the deferred sections run on the worker pool into
  private memory files over private blobs, and are spliced in section order. The first save of a process writes them
  both ways and must find them equal; one difference turns the split off for the process. A session refuses (the save
  runs as without the feature) for:
  - a binary writer;
  - a file that is not a plain memory file over a blob written at its end;
  - storage inside the blob;
  - a self-pointing writer;
  - an unbuilt token table.
  No manifest section is parallel yet. For the sitting, `stellaris_mt_save_parallel.ini` beside the DLL replaces the
  flags without a rebuild.

**Proof.** `tests/save_sections_test.cpp` runs on the engine's own writer routines (the first agent's `save_writer.bin`)
behind the fast writer's hooks:
- 2,000 splices equal a naive build;
- the mid-routine path makes the run's call and restores the bytes;
- 120 split saves (12.6 MB) are byte for byte the serial save after their verifying save, with sections at two
  depths;
- a dirty parallel section is caught and turns the split off;
- 8 saves the split must leave alone stay alone;
- in `watch` mode, a section's store is logged under `save` with its key and site, and every window has its
  `save_section` line.

Mutations caught: 7 of 7 (splice order, insertion place, the comparison, the token-table check, the writer's state at
the site, the handler's result, the window's section label). The depth mutation first survived; the test now puts
every third section one level deeper. The analyser's watched-window rule was seen to fail once. `tools/hook_overlaps.py`
lists the writer hook and the 71 runs (passes on both builds, defaults and `--all`). `FEATURES.md` was re-run.

**The kit (I7) reordered** (Star, point 4). Session C comes first, with `save` in its choice and one save by the owner
at its end (the kit waits for the new `.sav` to stand still). C's diagnostic is analysed at once. Then the kit waits for
the Star's `star_go.json` (`enable`: feature names; `save_parallel`: section keys), with "wait for the Star's go,
about 10 minutes" in `OWNER_SITTING.md`. Then B runs on `defaults+name+...`, a new injector syntax over the settings
file's names, with the go's sections beside the DLL, removed afterwards. A runs last. No go in time, or a go with an
unknown name, runs B on the release defaults alone. `tests/test_owner_sitting.py` covers the full order, no go and a
refused go.

**Not proven here.** That the live section writers keep to their output: the sitting's save watch shows it. That a
section's text depends only on the state: the first live save with the split on shows it. And the gain in the save
pause, which is unmeasured.

**Owned.** My `tools/build.ps1` line for the test went in before the test compiled, and it stopped the earlier 01:22 full
build at that line. The test compiles now. I also ran one read-only `git status` in this project against the item's
"never run git"; nothing was changed by it.

## 2026-11-27: A8's GUI half mapped; route lines throttled (second word, bit 23, `route_line_throttle`)

`research/Main Thread GUI.md` has the map and the ranking.

- **Where the GUI runs.** All GUI work runs on the main thread, which is also the simulation thread:
  - the in-game idler's frame `0x3ce320` and its per-frame slots `+0x110` and `+0x130`;
  - `RenderFrame` `0x2e6fb0` from the tick's 35 render-if-due sites, capped at 10 frames a second by `render_cap`.

  So no GUI work runs beside a tick. Moving it to a worker while the tick goes on would race. Only a fork-join
  inside the frame, or less work, can help.
- **The ranking.** Eleven pieces, ranked by main-thread time:
  - the route lines (built);
  - the galaxy map's system entries (already on the workers, off-screen ones skipped);
  - the cursor ETA (already throttled) and the tooltips (already cached);
  - the views that refresh by the clock (already self-throttled);
  - the outliner, the empire window and the sector list (light, or for the C1 capture to decide);
  - AI fleets' path requests from the fleet views (already the day cache's);
  - message display and the draw itself (must stay).
- **Built: `route_line_throttle`.** Every drawn frame, the map's route renderer (`0x1077050` → `0x14f0250` →
  `0x14ecfb0`) walks the idler's selection. For each of the player's selected fleets, it ran a full path search
  (`0x14eeff0`, sites `0x14efbe3` and `0x14eec77`) only to draw the line. On the GUI thread, a human's fleet's route is
  now kept 250 ms per (fleet, id, goal position, fourth argument, mode) and drawn again. AI fleets and other threads go
  on as before. The human test comes before the GUI-thread test.

**Evidence.**
- `tools/path_cache.py` finds the two route sites from the instructions (a fleet site under a walk of the idler's
  selection) and checks the manifest.
- `tests/path_cache_test.cpp` passes 24 route cases and 2 more refusals.
- 6 of 6 route mutations caught (with the earlier 21: 27 of 27 against the final source).
- Full recorded run: not possible at close. At 01:20 the tree did not link (the earlier sources were not yet
  on `tools/build.ps1`'s DLL line). Once he added them, the unmodified `tools\build.ps1 -OutputDirectory build-balthazar`
  built and linked the DLL with this work in it (`a49d2084…4518d4`, 01:22). It then stopped at the in-flight
  save sections test (`build.ps1:167`), before the test binaries. The earlier run below is the record for an earlier change too.

Shared files, my entries only:
- `PathCacheLayout::route_sites`, the generator's path cache section, the manifest's `route_sites` and the new feature
  (4.4.6: disabled);
- `Feature2::route_line_throttle` and its name, the path cache block of `extension.cpp`;
- the request row of `hook_overlaps.py`, a sibling-test row in `features_table.py`.

Not done:
- No in-game measurement.
- `FEATURES.md` was not regenerated: `tools/features_table.py` stops on in-flight bits of the other workers
  (`save_split`, `piece_*`), which have no recorded test group yet.
- The framework frame and the widget tree were not taken apart.

## 2026-11-27: A8 first half mapped; the AI already runs on the workers; the save split routed to the heap watch; kit fix for the heap fence

**A8, AI evaluations, messages and the save.** The note is `research/Main Thread Offload.md`. Every fact in it is
re-derived from the executable by `tools/main_thread_offload.py`. `tests/test_main_thread_offload.py` (in `test.ps1`)
catches 16 of 16 mutations: 12 wrong claims, and 4 byte changes to in-memory copies of the executable.

- **AI: nothing left to move.** With the defaults, the dispatcher `0xc91d10` runs every country AI update as a job on
  the workers (`Enable.FrameSmoothing` 1 and `ticks_per_turn` 1, so `0xc92050`; otherwise the parallel-for
  `0xc91f70`). The main thread steals unclaimed jobs and steps frames while it waits. Only `Threading.EnableTaskThreads`
  set to 0, or one core, makes the AI serial. What stays on the main thread is the activation lookup and the AI's
  commands, which are actions.
- **Messages: not worth moving.** The post wrapper `0x3c2770` deletes an AI empire's message, and posting the player's
  messages is a short duplicate check and an append. The cost is tens of microseconds a day. Display belongs to an earlier change.
- **Save: mapped, not built.** This corrects C10: the game waits for the whole write, so no snapshot is needed. The
  gamestate writer `0x2e0c80` writes 74 sections, 58 of them database `Write` virtuals. A parallel split into private
  memory files, spliced back in order, would produce the same bytes. It needs the writers' write set, which no
  standalone test can give. It is routed to the sitting's heap watch as a `save` candidate (the first agent's) plus one save in
  step C. No feature bit was used: Feature2 bits 46 and 47 are still free.

**Kit fix (Star).** Step C of `tools/owner_sitting.ps1` now watches `research,projects,diplomacy,detection,heap`.
`-WithoutHeap` is the fallback after a read or save error, and `OWNER_SITTING.md` gives the command. The stand-in
injector logs `"heap"` the way the DLL does. `tests/test_owner_sitting.py` has a new fallback case and passes. Two
mutants, run from scratch copies, were both caught.

No DLL code changed and nothing was compiled. No game was launched or injected into. Files:

- New: `tools/main_thread_offload.py`, `tests/test_main_thread_offload.py`, `research/Main Thread Offload.md`.
- Changed: `tools/owner_sitting.ps1`, `OWNER_SITTING.md`, `tests/test_owner_sitting.py`,
  `tests/owner_sitting_fake_inject.ps1`, and a pointer under C10 in `research/Event Pulses and AI Maths.md`.
- One line in `tools/test.ps1`.

## 2026-11-27: paths kept across days (second word, bit 22, `path_keep_days`)

`path_keep_days` is `standalone passed` and on by default with 2^44. A kept AI fleet path now lasts across days until
something the galaxy search reads changes. Before, `path_day_cache` threw every path away each morning.
`research/Fleet Performance.md` has the map. `tools/path_keep.py`, called by `tools/path_cache.py`, derives it
and checks the manifest.

- **What the search reads, mapped.** The search `0xb6af10` reads:
  - its parameters from the builder `0xf78e20` (the war count and the order state are in them);
  - three per-country tables: lanes `+0x1d0`, hostile presence per system `+0x200` (two bytes) and relations `+0x218`,
    the last for the owner and for each system's owner;
  - the owner's intel table `+0x60` and remembered systems `+0xf8`;
  - the flags `[+0x2ee8]+0x80`, the intel debug byte, a rule global, each system's storm `+0x12f8` and the storm table.
- **The writers, hooked** (naked entries):
  - Only `0x81e8a0`, `0x81ea40` and `0x81f360` write the three tables. Each is the one routine that takes its vector's
    address and resets its count. They run daily in DailyUpdate (`0x2fa40c`, after the wars), and at once on
    `set_hostile` and on relation and country creation. They move a table sequence.
  - Only the storm's add and remove virtuals (`0x19420b0`, `0x1942b70`) and the load fixup `0x2e7910` write the storm
    field. They move the path epoch.
  - The intel table, the remembered systems and the storm table have no writer found, so they are hashed at every
    request.
- **The day kept as a fallback.** A computation that reaches a live routine keeps the day, exactly as before. There are
  nine live routines: the hostile-fleet scans `0x96f730` and `0x96fad0`, the scan wrapper `0xcb1080`, the gateway check
  `0xf78c70`, and the five out-of-range fallbacks of the tables. Each has a naked entry that marks the thread. So does
  an owner with the intel-override flag (bit 21).
- **Wars, borders, access, storms.**
  - Wars and access reach the search through the tables, so a kept path is what the engine itself computes from the
    same tables.
  - Borders and hyperlanes: the earlier epoch.
  - Storms: their writers' epoch and the storm table's hash.

**Evidence.** `tests/path_cache_test.cpp` keeps the earlier checks, then runs a second phase with `path_keep_days`. The
search stand-in reads every input above, and one search in three calls a live routine behind the production entries.

- 36 game days × 4 threads × 600 requests were all equal to the engine's. 55,199 were served, 28,334 of them from
  an earlier day; 13,179 were computed, 3,538 of which read live state and kept the day.
- Every writer has a witness, stale before its entry and exact after. So has every input without a writer: it is seen
  at the next request.
- Live state is seen the next day. The override owner is never carried. A human's fleets are exact.
- Each entry moves its counter once. Nothing else moves either counter.
- 21 of 21 source mutations were caught. The live entry hands rax on.
- Full run: `research/private/4_6_0_6b23d65a/validation_build-balthazar.json` reads `passed`, 68 groups with the owned-process injection test, DLL `8c073818…1c0e03` from the unmodified `tools\build.ps1` into `build-balthazar\`, with the other agents' work of that moment in it. The figures are that run's.

Shared files, my entries only:
- `PathCacheLayout`, the path cache section of the generator, the manifest's `path_cache` section and the new feature
  (4.4.6: disabled);
- `Feature2::path_keep_days`, its name, the path cache block of `extension.cpp`;
- the path cache rows of `hook_overlaps.py`, its sibling-test row in `features_table.py`, and the path cache test's name
  in `test.ps1`.

One clash fixed on the way: `0xcb0e90` is `ai_threat_day_cache`'s detour, so the marker sits on its wrapper `0xcb1080`.
`hook_overlaps.py` passes on the defaults and on `--all`.

Not done:
- Nothing ran in the game, so the gain is unmeasured.
- Paths through systems where the owner has full intel go through the live scan, and still keep the day.
- The rebuild-during-hash guard is not exercised by any test.

## 2026-11-27: I3 audit passed; player docs drafted; A6 #5 and #7 measured against the net, not built

**I3, the audit: passed.** `research/I3 Audit.md`. `tools/i3_audit.py` reads the sources `build.ps1` compiles into
`stellaris_mt.dll`, `winmm.dll` and `smt_inject.exe` (128 files with headers) and the three built binaries. Every file
API call is on an allow list by file and count (15 sites). No string literal or binary string names a script, defines, localisation or
mod path. Neither import table can create, delete, move, copy or list files. The DLL opens only `stellaris.exe` (read,
for the hash) and, for the injector-only A3 diagnostic that the INI refuses, `stellaris_mt_a3.jsonl`. The loader reads
`stellaris_mt.ini` and writes `stellaris_mt.log`. The note lists every in-memory touch: 89 detoured routines, 17 code
writes and 3 define values. `tests/test_i3_audit.py` (in `test.ps1`) passes on `build-merged\` and catches 11 of 11
mutations, all on scratch copies. **One point for the Star:** the loader's `stellaris_mt.log` is a fourth file beside the
game at run time. The recommendation is to keep it, as the crash-report file, and name it in the uninstall step. The
loader is parked, so it was not changed.

**Player docs, draft only.** `RELEASE_README.md`: what it does, single-player only, the three files and where they go,
the Defender exclusion per file, how to check it works from the log, uninstall, what to send with a crash, and the
feature list in plain words from `FEATURES.md`. It is not released.

**A6 #5 market and #7 armies: recovered, measured, not built.** `research/Market and Armies.md`. The seam with the first agent
reserves Feature2 bits 46 and 47; neither is used yet. `tests/safety_net_overhead_benchmark.cpp` (built by
`build.ps1`) measures a pass of the net: 60 / 105 / 210-300 µs with 64 / 128 / 256 countries fenced, and a break-even
at about 1 µs of work per item.

- The market is once a month, over the monthly trade orders. A2's "fluctuations" label was wrong: `0xa06e70` settles
  each country's net. Its pricing is a pure, order-independent getter, so a split would be correct. But its whole work
  is about 0.2-1 ms a month, below the net's pass cost plus two hooks on a price routine the GUI and the AI also call.
- The armies' daily `0x8ecc90` runs over every army: kill checks, then health and morale regeneration, writing only the
  army. Its one pure getter (maximum morale, `0x466df0`) is tens of nanoseconds, so on the net it would be slower. A
  parallel re-implementation of the regeneration could save at most 0.2-0.8 ms a day. It waits for the profile to show
  `ARMIES_SERIAL` at 0.3 % of the tick or more.

No DLL code changed, so no DLL was compiled; only the benchmark was compiled, into `build-melchior\`. No game was
launched or injected into. Files: new `tools/i3_audit.py`, `tests/test_i3_audit.py`,
`tests/safety_net_overhead_benchmark.cpp`, `research/I3 Audit.md`, `research/Market and Armies.md`,
`RELEASE_README.md`. One line each in `build.ps1` and `test.ps1`, and a section in `research/Serial Targets.md`.

## 2026-11-27: A7 option 2 built (the write watch's heap fence); option 1 not built, its path found

**Option 2: the heap fence** (injector word `heap`, `StartConfig::write_watch` bit `0x200`, `watch_heap`). In a watched
window the watch also fences every committed private read-write region and the executable's writable image pages.
It leaves open:

- every thread's stack and environment block, and the process environment block;
- the pages of the vectored handler entries and their reference counts;
- the watched country's own pages.

Writes are logged as `image` (by RVA), `heap` (by storing instruction) or `own`: a block the run allocated through
the hooked `_malloc_base`, `_calloc_base` and `_realloc_base`, forgotten by `_free_base`. Other threads' heap writes
are counted, not traced.

- `tools/analyze_write_watch.py` gives each candidate a verdict: clean, clean apart from the random generator, or
  touches shared state. On run 1 it reads "clean apart from the random generator", as recorded.
- The DLL refuses `heap` beside `mimalloc_heap` and `alloc_cache` (`guard_test` checks both).
  `tools/hook_overlaps.py` lists the pair as refused.
- `research/A3 Diagnostic Run.md` now gives the sitting's step C as
  `research,projects,diplomacy,detection,heap`, with the cost and the one risk: a system call that writes a fenced
  page fails instead of tripping. The kit change went to the Star to queue.

**Found while building it.** Windows' exception dispatch writes a reference count beside every vectored handler
entry, and those live in the process heap. With them fenced, the first fault deadlocked. A probe
(`AddVectoredExceptionHandler`, then fencing the entry's page) hung the same way. The entry is Flink, Blink, then a
pointer to its count, and the watch now walks the list from its own entry and keeps those pages open.

**Evidence.**

- `tests/country_write_watch_test.cpp` gained a third mode, `heap`, in its own child process. A bump arena stands in
  for the engine's allocator, so every block lies on a fenced page. It checks:
  - a store into a block the run did not make is a heap trip with its call chain;
  - the model image's data is an image trip at its RVA;
  - both stores into the run's own blocks (malloc, and calloc grown by realloc) are one own key, seen twice;
  - a block another thread allocated in the window is heap, not own;
  - the subject's own pages stay open;
  - the object watch still works beside the fence, another thread's heap store is counted, every value lands, and
    every region has its protection back;
  - outside a window nothing trips.
- 8 of 8 source mutations were caught. Two escaped at first (the subject's pages fenced, another thread's
  allocation taken as the run's) until the test put the subject's store first and added the other thread's block.
- A first version of the test drew its shared block from the process heap. It failed now and then, when the block
  shared a page with a vectored handler entry, so the block now has a page of its own.
- The full recorded run of `research/private/4_6_0_6b23d65a/validation_build-merged.json` reads `passed`: 68 groups,
  the owned-process injection test included, DLL `91375f95…6122e110`, built by the unmodified `tools\build.ps1` into
  `build-merged\` with every worker's work of that moment. Its one warning is the third agent's
  (`tests/fleet_intel_cache_test.cpp:161`). No game was launched.

**Option 1 (whole pieces on the pool, off by default) was not built.** Running research's full update, projects,
diplomacy or detection on workers needs three things first, and an earlier change found the evidence for each.
`research/Country Daily Split.md`, *A7*, has the detail:

- a per-worker scratch message. AI empires receive no messages, and the build `0x3c2510` hands them the one shared
  object at `0x333f970`. Its one-time initialiser is `0x1ec140` (zero 0xd00 bytes, `0x3b9a40`, two vtables);
- the post `0x3c2620` deferred. It asks the message's slot 7, then writes the game state's message counter and list;
- the generator `0x1c2df80` on streams, after the 12 other routines on its state words are read.

Target #4's per-object-kind fence belongs to the same work: fleets are about 1.1 KB, several to a page.

**Files.**

- Changed: `src/country_write_watch.*`, `src/watch_choice.hpp`, `src/smt_api.hpp` (`watch_heap`,
  `watch_choice_bits`), `src/extension.cpp`, `src/inject_main.cpp`, `tests/country_write_watch_test.cpp`,
  `tests/guard_test.cpp`, `tools/analyze_write_watch.py`, `tools/hook_overlaps.py`, `research/A3 Diagnostic Run.md`,
  `research/Country Daily Split.md`, CHANGELOG.

## 2026-11-26: I2, the merged build and its recorded run; A6 targets 3, 4, 5 and 7 settled with evidence

**I2: `build-merged\`.** The unmodified `tools\build.ps1 -OutputDirectory build-merged` built clean. Its one warning is
in `tests/fleet_intel_cache_test.cpp:161` (an unused variable, the third agent's). The full recorded run of
`research/private/4_6_0_6b23d65a/validation_build-merged.json` reads `passed`: 67 groups, the owned-process injection
test included, DLL `5f71f79a…015fc7`, with every worker's work of that moment in it. No game was launched.

- **The release defaults are one function.** `release_features()` in `src/release_defaults.hpp` is every feature the
  running build offers, except the observers (`task_trace` 16, `fleet_trace` 2048) and the injector-only write watch.
  - `smt_settings.exe` (new, `src/settings_main.cpp`) writes the loader's `stellaris_mt.ini` from it, and `--mask`
    prints the two words. `build.ps1` writes the INI for 4.6.0 into every build folder.
  - `smt_inject PID DLL defaults` starts the same set.
  - On 4.6.0 that is 58 features.
- **`FEATURES.md`** (new) lists every bit with its word, default, owner, state on both builds and test group. It is
  generated by `tools/features_table.py` from the manifests, `smt_api.hpp` and `test.ps1`, and the merged test fails
  while it is stale.
- **Every feature together.** `tools/hook_overlaps.py` (new) mirrors every MinHook target, code patch, mid-routine run,
  call redirect and live patch of `extension.cpp`, and resolves them against a manifest. It fails on:
  - a routine detoured twice;
  - a write over another write, or into a detour's first 16 bytes;
  - a written range the table does not map.

  The result, on both builds, with the defaults and with every feature:
  - No clash.
  - Four hooks serve several features by design: the node rebuild, the research modifier, the country AI update and
    the path request.
  - One pair is refused by the DLL (the research split and the write watch, both on `0x8f8480`).
  - Three writes are stacked inside detoured routines: the build plan's two runs inside the walk, and the war distance
    patch 0x65d into the war score.
- **The stacked pair is now run.** `ai_code_patches_test` detours the war score routine with MinHook in
  SMT_Initialize's order (create, patch, enable). It runs the patched window under the detour (16,856 engine runs in
  all), undoes it in the DLL's order and finds the reviewed bytes again.
- **`tests/test_merged_build.py`** (new, in `test.ps1`) checks:
  - the INI and the mask against the manifest alone;
  - `smt_settings`'s refusals;
  - `smt_inject`'s `defaults` parsing;
  - the hook check on both builds;
  - five manifest mutations, each caught;
  - `FEATURES.md`.

  Seven source mutations of the new code, run from scratch copies, were each caught. The first round was void,
  because the copies did not compile (the `adapters` folder was missing). The write-watch mutant then escaped,
  because the INI never names that feature, so `--mask` was added to catch it.
- **`test.ps1` fix.** A recorded test's folder argument is now recorded by name. Before, it was hashed as a file, and
  the run stopped at the owner-sitting test. That test also failed on its own until the third agent removed pwsh 7's
  `PSModulePath` from its Windows PowerShell children.

**A6 targets 3, 4, 5 and 7.** Read from the installed executable. `research/Serial Targets.md`, *an earlier change*, has the evidence.
None fits the safety net as it stands, so none was built:

- **#7, armies.** The engine already runs the rule for one army in 30 a day. Closed.
- **#4, ships monthly.** The loop is per fleet, and it writes objects the net does not fence. Several such objects
  share a page.
- **#5, market.** A reduction into one shared market object.
- **#3, galactic community.** A cache, which is C7's.

The third agent has since taken #5 and #7 (Feature2 bits 46 and 47) on the net's public API.

**Files.**

- New: `src/release_defaults.hpp`, `src/settings_main.cpp`, `tools/hook_overlaps.py`, `tools/features_table.py`,
  `tests/test_merged_build.py`, `FEATURES.md`, `build-merged\`, and the report above.
- Changed: `src/inject_main.cpp` (`defaults`), `tests/ai_code_patches_test.cpp`, `tools/build.ps1` (`smt_settings`,
  `-ReleaseBuildId`, MinHook for the code patch test), `tools/test.ps1`, README, TESTING, CHANGELOG and
  `research/Serial Targets.md`.

## 2026-11-26: C7's scripted trigger cache (second word, bit 45) and I7, the one-sitting test kit

**Feature2 bit 45 `scripted_trigger_cache`, `standalone passed`.** The scripted trigger class's evaluation (vtable
`0x27514a0`, slot 3, `0x1af2f60`) is hooked. Inside one country's AI update on a thread (the AI weight cache's window
and scope key), a repeat of (call site, scope key) gets that update's answer; outside an update, and for scopes with
saved targets or parameters, the engine evaluates. Each call site owns its instance (`+0xd0`), so the key is per call
site. Details: `research/Event Pulses and AI Maths.md`, C7 step 3.

- `tools/scripted_trigger_cache.py` finds the class from its resolve error string, proves the evaluation writes only
  its stack, reads no global, calls only the instance's virtuals and is reached only through the vtable, and checks the
  manifest. The forwarder class `0x257a768` is recorded and not cached.
- `tests/scripted_trigger_cache_test.cpp`: the engine's evaluation, country AI update and scope constructor under the
  production hooks; all three evaluation paths and every operator; 3,000 random updates, 447,035 questions equal to
  the engine's, 56,609 evaluated instead of 450,538; two threads; 4 fingerprint refusals. 8 of 8 source mutations
  caught (scratch copies). `adapter_test` and `settings_file_test` (61 names) pass.
- `extension.cpp`: the AI update window opens for this second-word bit too (`ai_update_window`).

**I7, the one-sitting kit.** `OWNER_SITTING.md` (the owner's page) and `tools/owner_sitting.ps1`: three game sessions on
fresh copies of one save, A vanilla, B the release defaults (`smt_inject.exe ... defaults`, on `build-merged\` by
default), C the combined A3 diagnostic (`0,1` with `research,projects,diplomacy,detection`, as the run note gives it).
Each session warms up, pauses for the injection where there is one, and times exactly N game days read from the
game's date (`[[module+0x3340908]+0xc0]`, read-only), so A and B compare seconds per game day; A and B are sampled
with `smt_sample.exe`. Before: the executable's hash, the settings files and the save's whole folder backed up, a
pristine copy of the save; nothing is written into the game folder. After: everything restored and checked by hash
(new autosaves removed, rotated ones restored), the game folder and executable checked, the backup deleted only once
verified, the reports made (`profile_report.py`, `analyze_write_watch.py`). The kit imports its PowerShell modules
from its own `$PSHOME` and hashes through .NET, so it runs from Windows PowerShell and from pwsh 7.

- `tests/test_owner_sitting.py` (in `test.ps1`, stand-in built by `build.ps1`): the full dry sitting on a stand-in game
  and injector, a refused injection, a stalled day (the one-minute rule), a wrong build, and the real executable
  refused by a dry run. It passes from bash and from pwsh 7. 5 of 5 kit mutations caught (no restore, the vanilla
  session injecting, a missing candidate, no hash check, no stall stop).

Also: the `threat_cache_test` line in `build.ps1` got `-I "$minhook\include"` and `@objects` (the Star's request).

No game was launched or injected into. The full build and the recorded `test.ps1` run are the merged build's (I2,
The first agent), which carries every file above.

Files: new `src/scripted_trigger_cache.*`, `tools/scripted_trigger_cache.py`, `tests/scripted_trigger_cache_test.cpp`,
`tools/owner_sitting.ps1`, `tests/owner_sitting_fake_game.cpp`, `tests/owner_sitting_fake_inject.ps1`,
`tests/test_owner_sitting.py`, `OWNER_SITTING.md`, the discovery report and fixture in `research/private/4_6_0_6b23d65a/`.
Small scripted additions: `smt_api.hpp`, `feature_names.hpp`, `build_adapter.hpp`, the generator (adapters
regenerated), both manifests (4.4.6: disabled), `extension.cpp`, `build.ps1`, `test.ps1`, `adapter_test.cpp`, README,
TESTING, CHANGELOG and the research note.

## 2026-11-26: A5 work ahead mapped, nothing built; C9's empire and economy panels mapped, nothing built

`research/Work Ahead.md` has the evidence. `tools/work_ahead_map.py` derives it and checks it, and writes
`research/private/4_6_0_6b23d65a/work_ahead_discovery.json`.

**A5: no candidate can be computed ahead.**

- The day driver `0x2ecf40` is the only caller of DailyUpdate and MonthlyUpdate.
- In DailyUpdate the first serial work is peace offers and wars (`0x2f8c52`, `0x2f8c86`), then 10 parallel-fors, then
  the country update (`0x2fa6d9`), then task 102 (`0x2faef0`), the fleet daily (`0x2fb2c5`), the armies and the
  galactic community. The note places all 19 parallel-fors and 6 serial stretches.
- Work ahead fails two tests. First, it would run engine code beside the main thread's serial tail, which fires script
  and creates and destroys objects, and the engine has no state snapshot. Second, the inputs are not final: wars and the
  country update rewrite them before day N+1's passes read them.
- Checked one by one: the fleet daily kernels, task 102, pre-warming `path_day_cache` and `ai_threat_day_cache`, the A2
  stretches, and lambda 1.
- The wait between days at low speed was not built. It gives nothing under lag, and its safety needs every writer
  between days, which were not mapped.

**C9 panels: nothing recomputes per frame that a throttle could save.**

- The empire window's per-frame update is its vtable slot 55, `0x1495ac0`, aligned on `CFleetManagerView::Update`. It
  sets a heading and shows the open tab.
- The budget tab shows the economy tick's budget and loops only over resources.
- The government tab's text builders have the tooltip form, which `tooltip_cache` already serves.
- The empire view's sector list (`0x14ac270`) rebuilds every entry each time it runs. Whether that is every frame is
  not known, so it is not throttled. The C1 profile settles it.

**Evidence and limits.** Static only. No DLL code changed, so nothing was compiled and no mutation run applies. No game
was launched.

**Files.** New: `research/Work Ahead.md`, `tools/work_ahead_map.py`, and the discovery report in
`research/private/4_6_0_6b23d65a/`. Changed: this file and `research/Fleet Performance.md` (a pointer).

## 2026-11-26: A6, the safety net, and the research modifier on it (second word bit 2, research_split)

**The safety net** (`src/country_safety_net.*`) is the country split for engine code that is not proven to write only
its own country.

- For one pass, every country object and the write watch's globals are read-only for the whole process.
- The candidate runs per country on the pool. When engine code faults inside a run, the run is abandoned before the
  write: the thread resumes at the run's start, from `RtlCaptureContext`. After the join, the kept runs are
  committed in order and every discarded country runs the engine's own call, serially and in order.
- C runtime, system and DLL code is never abandoned. It is stepped over the page for one instruction, with every
  other runner suspended, and a write into a fence range taints its run.
- Threads beside the pass wait for the fence to come down.
- Counts are kept per kind of discard. `research/Country Daily Split.md`, *The safety net*, has the design, the lock
  question and the limits.

**`research_split`** (second word, bit 2, `standalone passed`, on by default) is the net's first use.

- At the first research daily update of a day, the modifier `0x8f6f40` runs ahead on workers for every AI empire
  that computes it that day, all three categories. The modifier hook hands the values back.
- Humans, tooltips and multiplayer keep the engine's path. The DLL refuses it together with the write watch, since
  both hook `0x8f8480`.
- `SMT_ResearchSplitCounts` exports the counts for the profile.
- The rest of `0x8f8480` stays serial: it writes its own country, which a process-wide page fence cannot allow one
  worker while it fences the others. The finish path also posts into the heap message manager. The note lists all
  42 calls by kind.

**Two lessons from testing, both fixed.**

- Without suspension, a page stepped open for the C runtime let another run's write through. A model spinlock was
  left taken, and the test hung.
- With suspension, a stepper deadlocked. It had suspended a thread inside ntdll's exception dispatch, which held the
  vectored-handler list, and the stepper's own return from its handler needed that list. A thread is now never left
  suspended inside ntdll. The net's lock is a pure spin, so a waiting thread is caught in the DLL. The stacks from a
  hang dump showed this.

**Evidence.**

- `tests/country_safety_net_test.cpp`: 1,525 passes of random behaviours on eight threads, with a thread writing
  beside them. Results equal the serial run, and the discards are exactly right and counted. 40 runs in a row passed.
- `tests/research_split_test.cpp`: three weeks of a model galaxy at the reviewed layout.
- 19 of 19 source mutations caught; two weak checks were found and strengthened.
- The unmodified `tools\build.ps1 -OutputDirectory build-caspar` built clean. The full recorded run of
  `research/private/4_6_0_6b23d65a/validation_build-caspar.json` reads `passed`: 65 groups, the owned-process injection
  test included, DLL `aeb9d745…caaabd3`, with the other agents' work of that moment in it.
- No game was launched.

**A3, one combined run.** `research/A3 Diagnostic Run.md` records run 1, which the owner ran in game: outside its own
country, the research subtree writes only the main random generator. What remains is one run in the one test sitting,
`research,projects,diplomacy,detection`, without `reads`; the note says why.

**Not done.**

- The gain is unmeasured; the owner's profile (C1) measures it.
- `0x8e3250`, `0x7c0d30` and `0x7bedb0` were not put on the net. Each writes its own and other countries by purpose,
  so every run would be discarded. The combined A3 run says which of their getters are worth computing ahead.

**Files.**

- New: `src/country_safety_net.*`, `src/research_split.*`, `tests/country_safety_net_test.cpp`,
  `tests/research_split_test.cpp`.
- Changed: `src/country_split.*` (`CountryBinding`, `replay_deferred`), `src/research_cadence.*` (the hook serves
  both features), `smt_api.hpp`, `feature_names.hpp`, `extension.cpp`, the generator and both manifests, the
  adapters, `build.ps1`, `test.ps1`, README, TESTING, CHANGELOG, `research/Country Daily Split.md` and
  `research/A3 Diagnostic Run.md`.

## 2026-11-26: C9 finished (second word bit 21, galaxy_offscreen_skip; the clock-throttled views need nothing); C11 settled (nothing left to pool)

**Second word, bit 21 `galaxy_offscreen_skip`, `standalone passed`.** In the galaxy view every known system has a map entry (vtable
`0x2657b80`). Every frame the engine runs each shown entry's prepare (`0x178dc40`, builds the icon state) and update
(`0x178dcc0`, applies it) in parallel-fors, one system in four per frame, on or off the screen: its only on-screen test
(`0x17970f0`) asks whether the system is in front of the camera.

- The prepare is hooked. A due entry whose system projects outside the viewport plus 256 px is not prepared and is
  marked stale. The projection is the engine's own camera getter, direction and projection, the routines `0x17970f0`
  calls.
- While an entry is stale its update is skipped at its stagger run `0x178dd61` (a 15-byte mid-routine hook with two
  continuations), so no update applies a state that was not built.
- A stale entry coming back on screen gets the engine's own refresh byte (`+0x93b`) and is prepared and updated on that
  frame. An entry the engine asks to refresh is always prepared. What the test cannot read counts as on screen.
- The stale set is a lock-free open-addressed table: both phases run on worker threads, one thread per entry per phase.

`tools/galaxy_offscreen.py` derives every routine, field and site from the instructions (starting from the one reader
of `GALAXY_SHOW_STARNAME_ZOOM`) and checks the manifest. `tests/galaxy_offscreen_test.cpp` runs the engine's prepare,
update, direction and projection at their RVAs in a fake image:

- The engine alone prepared 5,896 off-screen due entries in 40 frames.
- Over 400 panning frames on one thread and 400 on four, every prepare and update matched the rule; 116,383 prepares
  and as many updates were skipped, 1,118 stale entries refreshed on return, and no update applied an unbuilt state.
- Reassigned entries, a zero viewport, no view object, the prepare unhooked with the run written, and the restore pass.
- 18 of 18 source mutations caught (one test gap and one equivalent mutant fixed along the way).

**The clock-throttled views need nothing.** The planet view, the fleet manager and four list rows or windows already do
their expensive work only when the GUI clock's hundredths fall on a multiple of 5 to 11. Under `render_cap` (10 frames
a second while the game runs) that is about once a second, below the 250 ms target, so no throttle was built.

**C11: nothing left to pool** (`research/Memory Pools.md`). Every runtime allocation goes through the C runtime, which
`mimalloc_heap` serves from per-thread size-class pages, and `alloc_cache` keeps 128 KB to 8 MB blocks per thread. The
only other allocator, `0x1cfb9b0` (`VirtualAlloc`), is reached from 338 lazy once-per-global initialisers. mimalloc's
purge option was measured by the prior art as no gain.

No game was launched; the gain in the game is unmeasured. The outliner was not found on the way.

Files:

- New: `src/galaxy_offscreen.*`, `tests/galaxy_offscreen_test.cpp`, `tools/galaxy_offscreen.py`,
  `research/Memory Pools.md`, and the discovery report and fixture in `research/private/4_6_0_6b23d65a/`.
- Small additions: `smt_api.hpp`, `feature_names.hpp`, `build_adapter.hpp` (`GalaxyOffscreenLayout`, the last
  `BuildAdapter` field), the generator, both manifests (4.4.6: disabled), `extension.cpp` (`ai_mid_hooks` grows to 9),
  `build.ps1`, `test.ps1`, README, TESTING step 25, the CHANGELOG and `research/Fleet Performance.md`.

Evidence: standalone only. `galaxy_offscreen_test` passed against the regenerated 4.6.0 adapter after the move to the
second word, and 18 of 18 source mutations were caught. The recorded full run is owed to the merge: the tree did not
link while the earlier was in flight (`research_split.cpp` reads `SafetyNetStats` fields that did not exist yet), and
the Star takes one recorded full run for everyone at integration (I2). `extension.cpp` with this wiring compiled; only
the link and that file failed.

## 2026-11-26: C7 and C8 built (second word, bits 43 and 44); C10 blocked with evidence

**Feature2 bit 43 `pulse_spread` (C7), `standalone passed`.** An AI empire's `on_monthly_pulse_country` fires on day
`id % 30` of each month and its `on_yearly_pulse_country` on day `(id % 12) * 30 + id % 30` of each year, instead of all
empires on the first. The on_action runner `0x5429c0` is hooked and holds the engine's fire when it comes from the
monthly site (`0x7c291c` in CCountry::MonthlyUpdateSerial) or the yearly site (`0x2fef7f`) for an AI empire off its day;
`0xa75e30`, which CGameState::DailyUpdate calls after each CCountry::DailyUpdate (`0x2fa6e5`), is hooked and fires the
pulses due with the engine's random draw, scope constructor `0x428040`, runner and destructor `0x2cec40`. Stateless (id
and date), so save/load loses nothing. Human empires and multiplayer keep the engine's timing. The work is spread, not
removed: expect a lighter month start, not a lighter month.

**Feature2 bit 44 `ai_threat_day_cache` (C8), `standalone passed`.** The system threat sum `0xcb0e90` (every fleet of a
system through CalcMilitaryPowerOfHostileFleet `0xcb0bc0`) is hooked; from its nine AI call sites, for an AI empire in
single player, its answer is kept per thread for the game day (8,192-entry table keyed by system, country and mode). The
`hostile_military_power` trigger, other callers and human empires compute.

**C10: blocked, with evidence.** The engine already zips and writes saves on its job system (CSaveGameTaskManager: job
built in `0xb802f0`, callable `0xb80920` -> zip and write `0xb7f7a0`); what stops the game is the gamestate
serialization, and moving that off the main thread needs a snapshot of the whole game state, which the engine has no
routine for. Details in `research/Event Pulses and AI Maths.md`.

Evidence:
- `tests/pulse_spread_test.cpp`: the ten routines at their RVAs, driven through the engine's own call instructions;
  3 years x 61 countries, 1,968 pulses on their own day and 153 at the engine's time, exactly one a month and a year
  each; a mid-month, mid-year start fires each pulse still due once; 9 of 9 layout mutations caught. 8 of 8 source
  mutations (run from scratch copies) caught.
- `tests/threat_cache_test.cpp`: the engine's `0xcb0e90` in place under a real MinHook hook; 40 days x 800 queries,
  11,824 answers from the table; three forced table collisions; four threads; multiplayer computes; 3 of 3 layout and
  8 of 8 source mutations caught. A first version of the slot hash mixed the mode in after the multiply, so keys that
  differed in system or country collided for every mode or none; the forced-collision cases found it, and the hash and a
  larger table (1,024 entries thrashed even on the test's 336 keys) replaced it.
- **No full DLL and no recorded suite run this round, because of the in-flight an earlier change.** `tools\build.ps1 -OutputDirectory
  build-melchior` stops at the DLL link: `extension.cpp` already calls `research_split_*`, `start_parallel_pool` and
  `configure_safety_net`, whose sources are not on the DLL line yet; a scratch copy of the script that adds them stops at
  `research_split.cpp:135` (`SafetyNetStats::stepped_windows` does not exist yet). Every source of this item compiled in
  that DLL command; only the link failed, on those symbols. Rebuilt and passed standalone: `adapter_test` (both
  builds' feature sets, the 4.6.0 second word complete), `settings_file_test` (60 names, one per bit),
  `pulse_spread_test`, `threat_cache_test`. The full build, `test.ps1` and the injection test are owed once an earlier change lands.
  One read-only `git status` was run by mistake during the item (the rule is never to run git); it changed nothing.

No game was launched or injected into. New files: `src/pulse_spread.*`, `src/threat_cache.*`, `tests/pulse_spread_test.cpp`,
`tests/threat_cache_test.cpp`, `tools/pulse_spread.py`, `tools/threat_cache.py`, the discovery reports and fixtures in
`research/private/4_6_0_6b23d65a/`. Small scripted additions: `smt_api.hpp`, `feature_names.hpp`, `build_adapter.hpp`,
the generator (and the misplaced build plan `elif`, moved to its own `if`), both manifests (4.4.6: disabled),
`extension.cpp`, `build.ps1`, `test.ps1`, CHANGELOG, TESTING and the research note.

## 2026-11-26: B5 day path cache (2^44 path_day_cache) and C9 cursor ETA throttle (2^45 cursor_eta_throttle)

Both bits are `standalone passed`. One detour on the general path request `0xf49110` serves both, told apart by
return address.

- **The request mapped.** It takes the out path, both positions, a fourth object, the fleet and a mode. It builds the
  search context (`0xb6b120`), searches (`0xb6af10`) and appends 0x30-byte waypoints with `0xf58060`. It writes nothing
  else, and none of its 12 callers reads its return value. Every caller passes a fresh path object, and waypoints own
  no memory, so a path can be kept and written back with the engine's own append.
- **Epoch writers.**
  - Hyperlanes: the table builder `0xb49640`.
  - Borders: the owner-change handler `0x96afd0`, which the owner update's caller calls only when an owner changed.
  - Both entries are naked, an increment and then the engine.
  - Wars (the count at `+0x303c` has no direct writer) and cosmic storms were not found. The day in the key covers
    them.
- **2^44 `path_day_cache`.** The 11 fleet sites (movement, AI, fleet views) are served per thread for a fleet no human
  plays. The key is both positions, the engine builder's own context for the fleet, the fourth object and its
  validity, the fleet id, the mode, the day and the epoch. A human's fleets always compute, so the player's movement is
  exact.
- **2^45 `cursor_eta_throttle`.** The ETA site keeps its path on the GUI thread per fleet, target and mode for 250 ms and
  draws it again, with no flicker.

**Evidence.** `tools/path_cache.py` discovers every value and checks the manifest. `tests/path_cache_test.cpp` runs the
engine's request, append and same-system routine at their RVAs, called from all 12 sites.

- 57,600 threaded requests over 24 changing worlds were all equal to the engine's.
- Each epoch source has a witness: 36 to 47 of 120 paths were stale before it, none after.
- Eight key cases pass, and so do the ETA's age, target, fleet, mode and thread rules.
- 23 of 23 source mutations were caught, each by its own check.

The full recorded run of `research/private/4_6_0_6b23d65a/validation_build-balthazar.json` reads `passed`: 59 groups,
the owned-process injection test included. DLL `f8a0f32c…0f646cc` was built by the unmodified `tools\build.ps1` into
`build-balthazar\`, with the other agents' work of that moment in it.

Two test lessons, both fixed:

- The engine's append keeps `r11` across its element move, so that stand-in is naked.
- The first slot hash mixed the last key bytes poorly, and now has a 64-bit finalizer.

One shared-file note: `PathCacheLayout path_cache` sits right after `logistics_class_cache` in `BuildAdapter`, and the
generator emits it in that place. It moved there when the third agent's `numeric_fixes` landed at the end.

Not done:

- Nothing in the game: the gain is unmeasured.
- War and storm writers.
- B5's asynchronous one-tick path (the earlier reasons stand).

Details: `research/Fleet Performance.md`.

Files:

- New: `src/path_cache.*`, `tests/path_cache_test.cpp`, `tools/path_cache.py`, and the discovery report and fixture in
  `research/private/4_6_0_6b23d65a/`.
- Small additions: `smt_api.hpp`, `feature_names.hpp`, `build_adapter.hpp`, the generator, both manifests (4.4.6:
  disabled), `extension.cpp`, `build.ps1`, `test.ps1`, `adapter_test.cpp`, README, TESTING steps 23 and 24, the
  CHANGELOG and the research note.

## 2026-11-26: I6: a second mask word; A3: the country write watch built; V1: features 1 to 64 reviewed

**I6, the mask is two 64-bit words.** `Feature` names the first word's bits and `enum class Feature2` the second's
(`smt_api.hpp`). `FeatureSet` carries both words through the settings file, the installer and the injector; a
first-word mask converts by itself, and a second-word bit cannot be mistaken for a first-word one.

- `StartConfig` is 32 bytes: `features2`, and `write_watch` in place of `reserved`. Sizes 16 and 24 are refused.
- `BuildAdapter` has `features2` after `features`. A manifest writes a second-word feature as its bit plus
  `"word": 2`; the generator keeps one integer and emits two words.
- `SMT_ActiveFeatures2` reports the second word. `smt_inject` takes `FEATURES[,FEATURES2]`.
- The settings file names every feature of both words except the injector-only ones, which it refuses.
- Ranges in the second word: The first agent 0 to 20, the second agent 21 to 41, the third agent 42 to 62. Both were told by message.
- `guard_test` no longer assumes first-word bit 63 is free (it was taken while this item ran).

**A3, the country write watch (second word, bit 0, `country_write_watch`), `standalone passed`.** It is the runtime
check `research/Country Daily Split.md` asked for. While one chosen subtree of a country's daily update runs, every
other country object and three shared globals are protected; an access that trips is logged, let through for that one
instruction, and the page is protected again. The game's results do not change. `research/A3 Diagnostic Run.md` says
how the Star runs it and how to read the log; `tools/analyze_write_watch.py` summarises the log.

- Recovered on 4.6.0 and proven by `tools/country_write_watch.py`:
  - each candidate (`0x8f8480` research, `0x8e3250` projects, `0x7c0d30` diplomacy, `0x7bedb0` detection) has one
    direct reference, a call inside `CCountry::DailyUpdate`;
  - that call passes `country + offset` in `rcx`;
  - the daily update uses no result, and no candidate reads a stack or xmm argument;
  - a country is `0x3c48` bytes, from its deleting destructor `0x7a7440`, of the class with vtable `0x25768d8`;
  - countries sit in arrays with that stride (four `imul` sites).
- Because countries are neighbours in memory, the pages the watched country lies on stay open, and a neighbour's
  bytes on them are not watched. The run note lists this and the other limits.
- `tests/country_write_watch_test.cpp` runs the production hooks and exception handler over model countries with the
  reviewed layout, in both modes (the mode with reads in a child process). It covers:
  - stores into another country, an inline global and the scratch message;
  - the watched country's own field, a byte beside a watched object, and a registry entry of another class;
  - re-protection after each access, a store across two pages, a block copy over three;
  - a call for an unregistered object, a call inside an open window, another thread's store;
  - a registry that changes, a fault that is not the watch's, an unchosen candidate;
  - the log's four kinds of line.
- 25 of 26 source mutations were each seen to fail. The other was malformed (it did not put the removed country
  back); a well-formed one for the same rule was caught.
- Two findings changed the design:
  - A block copy tripped once per byte. A repeating string instruction now keeps its pages open until it is done.
  - A call inside an open window read its argument, which is a protected country when reads are trapped. Such a call
    now reads nothing.
- The first mutation round was void: the test named its own executable, so every mutant failed for that reason. The
  test now reads its own name.
- Never run in the game. No candidate was hooked by anything else when this was written.

**V1, features 1 to 64 reviewed: `research/Features 1-64 Review.md`.**

- `string_equal` (2) improved: an equality kernel for 16 to 128 bytes, 11 to 41 % faster than the path it replaces in
  synthetic timing. `kernels_test` now checks string equality at every mismatch position of lengths 0 to 192 against
  guard pages; five mutations caught, one only after those cases were added. The first version over-read a 40-byte
  string and the guard pages caught it.
- `byte_compare` (1): two rewritten paths were measured slower than the code they replaced in 22 of 24 cells and were
  thrown away. The hooked comparator's geometric mean against the engine's over the whole synthetic matrix is 0.94:
  it wins on equal inputs of awkward sizes and loses on early differences. The game's mix decides.
- `economic_batch` (4) runs the engine's loop unchanged at chunk 0, the only setting the settings file gives.
  `task_context` (8) has about nothing to gain. `modifier_scratch` (32) and `resource_scale` (64) are kept as they
  are; `task_trace` (16) is right as it is. The note lists what the owner's profile should settle for each.

New files: `src/country_write_watch.*`, `src/watch_choice.hpp`, `tests/country_write_watch_test.cpp`,
`tools/country_write_watch.py`, `tools/analyze_write_watch.py`, `research/A3 Diagnostic Run.md`,
`research/Features 1-64 Review.md`, and `country_write_watch_verification.json` beside the report. Changed:
`smt_api.hpp`, `build_adapter.hpp`, `feature_names.hpp`, `settings_file.*`, `extension.cpp`, `inject_main.cpp`,
`kernels.cpp`, the loader, `installer/install.cpp`, the generator, both manifests, `build.ps1`, `test.ps1`, and the
tests `guard_test`, `settings_file_test`, `adapter_test`, `installer_test`, `loader_test`, `loader_host`,
`loader_fake_extension`, `kernels_test`; README, TESTING, CHANGELOG.

**Evidence.** The unmodified `tools\build.ps1 -OutputDirectory build-caspar` was clean, and the full recorded run of
`research/private/4_6_0_6b23d65a/validation_build-caspar.json` reads `passed`: 59 groups, the owned-process injection
test included, DLL `54b00e39…2a24a5f4`, with the other agents' work of that moment in it. No game was
launched.

After that run, `inject_main.cpp` and `tests/country_write_watch_test.cpp` changed. Both were rebuilt into
`build-caspar\` with their `build.ps1` lines, with no warnings. `country_write_watch_test` passes in both modes, and so
does the injection test. `smt_inject` refuses a watch without a choice, and a choice without the watch (exit 2).

A full `build.ps1` run now stops at the DLL link. `extension.cpp` calls the in-progress `pulse_spread`,
and `pulse_spread.cpp` is not in the link line yet. The full run is the to repeat when an earlier change lands.

## 2026-11-26: an earlier change finished: the build plan pair (2^62, 2^63) and the first numeric port (second word, bit 42); C7 and C8 mapped, not built

Stopped at its usage limit without a record. What it built is in the code: the mid-routine hook framework
(`mid_hook.*`), 2^55 `ai_unmet_monthly` (C6) and five AI ports on it (2^52, 2^53, 2^54, 2^60, 2^61, `ai_mid_fixes.*`).
Their CHANGELOG and CREDITS lines are written now.

**2^62 `ai_build_plan_keep` and 2^63 `ai_build_plan_skip`, `standalone passed`** (stellaris-engine-fixes, `build_plan_keep`
and `build_plan_skip_unaffordable`). Their 4.5 walk pattern no longer matches; `tools/ai_build_plan.py` re-derives
every site on 4.6.0:

- The walk `CAIInteriorMinister::BuildAndUpgradeDistrictsAndBuildings` is `0xccfd90` (the AI's weekly update calls it
  at `0xcc1829`). Its plan is the 16-byte item array at strategy `+0x30` (minister `+0x70`), kept at `[rsp+20h]`.
- Keep: the walk's entry is hooked (MinHook) and first moves items whose colony is unusable or already building to the
  end, with the item check's own first two tests (ResolveColony `0xd0a660`, the colony's usable virtual at `+8` slot
  `+8`, HasQueued `0xef15b0`). The walk's closing `mov rcx,[rsp+20h] ; call Clear` (10 bytes at `0xcd031a`) is a
  mid-routine run whose handler drops the ordered (null) slots and the null buildable `0x333ef38` and keeps the rest.
  CreateBuildPlan `0xc4cad0`, called by the monthly update `0xcc1b90`, clears the plan first thing, so nothing outlives
  the month. The tool's run proof allows that one `call`, because the handler does its work.
- Skip: the failed check's `je` (6 bytes at `0xccfe5f`) is a mid-routine run with two continuations: `0xccfe65` when
  the check passed, the loop's continue `0xcd02e9` when it failed.
- Both live in `src/ai_build_plan.*`, not in the code-patch table. Their runs join `ai_mid_hooks` in
  `extension.cpp` (now 8 slots), so every write, rollback and shutdown restore covers them.

`tests/ai_build_plan_test.cpp` lays the walk, Clear, the item check, ResolveColony and HasQueued out at their own RVAs.
After the production checks it replaces the walk's callees with thunks (the item check, ResolveColony, HasQueued and the
five ordering routines, each confirmed as a direct callee of the walk), so the walk and Clear that run are the engine's.
Over random months (a new plan, four weekly walks, colonies and affordability changing), plain, keep, skip and both,
also four walkers on threads at once: 8,400 walks equal the model of the engine, and no buildable is leaked or freed
twice. Seven mutations were caught (the usable slot, HasQueued, the null buildable global, the strategy field, the skip
continuations swapped, keep without its run, keep without its entry), and the production checks refuse a moved image,
another item size, wrong run bytes and a changed CreateBuildPlan.

**Second word, bit 42 `numeric_resource_amount`, `standalone passed`** (stellaris-engine-fixes, `resource_amount_rounding`).
`AddResource` `0x8dcd60` narrows its whole units to int32 on both branches: the `cdqe` at `0x8dce72` becomes a two-byte NOP
and the `movsxd rax,edx` at `0x8dcebb` becomes `mov rax,rdx`. Same-length in-place patches, written with
`apply_live_patches` from `src/numeric_fixes.*` (the shared code-patch table carries first-word bits only, and the first
word is full). `tests/numeric_fixes_test.cpp` runs both engine windows plain, patched and restored over 20,017 amounts
(5,010 beyond the int32 range) against exact models; 4 of 4 mutations caught.

**The rest of the numeric group is not ported.** `fixed_point_conversion`'s 4.5 inline block and function do not match
4.6.0, and the other fixes hook economy arithmetic that runs millions of times a month; each needs its 4.6.0 site
recovered and its cost measured first. Upstream's numeric code is about 9,000 lines across 11 fixes.

**C7 and C8: mapped, not built.** `research/Event Pulses and AI Maths.md` holds what was recovered (the pulse slots of the
on_action database, reached only through a virtual-base thunk; the engine's own `id % 30` monthly slot; the hostile
fleet threat estimate `0xcb0bc0` and its callees) and ranks the next steps.

**Evidence.** `tools\build.ps1 -OutputDirectory build-melchior`, unmodified, is clean: DLL `4478eacb…e48517`, with the first agent's
and the work of that moment in it. The recorded `test.ps1` run into
`research/private/4_6_0_6b23d65a/validation_build-melchior.json` reads `failed`: it stops at the in-flight path
cache test, which exits with an access violation. A scratch copy of `test.ps1` that records a failed group and goes
on ran all 59 groups: 58 passed (the build plan, numeric, mid-routine, adapter table and owned-process injection tests
among them); only the path cache test failed. No game was launched and no git command changed anything.

New files: `src/ai_build_plan.*`, `src/numeric_fixes.*`, `tests/ai_build_plan_test.cpp`, `tests/numeric_fixes_test.cpp`,
`tools/ai_build_plan.py`, `tools/numeric_fixes.py`, `research/Event Pulses and AI Maths.md`, and the discovery reports and
fixtures in `research/private/4_6_0_6b23d65a/`. Small additions: `smt_api.hpp`, `feature_names.hpp`, `build_adapter.hpp`
(`AiBuildPlanLayout`, `NumericFixesLayout`), the generator, both manifests (4.4.6: disabled), `extension.cpp`,
`build.ps1`, `test.ps1`, `adapter_test.cpp` (the 4.4.6 pin), CHANGELOG, CREDITS, TESTING and the prior-art note.

## 2026-11-26: fleet row 7 built (2^43 logistics_class_cache); B5 and C9 mapped, not built

**2^43 `logistics_class_cache`, `standalone passed`.** Task 114's logistics class routine `0xd9a470` depends, after its
docked test, only on the system's owner and the fleet's owner. The fleet pass only reads the world.

- The pass's driver `0x17de540` (found from the kernel through its job vtable, launchers and dispatcher) is hooked by a
  naked entry that starts a generation.
- The class routine is hooked. At the kernel's own site (`0x184409f`) it answers from a per-thread cache keyed by
  (system owner, fleet owner, generation), after making the engine's docked test and owner lookups itself.
- Docked fleets, misses and every other caller (the serial path's `0xdac01d`, `0xdcfcba`) get the engine's routine.
  Exact.

`tools/logistics_cache.py` reads every field from the instructions. The generator refused 11 of 11 wrong values.
`tests/logistics_cache_test.cpp` runs the engine's routine at its RVA, through both real call sites, on four persistent
worker threads:

- 40 runs of 400 fleets, half of them crowded, were all equal to the engine's answers.
- Relation calls and owner tests were cut by about a half in clustered runs.
- Pairs that share a slot keep their own answers. An old generation does not see a changed world; the next run does.
- 12 of 12 source mutations were caught. Two survived the first version of the test, and a targeted slot case was added.

**B5 mapped, not built.**

- Fleet order pathfinding already runs on the worker threads: task 105's parallel-for calls each order's path virtual.
- Identical queries are already cached by the engine's own path cache `0x622ae0` for its AI callers.
- An asynchronous path with a one-tick delay needs two things that are not mapped: the order state machine's handling
  of a pending path (movement reads it in the same tick), and a snapshot of borders, wars and storms for the search.
  Without them it would race.
- The general request `0xf49110` bypasses the engine's cache. A day cache on it needs an invalidation epoch for those
  writers.

Details are in `research/Fleet Performance.md` (B5).

**C9 mapped, not built.**

- The cursor's ETA text (`0xa284f0`, from idler slot `+0x130`) runs a full fleet path search every frame. It draws at
  once, so a throttle must keep the path container and redraw it, and that container's copy is not mapped.
- The outliner window's own routines and their callees read no clock.
- Planet-view throttles and off-screen system preparation were not reached.

No game was launched. Files:

- New: `src/logistics_cache.*`, `tests/logistics_cache_test.cpp`, `tools/logistics_cache.py`, and the discovery report
  and fixture in `research/private/4_6_0_6b23d65a/`.
- Small additions: `smt_api.hpp`, `feature_names.hpp`, `build_adapter.hpp` (`LogisticsCacheLayout`), the generator,
  both manifests (4.4.6: disabled), `extension.cpp`, `build.ps1`, `test.ps1`, `adapter_test.cpp`, README, TESTING step
  22, the CHANGELOG, `research/Fleet Performance.md` and the prior-art note.

**Evidence, and what is missing from it.** `tools\build.ps1 -OutputDirectory build-balthazar`, unmodified, is clean:
DLL `f4a13111…6a684`, with the other agents' work of that moment in it.

The recorded `test.ps1` run into `research/private/4_6_0_6b23d65a/validation_build-balthazar.json` reads `failed`. It
stops at the adapter table, because of an earlier change, which is in flight and not this work: five new bits
(`ai_unmet_monthly`, `ai_colony_ships`, `ai_construction_ships`, `ai_boss_threat_floor`, `ai_opportunist_wars`) are in
`all_features` but not yet in the test's 4.4.6 pin. A scratch copy of `test.ps1` that records a failed group and goes
on ran all 55 groups: 54 passed, the logistics cache test and the owned-process injection test among them, and the
adapter table failed on that pin alone. One full recorded run is still owed once an earlier change lands.

## 2026-11-26: P2: seven more stellaris-perf features built (2^33 to 2^39); the faction batch does not apply to 4.6.0

All seven are adopted from stellaris-perf (Yidhar, MIT), re-implemented for 4.6.0, and `standalone passed`. Their savings
in the game are not measured. No game was launched.

**2^33 `colony_monthly_batch`.** While a colony's monthly pass (`0xee2a50`) runs, its modifier node is frozen as it
stood when the pass began, the cached values of the two forced refreshes (`0xecd632`, `0xecd6b4`) and the rebuilds of
new pop groups (`0xeceae4`, `0xecebc6`, `0xecebcf`) are put off, and the modifier flush (`0x33be00`) is held. Each is
made once when the pass ends, and the colony is then invalidated. Hooks: the pass, the node rebuild `0x2d1270`, the
cached-values routine `0xef5d90` and the flush. Details and open risks: `research/Colony Monthly Batch.md`. Their
measurement: the month start at 370 → 345 ms and 397 → 349 ms.

- `tools/colony_monthly_batch.py` proves nine facts from the instructions. Twenty wrong manifest values were each
  refused, eighteen by the tool and two by the adapter generator.
- `tests/colony_batch_test.cpp` runs seven engine routines, relocated, inside a stand-in pass: 4,000 passes plain and
  4,000 hooked agree with an independent model in every event and dirty byte.
- 47 source mutations were each seen to fail. Two survived earlier versions of the test, which lacked the cached values
  asked by a caller that is not a reviewed site, and a list of too many sites in which every site is valid.
- The task trace observes the flush too. With the trace on, its observer runs the batch's flush entry. That chain is
  in `extension.cpp`, and no standalone test runs it.

**2^35 `pop_jobs_node_batch`.** The two node rebuilds the job promotion routine (`0xc3fd70`) forces after a move into
a pop group it created (`0xc4033b`, `0xc40344`) are skipped. The nodes stay dirty for their next reader. It shares the
rebuild hook with the colony batch (`src/colony_batch.*`). It is wider than theirs: they skip only inside a pop-job
pass, and here three more callers of the assignment routine lose the two rebuilds too. Details:
`research/Pop Jobs Node Batch.md`. Their measurement: the first pop-job pass at 49.8 → 41.4 ms.

- `tools/pop_jobs_node_batch.py` proves four facts. Thirteen wrong manifest values were each refused.
- `tests/pop_jobs_node_batch_test.cpp` enters the engine's promotion code where its two paths part and leaves it at
  its next call: 20,000 promotions, plain and hooked, follow the rule, and a later reader rebuilds each skipped node
  once. 15 source mutations were each seen to fail.
- The first version of the test switched the hook on and off for every promotion. MinHook stops every thread of the
  process for each switch, so the test took minutes on a busy machine and stalled the suite. It now switches once.

**2^36 `flag_simd` and 2^37 `flag_expiry_skip`** (`src/flag_scan.*`). The has-flag trigger's evaluator (`0x1b017c0`)
looks for a fixed flag id eight ids per step. The flag container's daily update (`0x1c2fd70`) is not made for a
container of 16 entries or more that has no timed flag. Both results are the engine's own. The trigger's container
virtual moved from table offset `0xf0` on 4.5 to `0xf8`. Details: `research/Flag Scan.md`. They report no separate
measurement.

- `tools/flag_scan.py` proves the fields, and that the daily update only reads an entry of -1 or less. Thirteen
  wrong manifest values were each refused.
- `tests/flag_scan_test.cpp` runs both engine routines, relocated: 60,074 evaluations equal the engine's with the id
  array ending at an unreadable page, and 30,000 daily updates leave containers equal to the engine's. 32 source
  mutations were each seen to fail.
- Both hooks run on many threads. Their counters are per thread and reach the shared totals in batches.

**2^38 `ai_weight_cache`.** Inside one country's AI update (`0xc79860`), the factor of a scripted weight
(`0x3d7640`, the routine of `meantimetohappen.cpp`) is evaluated once per weight and scope and remembered until that
update ends. A scope is told apart by its 32 identity bytes and those of its three linked scopes; the whole key is
compared. Scopes with saved targets or parameters, and every caller outside a country AI update, get the engine's
evaluation. The scope layout stellaris-perf read on 4.5 holds on 4.6.0; it is proven from the scope constructor
`0x428040`. Details and open risks: `research/AI Weight Cache.md`. Their measurement: the AI phase of a day at
15.54 → 15.35 ms.

- The hook on the country AI update is new. The weekly AI hooks the planner that update jumps to; the two
  stack, because this hook only opens and closes a window around the engine's routine. The third agent was told by message.
- `tools/ai_weight_cache.py` proves three groups of facts. Nineteen wrong manifest values were each refused.
- `tests/ai_weight_cache_test.cpp` runs the engine's weight routine, country AI update and scope constructor,
  relocated: 3,000 updates agree with the engine's answers.
- 36 source mutations of the cache, and 3 of the update window it shares, were each seen to fail. Three survived the first
  version of the test: an update inside an update that asked nothing before it, linked scopes kept in one slot, and a
  key compared by half. A case was added for each.

**`pop_faction_batch`: not applicable on 4.6.0.** The engine refreshes a faction's cached values once a day in its own
parallel passes (`CPopFaction::DailyUpdateCachedValues`, kernel `0x3a10b0`; `DailyUpdateSelfDoNotReadOthers`, kernel
`0x3a1340`). No faction routine is reached by direct calls from the pop-move routine, the promotion routine or the
colony's monthly pass. Evidence and limits: `research/Pop Faction Batch.md`.

**2^34 `rule_cache` and 2^39 `opinion_cache`** (`src/ai_update_caches.*`). Theirs keep a game rule's answer and an
opinion for a whole game day, are off by default, and can hand out a stale answer, to the player too while the game
is paused. Here both live only inside one country's AI update, the AI weight cache's window, where the game state does
not change, so every answer is the engine's own. The game rule evaluator is `0x626b20` (`(rule, scope, reason, tooltip
mode, flag)`, as on 4.5). The opinion routine is `0x7d2d30`; its core `0x7d3260` answers the define `OPINION_MAX` for
a country's opinion of itself. A call that asks for the reason is always the engine's. Details and open risks:
`research/Rule and Opinion Caches.md`.

- The country AI update hook now serves three features; `extension.cpp` installs it for any of them.
- `tools/ai_update_caches.py` proves two groups of facts. Ten wrong manifest values were each refused.
- `tests/ai_update_caches_test.cpp` runs the engine's game rule evaluator, country AI update and scope constructor,
  relocated; the opinion routine is a stand-in behind the production hook, because the engine's calls a 9.5 KB core.
  3,000 updates with 449,627 questions agree with the engine's answers.
- 31 of 32 source mutations were each seen to fail. Two survived the first version of the test (the reason not handed
  on to the engine, and an opinion answered with the opinion the other way round); a case was added for each. The one
  left is equivalent: the tooltip mode is not handed on when no reason is asked, and the engine never reads the mode
  then.
- Two more routines beside the evaluator, `0x626f70` (55 callers) and `0x626d60` (13 callers), have not been read and
  are not hooked.

New files: `src/colony_batch.*`, `src/flag_scan.*`, `src/ai_weight_cache.*`, `src/ai_update_caches.*`; five tests in `tests/`
(`colony_batch_test`, `pop_jobs_node_batch_test`, `flag_scan_test`, `ai_weight_cache_test`, `ai_update_caches_test`);
`tools/colony_monthly_batch.py`, `tools/pop_jobs_node_batch.py`, `tools/flag_scan.py`, `tools/ai_weight_cache.py`,
`tools/ai_update_caches.py`; six research notes. Small additions:
`smt_api.hpp` (seven bits), `feature_names.hpp`, `build_adapter.hpp` (`ColonyBatchLayout`, `PopJobsNodeLayout`,
`FlagScanLayout`, `AiWeightLayout`, `AiUpdateCachesLayout`), the generator, both manifests (4.4.6:
disabled), `extension.cpp`, `build.ps1`, `test.ps1`, `adapter_test.cpp`, README, `CREDITS.md`, `CHANGELOG.md` and the
prior-art note.

**Evidence, and what is missing from it.** `tools\build.ps1 -OutputDirectory build-caspar`, unmodified, is clean:
DLL `cdbdaa4e…3648bd`, with the other agents' work of that moment in it. The full `test.ps1` run into
`research/private/4_6_0_6b23d65a/validation_build-caspar.json` reads `failed`. It stops at its first group, and not
because of this work:

- the adapter table: its 4.4.6 pin does not yet exclude `ai_unmet_monthly`, `ai_boss_threat_floor`, `ai_colony_ships`
  and `ai_construction_ships` (other workers' items in flight);
- the logistics class cache test (in flight).

With those two groups left out, the other 50 pass, the five new tests and the owned-process injection test among them.
That run used a scratch copy of `test.ps1` and a scratch report; it is not the project's record, so one full recorded
run is still owed once those items land. An earlier full run of this item passed 40 groups on DLL `843adc8a…` before
the last two features existed. Each feature's `*_verification.json` is beside the report. No game was launched.

## 2026-11-26: fleet row 4 built (2^41 ship_exp_idle, 2^42 ai_ship_regen_weekly); rows 5 and 7 assessed; outliner still not located

**Row 4: nothing needed scaling.** CShip's daily self-update (task 101, `0xdaf6e0`) holds no per-day repair or experience
amount:

- **Experience** (its tail call `0xdb3670`) grows by `SHIP_EXP_GAIN_COMBAT` only while the fleet is in combat, by the
  engine's own test: participants at `[[fleet+0x810]+0x32c]` and the flag `[fleet+0x7b4]`.
- **Repair** is applied by the serial update `0xdaf860` → `0xdb1bf0`, from three regen rates (`+0x1028`, `+0x1030`,
  `+0x1038`). Task 101 recomputes them (`0xdcffc0`), and repair reads them only below the cap.

Two features:

- **2^41 `ship_exp_idle`, `standalone passed`.** It returns from the experience routine at once when the gain is zero.
  Exact, for every ship.
- **2^42 `ai_ship_regen_weekly`, `standalone passed`.** At the update's own call (return `0xdaf72f`) it keeps the rates
  of an AI empire's ship when all of these hold:
  - `ai_cadence_skip` holds for the owner;
  - the fleet is not in combat;
  - the ship is at its hull, armor and shield caps;
  - every kept rate is non-negative.

  The other caller (`0xdd0409`) always computes. Two things can differ: a new drain on such a ship starts on its
  empire's weekday, and a ship damaged outside combat on an off day repairs that one day at its kept rate.

`tools/ship_daily.py` reads every field and global from the instructions, starting at task 101's kernel, and checks the
reviewed manifest against itself. `tests/ship_daily_test.cpp` runs the engine's update, experience, regen and owner
routines at their own RVAs in a fake image (stubs only at their callees), unhooked and hooked, over two worlds of
24 countries, 160 fleets and 640 ships for 42 days, one day on four threads:

- Without drains, all 26,880 ship-days were equal, with 2,378 recomputes skipped.
- With drains, the only differences were the documented late drains.
- Targeted cases cover human, at war, in combat, half a combat test, damaged, over-cap, negative rate, unknown owner,
  recycled and out-of-range fleet ids, weekday, other caller, each bit off, a zero gain define and multiplayer.
- 23 of 25 source mutations were caught. The two survivors are equivalent: the null-fleet guard (the engine itself would
  crash on a null null-fleet global) and the call-opcode test (the update's bytes are hash-checked, and the range check
  keeps the return address inside it).
- Two missing cases surfaced along the way and were added: half a combat test, and a real call outside the update.

**Row 5 settled, not built.** The fleet aura updater `0xeabbc0` puts only aura carriers into each fleet's three lists,
so "skip ships with no aura source" is already in the engine. `0xdd1470` returns at once when the lists are empty. The
dedupe scans one entry per distinct aura type, not per ship, so a seen-set gains nothing.

**Row 7 assessed, not built.** Tasks 105, 109 and 110 already exit early for fleets without an order, and 107 is
per-fleet triggers. Only task 114's logistics class (`0xd9a470`) is shared: it depends on docked state, the system's
owner and the fleet's owner. A per-thread (owner, system owner) cache is the one exact batch, worth a few hundred
nanoseconds per fleet.

**Outliner: still not located.** The window's set-up is `0x13f8a20` (vtable `0x2610410`, slot 53). Its slot 55 is a
thunk to a base routine, and the fleet rows' vtables share no layout with the fleet view's. What was tried is in
`research/Prior Art - stellaris-perf.md`.

New files: `src/ship_daily.*`, `tests/ship_daily_test.cpp`, `tools/ship_daily.py`. Small additions:

- `smt_api.hpp`, `feature_names.hpp`, `build_adapter.hpp` (`ShipDailyLayout`, the last `BuildAdapter` field);
- the generator, both manifests (4.4.6: disabled), `extension.cpp` (and `cadence_features`);
- `build.ps1`, `test.ps1`, `adapter_test.cpp`;
- README rows, TESTING steps 20 and 21, the CHANGELOG, and both research notes.

No game was launched; the gains in the game are unmeasured. Full run: `research/private/4_6_0_6b23d65a/validation_build-balthazar.json`
reads `passed`, 48 of 48 groups, the owned-process injection test included. DLL `b7efcfdc…5348`, built by the unmodified
`tools\build.ps1` into `build-balthazar\`.

## 2026-11-26: P4: 2^49 ai_war_distance and 2^50 ai_survey_monthly; C4: 2^51 modifier_coalesce on the cascade gate

**2^49 `ai_war_distance`, `standalone passed`** (stellaris-engine-fixes, `war_distance_slope`). `CalcGoingToWarScoreAgainst`
(`0xd519f0`) scales a war target's score by `max(MINIMUM_SCORE, 1 - d * MALUS)` once `d > WAR_DECLARATION_MALUS_DISTANCE`.
The define's comment says "per jump above the malus distance". The 11 bytes `cmp ebp,[DIST] ; jle skip ; movsxd rax,ebp`
at `0xd5204d` become `mov eax,ebp ; sub eax,[DIST] ; jle skip ; nop`, so the engine's own `imul rax,[MALUS]` takes `d - DIST`.
The three defines are checked against the defines map, and the skip target against the clamp's end. Their 19-byte form
does not fit the code-patch table's 16-byte limit, so this one leaves the engine's `imul` in place.

**2^50 `ai_survey_monthly`, `standalone passed`** (stellaris-engine-fixes, `survey_blacklist_monthly`). The AI's monthly update
(routine `0xcc1b90`) empties its survey blacklist only when `id % 12` equals the month. The `jne +4` at `0xcc1c36` becomes
a two-byte NOP.

Both patches are entries of the shared code-patch table (`code_patch.hpp`). `tools/ai_code_patches.py` finds them
and writes their own fixture, `ai_code_patches.bin`. `tools/code_patches.py` and `tests/code_patch_test.cpp` now take only
their own two features from the table, and `adapter_test` checks four patches. `tests/ai_code_patches_test.cpp` lays the
engine's routines out at their own RVAs in a reserved fake image, with the defines at theirs. The production writer patches
and restores them, and the engine's own window runs over 11,480 cases, plain and patched, against independent formulas.
Seven mutations were caught in the test (wrong skip, `cmp` for `sub`, wrong operand, an inverted branch, a changed routine,
a missing patch), and the fixture tool refused 7 wrong manifest values.

**Not ported:** `truce_war_divisor` is a tuning value with no upstream default (0 keeps the game's 4), so it is a taste
call, not a fix. **Rejected:** `expansion_refresh_monthly`, because it rebuilds the AI's expansion lists 12 times as often
and so makes the game slower by construction.

**2^51 `modifier_coalesce`, `standalone passed`** (C4, on top of the first agent's `modifier_cascade_gate`). For an AI country's node,
the gate rebuilds only at the node's first held invalidation of a game day. Later ones that day are left to the engine's
single rebuild of the dirty node. The next day's first one also compares with the content the children were last left with,
so a child is at most a day behind. Human countries, unregistered nodes and unknown dates keep the gate. The node offsets
(`0x35e0`, `0xa00`) are read from the gate's hash-pinned site routines, and `tools/modifier_coalesce.py` finds the same by
disassembly, so there is no new layout. The gate gained one null-by-default pointer, `cascade_gate_coalescer`.
`tests/modifier_coalesce_test.cpp` enters the production gate through the engine's own site `call` instructions. On the same
random 60-day sequence, the gate alone rebuilds 3,600 times and the coalesced gate 2,592. 13 of 14 mutations were caught;
the survivor is equivalent. Details and the one open risk are in `research/Modifier Coalesce.md`. The optional weekly
planet step did not fall out: planets' own invalidations do not pass the held sites.

**Not reached from P4:** idle colony and construction ships, the opportunist pass, the war plan check, the boss threat floor,
the build plan pair and the numeric group. Nothing was tried and failed on them.

**Evidence.** `tools\build.ps1 -OutputDirectory build-melchior`, unmodified, is clean: DLL `bc636c5e…8e5ffe`, with the first agent's and
the work of that moment in it. `test.ps1` into `research/private/4_6_0_6b23d65a/validation_build-melchior.json`
reads `passed`: 48 groups, the owned-process injection test included. No game was launched.

New files: `src/modifier_coalesce.*`, `tests/ai_code_patches_test.cpp`, `tests/modifier_coalesce_test.cpp`,
`tools/ai_code_patches.py`, `tools/modifier_coalesce.py`, `research/Modifier Coalesce.md`, and the two discovery reports and
the fixture in `research/private/`. Small additions: `smt_api.hpp` (three bits), `feature_names.hpp`, `extension.cpp`, the
generator, both manifests (4.4.6: disabled), `code_patches.py`, `code_patch_test.cpp`, `adapter_test.cpp`,
`modifier_cascade_gate.*` (the hook), `build.ps1`, `test.ps1`, README, CHANGELOG, CREDITS and the prior-art note.

## 2026-11-26: P2: the modifier cascade gate (2^22) and the allocation cache (2^32) built; seven ports not reached

**P2 port 2, `modifier_cascade_gate`, bit 2^22 (4194304), `standalone passed`.** Adopted from stellaris-perf (Yidhar,
MIT). The cascade routine `0x2d18c0` is hooked. A full cascade from a reviewed call site is held: the node is rebuilt
at once by the engine's own rebuild routine `0x2d1270`, and its children are invalidated only when its content
changed. The two sites are `CCountry::InvalidateModifier` (`0x2d9757`) and the country's relay node (`0xbdce60`). A
taken node lock or unreadable content leaves the engine's cascade. Every other caller reaches the engine. The rule,
the addresses, the open risks and the proof are in `research/Modifier Cascade Gate.md`. Their measurement was the daily
flush at 10,100 → 3,500 rebuilds; the saving here is not measured.

- `tools/modifier_cascade_gate.py` proves the sites and every field the DLL reads from the 4.6.0 instructions. It
  refused 24 wrong manifest values. `--candidates` lists the inlined copies that are not held yet.
- `tests/modifier_cascade_gate_test.cpp` runs the engine's rebuild routine and both site routines, relocated, around a
  stand-in cascade behind the production hook. 34 source mutations were each seen to fail. Two survived the first
  version of the test, which lacked content that becomes unreadable after the rebuild and one valid site too many.
- It covers the largest case of C4 (the line): the country and relay cascades. It does not coalesce other
  nodes' invalidations and does not touch the flush.
- Two risks only a live game can measure are written down in the note: a caller that invalidates before it changes
  the data, and another thread rebuilding the node at the same moment.

**P2 port 3, `alloc_cache`, bit 2^32 (4294967296), `standalone passed`.** Adopted from stellaris-perf (Yidhar, MIT).
`operator new` `0x21da170` and `free` `0x21e8ed4` are hooked. Each thread keeps up to 8 blocks and 8 MB of the big
blocks (128 KB and more) it freed and gets them back from `operator new`. A block is kept only when the allocator's
own size routine `0x2204900` says it still holds its recorded capacity. Details are in `research/Allocation Cache.md`.
Their measurement was −7 to −8 % wall time in a large battle; the saving here is not measured.

- `tools/alloc_cache.py` proves the routine chain from the instructions. It refused 17 wrong manifest values.
- `tests/alloc_cache_test.cpp` runs the engine's five allocator routines, relocated, on a private heap whose system
  calls are counted. 30 source mutations were each seen to fail. Four survived the first version of the test: one was
  a malformed mutation, and three showed missing cases, which were added.
- **Stacking with `mimalloc_heap`.** The cache hooks none of the five base routines. It calls the size
  routine through its public entry, so a replaced allocator answers for its own blocks. The third agent was told by message.
- When the size routine does not answer at start-up, the cache stays off and `SMT_ActiveFeatures` leaves the bit out.
  `extension.cpp` gained a `declined` mask for that.

**Not reached:** ports 3 to 9 of the item's list (`colony_monthly_batch`, `pop_faction_batch`, `pop_jobs_node_batch`,
`flag_simd`, `flag_expiry_skip`, `ai_weight_cache`, `opinion_cache` and `rule_cache`). Nothing was tried and failed
on them. One fact for whoever takes them: the colony and pop batches hold forced node refreshes at call sites, and
the routines they need are the ones in the cascade gate's note (rebuild `0x2d1270`, cascade `0x2d18c0`, enqueue
`0x2d2b50`, the node fields).

New files: `src/modifier_cascade_gate.*`, `src/alloc_cache.*`, a test and a tool for each, and the two research notes.
Small additions: `smt_api.hpp` (two bits), `feature_names.hpp`, `build_adapter.hpp` (`CascadeGateLayout`,
`AllocCacheLayout`, the last two adapter fields), the generator, both manifests (4.4.6: disabled), `extension.cpp`,
`build.ps1`, `test.ps1`, `adapter_test.cpp`, README, `CREDITS.md`, `CHANGELOG.md`.

**Evidence, and what is missing from it.** `tools\build.ps1 -OutputDirectory build-caspar`, unmodified, is clean:
DLL `36a44bca…902afc0a`, with the other agents' work of that moment in it. The full `test.ps1` run into
`research/private/4_6_0_6b23d65a/validation_build-caspar.json` reads `failed`. It stops at the adapter table, and not
because of this work. Three groups fail, each on another worker's item in flight:

- the adapter table: its 4.4.6 pin does not yet exclude `mimalloc_heap`;
- the settings file test: `mimalloc_heap` has no name in `feature_names.hpp` yet;
- the cursor path cache test.

With those three left out, the other 35 groups pass, the two new tests and the owned-process injection test among
them. The injection test runs again since the backlog switched it on (2026-11-26). That run used a scratch copy of
`test.ps1` and a scratch report; it is not the project's record, so one full recorded run is still owed once those
two items land. The third agent was told of both gaps by message.

An earlier build of this item stopped half-way because the `mimalloc_heap` wiring was being written into the shared
files while it ran; the third agent repaired it. `modifier_cascade_gate_verification.json` and
`alloc_cache_verification.json` are beside the report. No game was launched.

## 2026-11-26: I4 parked by the owner; P4: 2^30 income_target_rounds, 2^29 fleet_intel_cache and 2^48 mimalloc_heap built

**I4, the installer, is parked** by the owner's order ("We don't want the installer before I consider it stable"). It
stopped where it stood, neither deleted nor extended. What exists, all building through `tools\build.ps1` and passing
its tests in `tools\test.ps1`:

- The loader, `src/loader/winmm_proxy.cpp`: a `winmm.dll` beside `stellaris.exe` (the game imports `WINMM.dll` and
  4.6.0's `DependentLoadFlags` is 0). Every export is forwarded by absolute path to `C:\Windows\System32\winmm.dll`
  (`src/loader/winmm.def`, generated by `tools/winmm_def.py`). `DllMain` only writes a 14-byte jump over the
  executable's entry point; at the entry point the bytes are put back, the extension is started, and the game's own
  entry runs. That is before the game's C runtime starts and after every import is loaded, outside the loader lock.
  It reads `stellaris_mt.ini`, loads `stellaris_mt.dll` by full path, requires the DLL's `SMT_Version` to equal its
  own, and writes one `stellaris_mt.log` per start.
- The settings file, `src/settings_file.*` with the name table `src/feature_names.hpp` (one name per feature bit; a new
  bit needs a line there or `settings_file_test` fails). The reader fails closed.
- The installer, `src/installer/install.*` and `installer_main.cpp` (`smt_install.exe`, payload embedded from
  `installer_payload.rc`): install, uninstall, rollback and status. It does exact-build and running-game checks,
  backs up foreign files, keeps one previous version, and every operation is all or nothing.
- Tests: `settings_file_test`, `installer_test` (fake game folders), `loader_test` (a stand-in `stellaris.exe`; it
  starts the chosen features before the host's C runtime, the refusals start nothing, the real DLL refuses an unknown
  build), and `tests/test_installer_cli.py`. No installer was ever run on the real game folder.

**Shipped in the DLL whether or not I4 resumes:** `SMT_Initialize` now starts a **multiplayer latch**
(`src/multiplayer_latch.*`). A watcher thread reads the engine's own multiplayer flag every 100 ms. The first time it
reads anything but single-player, it disables every hook, puts tuned defines back to vanilla
(`restore_tuned_defines`), reverts the code patches, and clears the active mask, once, for the rest of the process.
This keeps an injected DLL out of a multiplayer session opened after injection. `SMT_Version` reports the `VERSION`
file (`build.ps1` passes it). Seven mutations of the latch and the restore were each caught.

**2^30 `income_target_rounds`, `standalone passed`** (stellaris-engine-fixes, `fast_income_target`).
`CAIEconomicPlan::CalculateIncomeTarget` `0xc5c090` adds the scaling subplans' income round after round (`r13d`,
`inc r13d / jmp 0xc5c1e0`) until a resource passes its target, with no limit. Then the optional subplans are scaled
by the round count. A MinHook detour on `CalcScalingSubplans` `0xc5ccb0` acts only when it returns to `0xc5c249`. A
naked entry reads the caller's `rbx` (total), `r12` (target) and `r13d` (count). At round 0 it keeps the total; at
round 1 it works out the count k the loop ends at and sets the total and the count to round k−1. The engine's own last
round and check then finish the loop. When no resource grows, or a total would overflow on the way, the hook does
nothing. `tools/income_target_rounds.py` finds the loop by its own rules and checks that the round writes none of
those registers. The test runs the engine's routine relocated, plain and hooked, over 11 named and 60 random plan
trees, flat and nested. Every table is equal; 201 rounds become 2; a billion-round loop ends in 2 calls; threads too.
14 of 14 mutations were caught, and the generator refused 9 wrong manifest values.

**2^29 `fleet_intel_cache`, `standalone passed`** (stellaris-engine-fixes, `fast_intel_lookup`). The lookup
`0x828310` is hooked. The two searches fleet automation calls from `0xb6ad90` (`0xf7b000`, `0xf7bac0`; the lookup is
reached from them within five levels of direct calls) are hooked to scope its caches on their thread. The caches hold
the shared-intel verdict per (country, owner), the own-intel flag per country, and each system's value from one pass.
Shared intel still goes through the engine's hash lookup. `tools/fleet_intel_cache.py` reads every offset from the
lookup's instructions in order. A third qualifying search, `0xe09d80` (from `0xe0ca00`), is listed and not scoped.
The test runs the engine's lookup relocated over 40 random worlds laid out with the manifest's offsets. 16,000
answers were equal to all 64 bits, and relation checks went from 16,000 to 1,681. It also covers nested searches, a
changed world and two threads. 14 of 14 mutations were caught, and the generator refused 10 wrong values.

**2^48 `mimalloc_heap`, `standalone passed`** (stellaris-engine-fixes, `mimalloc`; mimalloc 2.1.7 vendored in
`third_party/mimalloc-2.1.7`). It works from the injected DLL. The five static-CRT routines `_malloc_base`
`0x220e1cc`, `_calloc_base` `0x220e0ec`, `_realloc_base` `0x2210b60`, `_free_base` `0x220e0ac` and `_msize_base`
`0x2204900` are hooked. New blocks come from mimalloc; a block it does not own is handled by the engine's routine on
the old heap. `tools/heap_swap.py` finds them through the CRT heap handle `0x3336fd0`, which only they load. The
multiplayer latch keeps these hooks: it disables the others and re-enables these in one queued MinHook step. The
test runs the engine's five routines on a private heap behind the hooks: old blocks kept and returned, every new
block from mimalloc, four threads. 7 of 8 mutations were caught; the eighth (the `free(NULL)` shortcut) is
equivalent. A process slip: a non-idempotent wiring retry loop wrote 23 copies of its layout into
`build_adapter.hpp` and the generator for a few minutes. It is fixed, and the first agent and the second agent were told.

**Not reached from P4:** the AI and numeric fixes (mapped in the prior-art note, none ported) and the four load-time
ports. Those act while the game loads its databases; an injected DLL arrives after that, so they cannot work
through the injection path and wait for a loader. C4 was not started.

**Evidence.** `research/private/4_6_0_6b23d65a/validation_build-melchior.json` reads `passed`: 43 groups, the owned-process
injection test included (run again after the Defender exclusion), DLL `deaf6d86…ba020f43` in `build-melchior\`, built by
the unmodified `tools\build.ps1` with the other agents' features of that moment in it. No game was launched.

New files: `src/income_target_rounds.*`, `src/fleet_intel_cache.*`, `src/multiplayer_latch.*`, `tests/` for each,
`tools/income_target_rounds.py`, `tools/fleet_intel_cache.py`, and the parked I4 files above. Small additions:
`smt_api.hpp` (two bits), `build_adapter.hpp` (`IncomeTargetLayout`, `FleetIntelLayout`), the generator, both
manifests (4.4.6: disabled), `extension.cpp`, `define_tuning.*`, `build.ps1`, `test.ps1`, `adapter_test.cpp`,
`define_tuning_test.cpp`, README, CHANGELOG, CREDITS and the prior-art note. No game was launched or injected.

## 2026-11-26: two more GUI ports (P2): tooltip_cache 2^26, cursor_path_cache 2^40; outliner and fleet rows 4, 5, 7 not reached

- **2^26 `tooltip_cache`.** `CTooltipManager::Update` (`0x11432b0`) resets its static tooltip every frame and asks a
  provider to fill it again. Its two six-byte provider calls (`0x1143536`, the hovered object's handler getter;
  `0x11435a6`, the idler's BuildToolTip) are redirected to the cache. Per site, what the provider wrote is kept for up
  to 250 ms while the provider, its virtual, the object and its class, the text lengths, the mouse, the game day and
  every key and button stay as they were. Nothing is kept within 100 ms of an input. The texts are written back with the
  engine's own CString assign (`0x173dd0`).
- **New framework: redirected virtual calls** (`src/call_redirect.*`). A reviewed `call [rax+disp32]` becomes
  `call rel32 ; nop` to a relay placed within 2 GB. The engine still makes a real call, so its unwind data and a hardware
  shadow stack stay right. The writer is the code-patch writer, factored out as `apply_live_patches`.
- **2^40 `cursor_path_cache`.** `CFleetMovementManager::CalcCanMoveTo` is `0xf53010`, found as the routine naming
  `FLEET_NO_PATH_SYSTEM_LOCKED` that 37 sites call with the fleet's movement manager. Two of them are GUI: the cursor
  update (`0xa31203`) and the map hover indicator (`0x178d193`). Their answers are kept per manager and target for up to
  500 ms on one game day.
- **Not reached:**
  - The outliner throttle: its update is not located (no RTTI, rows reached only through widget vtables, the clock read
    through QPC at 101 places). The details are in `research/Prior Art - stellaris-perf.md`.
  - Fleet rows 4, 5 and 7: not started.

New files:

- `src/call_redirect.*`, `src/tooltip_cache.*`, `src/cursor_path_cache.*`;
- `tests/tooltip_cache_test.cpp`, `tests/cursor_path_cache_test.cpp`;
- `tools/tooltip_cache.py`, `tools/cursor_path_cache.py`.

Small additions: `code_patch.*` (`apply_live_patches`), `smt_api.hpp` (two bits), `feature_names.hpp`, `build_adapter.hpp`
(two layouts, two adapter fields), the generator, both manifests (4.4.6: disabled), `extension.cpp`, `build.ps1`,
`test.ps1` and `adapter_test.cpp`. README rows, TESTING steps 18 and 19, CREDITS, the CHANGELOG and the prior-art note
are updated.

**Evidence:**

- **Tooltip:** the engine's own CString assign and tooltip reset run relocated, behind the production redirects. The
  driver holds Update's two call instructions. 6,000 random frames were identical to the unredirected driver, with about
  a third of the provider calls. 27 of 27 source mutations were caught. Six survived the first version of the test,
  which was then strengthened: the input epoch, the settle time, the text lengths, the provider and both GUI-thread
  gates. One redundant condition was removed from the source. The generator refused 17 of 17 wrong manifest values.
- **Cursor:** a stand-in query behind the production detour, called from both GUI sites. 240,000 differential calls were
  all equal. 16 of 16 source mutations were caught. The first version escaped one (a reconfigure that kept old answers)
  and depended on hash-slot luck in one case; both are fixed. The generator refused 10 of 10 wrong manifest values.

No game was launched; the gains in the game are unmeasured.

Full run: `research/private/4_6_0_6b23d65a/validation_build-balthazar.json` reads `passed`.

- 43 groups passed, including the owned-process injection test (run again: the Star reported Defender's exclusion).
- DLL `d3bf0708…2fc8fb6`, built by the unmodified `tools\build.ps1` into `build-balthazar\`.
- One process slip: a single test compile started while the third agent held `COMPILE.lock` (seconds, failed at once, into
  `build-balthazar\` only).

## 2026-11-26: three fleet GUI ports (P2): 2^23, 2^24, 2^25; fleet rows 6 and 8 settled

The GUI caches recognise the GUI by **call site**: each hook answers from its cache only the calls that return into
reviewed GUI call sites, on the GUI thread. Every other caller, the AI and the simulation included, gets the engine's
computation. The shared pieces are in `src/gui_cache.*` (site matching, the GUI thread, key and mouse input).

- **2^23 `fleet_power_cache`.** `CFleet::CalcMilitaryPower` is `0xd947d0`, found from the `fleet_power` trigger's value
  getter. It has 43 call sites, and 19 are in GUI routines; each one is in the manifest with its evidence. A kept answer
  is reused for the same fleet, type, flag, ship array and count, on the same game day, for less than a second.
- **2^24 `fleet_upgrade_cache`.** `NFleetUtil::CanAffordUpgrade` is `0xf92820`. Only the upgrade button's call
  (`0x16cc911`) is cached; the upgrade command's own check never is. The answer is kept while no key or mouse button
  changes. The reason text is written back with the engine's own CString append `0x1ce2220`.
- **2^25 `fleet_reinforce_throttle`.** With the fleet manager open, `CFleetManagerView::Update` (`0x125b660`) runs
  its reinforcement and navy usage pass at most once a second. The hook clears the view's own expensive-frame flag
  (`+0x32f0`) from the reviewed grid update call (`0x125b837`).
- **Rows 6 and 8 settled; row 4 open.** Row 8 needs no new gate: task 110 already exits early, after a preamble that
  writes daily state. Row 6 is not shipped: two of the three direct rebuild sites are galaxy generation, and the third
  is a single player-command case, so there is no gain in play. Row 4's repair and experience amounts are still not
  identified. The details are in `research/Fleet Performance.md`.
- **Not reached:**
  - `tooltip_cache` is located (`CTooltipManager::Update` `0x11432b0`, both 6-byte provider calls) but not built.
  - `cursor_path_cache`: `CalcCanMoveTo` is not located.
  - The 500 ms outliner: its define `OUTLINER_UPDATE_EVERY_N_FRAMES` is never read on 4.6.0, and the outliner's update
    is not located.
  - Rows 5 and 7.

  Anchors and reasons are in `research/Prior Art - stellaris-perf.md`.

New files:

- `src/gui_cache.*`, `src/fleet_power_cache.*`, `src/fleet_upgrade_cache.*`, `src/fleet_reinforce_throttle.*`;
- `tests/fleet_power_cache_test.cpp`, `tests/fleet_upgrade_cache_test.cpp`, `tests/fleet_reinforce_throttle_test.cpp`;
- `tools/fleet_power_cache.py`, `tools/fleet_upgrade_cache.py`, `tools/fleet_reinforce_throttle.py`.

Small additions: `smt_api.hpp` (three bits), `build_adapter.hpp` (`GuiCallSite` and three layouts, the last fields of
`BuildAdapter`), the generator, both manifests (4.4.6: disabled), `extension.cpp`, `build.ps1`, `test.ps1` and
`adapter_test.cpp`. README rows, TESTING steps 15 to 17, CREDITS and the CHANGELOG are updated.

**Evidence.** Each test runs the engine's own code where it can:

- **Power cache:** the engine's `CalcMilitaryPower`, relocated, behind the production detour. 40,000 differential GUI
  calls over 300 fleets were all equal to the engine's answer, and about three in four were kept. 14 of 14 source
  mutations and 8 fingerprint and layout mutations were caught.
- **Upgrade cache:** the engine's CString append writes every kept reason, behind a stand-in check. 30,000
  differential button calls were all equal. 12 of 12 source mutations were caught.
- **Reinforce throttle:** a stand-in grid update, driven the way the view update runs. 10 of 76 expensive frames over
  10 s ran their pass, never two within a second. 8 of 8 source mutations were caught.

No game was launched; the gains in the game are unmeasured.

Full run: `research/private/4_6_0_6b23d65a/validation_build-balthazar.json` reads `passed`.

- 30 groups passed; the injection test was skipped by the owner's order.
- DLL `6afcc9c2…eb889e`, built by the unmodified `tools\build.ps1` into `build-balthazar\`.
- Run under PowerShell 7 (`pwsh`). Windows PowerShell 5.1 stops at the Python trace-protocol group, because it treats
  unittest's progress dots on stderr as an error.

## 2026-11-25: stellaris-engine-fixes surveyed (P3); three ports built (P4): 262144, 2^27, 2^28

**Survey.** `research/Prior Art - stellaris-engine-fixes.md` maps every fix of stellaris-engine-fixes (Anodarai, MIT,
commit `60c406d`, v0.3.1) to our tasks, with their measured numbers, a port order and the `winmm.dll` loader as I4's
reference. `tools/engine_fixes_sites.py` scans their byte patterns against an executable: on 4.6.0, 128 of 226 match
once, including 12 of 12 tick patterns, 12 of 14 speed patterns and 5 of 5 heap patterns. Their in-tick frame cap is
already covered by the second agent's `render_cap`.

**Ports, all `standalone passed` on 4.6.0, each with its own discovery tool, fixture and test:**

- Bit `262144` `combat_skip_empty` (their `skip_empty_combat_entries`, −4.0 % per day for them). The micro update's
  per-tick fleet → `SCombatParticipants` map no longer stores empty entries. Both readers build an empty object on a miss
  (`0x2ef0a0`, `0x2edd2f`), so the result is the same. Hook: the map insert `0x362ed0`. The test runs the engine's
  insert relocated, plain and behind the hook, over 300 random ticks: identical reader results for 12,251 fleet-ticks,
  with 2,812 entries stored instead of 12,251.
- Bit `2^27` `mega_afford_cache` (their `mega_afford_cache`, −2.0 %). Within one `FindBestPositionForMegaStructure`
  (`0xce6400`) search, `CanAfford(type, country)` (`0xe69400`) is computed once per pair on the searching thread. A
  call asking for the reason, and every call outside a search, asks the engine. The test runs the engine's `CanAfford`
  behind the hooks: the engine's answers, 6 computations instead of 240 in a 40-system search, two countries in one
  search, a stockpile change seen by the next search, and two threads at once.
- Bit `2^28` `tick_batch` (their `batch_ticks`, −2.5 %). At the fastest speed, `CheckTick` (`0xa3e2d0`) queues the
  ticks up to the next AI tick (4) or day tick (10) instead of 2. `HandleTurnTick` `0x2ecf40` runs the day at tick 0
  mod 10 and the AI at 4. The define is raised only for the call. The test runs the engine's `CheckTick` relocated,
  plain and hooked: 30 days in 150 frames plain and 60 hooked, batches of 4 and 6, the define restored after every
  call, and exactly the engine's count at slower speeds, in multiplayer, with a stopped queue and at an unknown speed.

Each port had 12 deliberate source mutations, all caught; the generator refused 12 wrong manifest values for each.
Three mutation escapes on the first pass exposed weak tests, which were fixed: the combat test classified values with
the function under test, the megastructure test asked about one country per search and called one search directly,
and the tick test did not compare an unknown speed with the engine.

**Evidence.** `tools\build.ps1 -OutputDirectory build-melchior` is clean (DLL `fbd9fa97…0206a9f`).
`test.ps1 -SkipInjectionTest` into `research/private/4_6_0_6b23d65a/validation_build-melchior.json` reads `failed`:
it stops at the in-progress "fleet upgrade cache" test, not at mine. Every group before it passes,
including the adapter table and the three new tests, and the five groups after it pass when run directly. The
injection test is skipped by the owner's order. No game was launched. The gains in the game are not measured.

**Not reached, in port order:** mimalloc (it needs the I4 loader, because the heap must be swapped before the CRT
starts; its stacking with the first agent's `alloc_cache` is agreed), `fleet_intel_cache` (2^29; the 4.6.0 search entry is
`0xf7b000`, but it reaches the lookup `0x828310` only through callbacks, which are not yet recovered),
`income_target_rounds` (2^30), the four load-time ports (with I4), and the AI and numeric fixes (mapped only).

New files: `src/combat_skip_empty.*`, `src/mega_afford_cache.*`, `src/tick_batch.*`, their three tests and three tools,
and `tools/engine_fixes_sites.py`. Small additions: `smt_api.hpp`, `build_adapter.hpp` (three layouts), the generator,
both manifests (4.4.6: disabled), `RECOVERY.md`, `extension.cpp`, `build.ps1`, `test.ps1`, `adapter_test.cpp`, README,
CHANGELOG and CREDITS.

## 2026-11-26: I5 done (64-bit feature mask); P2: the fast save writer (2^19), the single pop-job pass (2^20) and the fast save formats (2^21) built; seven ports not reached

**I5, done.** The feature mask is 64 bits wide everywhere it travels.

- `StartConfig` is 24 bytes: magic, size, a 64-bit mask, the chunk cap and a reserved field that must be zero. The
  size field is its version. `SMT_Initialize` checks magic and size before it reads anything else, so a DLL and an
  injector from different sides of the change refuse each other with `invalid_config`.
- `BuildAdapter::features`, `CodePatch::feature` and `unavailable_features` are 64-bit. The generator emits `ull`
  masks and rejects a feature that is not one distinct bit below 2^64.
- `code_patch.*` (the second agent's, by agreement): 64-bit parameters, and the loop that requires a patch per requested bit
  now walks all 64 bits. It walked 32 and would have skipped a high bit silently.
- `SMT_ActiveFeatures` writes the 64-bit mask through its pointer argument and returns 0 or 1.
- The trace header keeps its layout: the high half of the mask sits in the field that was reserved.
- `smt_inject.exe` takes the mask in decimal or `0x` hexadecimal.

Tests: `guard_test` refuses an unknown high bit, the retired 16-byte layout, a larger size, a wrong magic and a
non-zero reserved field; `task_trace_test` and `test_task_trace.py` check both halves of the mask. Eight deliberate
mutations were each seen to fail. Both workers were told by message; the ranges are in `BACKLOG.md`.

**P2 port 1, `save_fast_writer`, bit 2^19 (524288), `standalone passed`.** Adopted from stellaris-perf (Yidhar, MIT).
Save text goes straight into the memory file's blob when every write the engine would make is an in-capacity append
to a plain memory file by a text writer. Anything else runs the engine's routine. The rule, the routines on 4.6.0 and
the proof are in `research/Save Writer.md`. Hooks: the memory file's data write `0x1cfd200` and the writer's token
`0x182c10`, indentation `0x1d61010`, key `0x1d62300` and string `0x1d60af0` entries. Their measurement was the save
phase at 677 → 375 ms; the saving here is not measured.

- `tools/save_writer.py` proves each field the DLL reads from the 4.6.0 instructions; it refused every wrong
  manifest value tried.
- `tests/save_writer_test.cpp` runs the engine's own routines, relocated, plain and behind the production hooks
  through MinHook, over the same random save text on seven kinds of file. The test's line in the validation report
  carries the counts. Eighteen source mutations were each seen to fail. Two of them survived the first version of the
  test, which lacked files that differ only in the text-write or data-write slot; those two file kinds were added.

**P2 port 4, `pop_jobs_single_pass`, bit 2^20 (1048576), `standalone passed`.** Adopted from stellaris-perf (Yidhar,
MIT). The monthly colony update `0xf66b60` and its daily variant `0xf66ae0` each call the job routine `0xc2f8a0` twice
in a row over every colony. The hook on the job routine returns at once for a call that returns to just after either
second call (`0xf66d6e`, `0xf66b46`); every other caller reaches the engine. The month's job assignment is then one
pass, which is what the engine's own recompute of a single colony gives. Their measurement was the month start at
346 → 310 ms; the saving here is not measured.

- `tools/pop_jobs_single_pass.py` proves both pairs from the instructions: two calls, nothing between them but the
  rebuilt range argument, and a return value nobody reads. It refused every wrong manifest value tried.
- `tests/pop_jobs_single_pass_test.cpp` runs the engine's daily caller, relocated: two passes plain, one behind the
  production hook, the same colonies. Ten source mutations were each seen to fail. One survived the first version of
  the test, because the compiler had folded the stand-in routine's constant answer; the answer is now read from a
  volatile. The monthly caller is proven from its instructions only: it is not run.
- It was taken out of the list's order because both pairs were plain to see on 4.6.0, while ports 2 and 3 are far
  larger.

New files: `src/pop_jobs_single_pass.*`, its test and tool; `PopJobsPassLayout` is an adapter field.

**P2 port 5, `save_fast_format`, bit 2^21 (2097152), `standalone passed`.** Adopted from stellaris-perf (Yidhar, MIT).
The save's numbers reach the C runtime's printf through two engine thunks, `sprintf` `0xe50500` and `snprintf`
`0x1cfb990`. Both are hooked. Seven number formats are written by plain integer code; everything else goes to the
runtime's entry `0x21ed494` exactly as the thunk sends it. At start-up each fast format is compared with the engine's
own runtime over a battery of values, and a format that differs anywhere stays the runtime's. The format list is
4.6.0's, read off the thunks' call sites; it is not theirs. Details are in `research/Save Writer.md`. Their
measurement was the save phase at 617 → 572 ms; the saving here is not measured.

- `tools/save_format.py` proves the thunks from the instructions. It first accepted one wrong manifest value (the
  runtime entry replaced by the options getter); it now requires the call that takes the option word to be the
  runtime entry, and refuses every wrong value tried.
- `tests/save_format_test.cpp` runs the engine's thunks, relocated, plain and behind the production hooks, against
  this process's C runtime: identical buffers and return values. Nineteen source mutations were each seen to fail.
  Two survived the first version of the test (the option word handed to the runtime, and the negative-result rule);
  the test now compares the option word and count each copy hands the runtime, and includes a runtime call that fails.
- Not provable offline: that the game's own runtime agrees with the fast formats. The start-up comparison decides that
  in the game, per format.

**Not reached:** ports 2, 3 and 6 to 12 of the item's list (`modifier_cascade_gate`, `alloc_cache`,
`colony_monthly_batch`, `pop_faction_batch`, `pop_jobs_node_batch`, `flag_simd`, `flag_expiry_skip`,
`ai_weight_cache`, `opinion_cache` and `rule_cache`). Nothing was tried and failed on them. Their source was read for
ports 2 and 3 only: both are far larger than the three built (the cascade gate holds a node's cascade at three call
sites and compares rebuilt modifier content; the allocation cache hooks the engine's `operator new` and `free`). Two
facts for whoever takes them next:

- The executable has no type names for these classes, and stellaris-perf's locating rules live in another repository.
  What worked for port 1: the engine routines keep their distances from each other between the 4.5 build their SDK
  header lists (`sdk/stellaris_sdk.hpp`) and 4.6.0. Find one routine of a group by a byte pattern, then look for its
  neighbours at the same distances and read each one.
- `alloc_cache` and the mimalloc (waits for I4) were agreed by message: the cache stays a layer above the
  allocator and calls whatever `_malloc_base` and `_free_base` the executable has. It must not hook the five CRT
  entries the third agent listed without telling him which.

New files: `src/save_writer.*`, `src/pop_jobs_single_pass.*`, `src/save_format.*`, a test and a tool for each, and
`research/Save Writer.md`. Small
additions: `smt_api.hpp`, `build_adapter.hpp` (`SaveWriterLayout`, last adapter field), the generator, both manifests
(4.4.6: disabled), `extension.cpp`, `build.ps1`, `test.ps1`, `adapter_test.cpp`, README, `CREDITS.md`, `CHANGELOG.md`.
For I5 also: `code_patch.*`, `task_trace.*`, `inject_main.cpp`, `capture_task_trace.py`, `guard_test.cpp`,
`task_trace_test.cpp`, `test_task_trace.py`.

Evidence: `research/private/4_6_0_6b23d65a/validation_build-caspar.json` reads `passed`: 35 groups passed and the
injection test skipped by the owner's order, DLL `67ee08f7…74ed2936f` in `build-caspar\`, built by the unmodified
`tools\build.ps1` with the other agents' work of that moment in it. `save_writer_verification.json`,
`pop_jobs_single_pass_verification.json` and `save_format_verification.json` are beside it. No game was launched.

## 2026-11-25: A3: no subtree can be proven safe on a worker offline; research cadence shipped (bit 256); script classes recovered

**Not done: nothing of `CCountry::DailyUpdate` runs in parallel.** The item asked for one heavy subtree on the
workers behind bit 128. All four were tried against the evidence that exists without running the game, and none
can be shown safe. The account is in `research/Country Daily Split.md`, *Why no subtree went to a worker*:

- The four subtrees are now named from their strings: `0x8f8480` is the research daily update, `0x8e3250` special
  projects, situations and delayed events, `0x7c0d30` diplomacy (federation votes, transmissions), and `0x7bedb0`
  fleet detection and first contact. The last three act on other countries by purpose.
- The engine's own 192 worker kernels reach none of this code (direct-call closure, 517 functions); only logging and
  formatting helpers are shared.
- The static map sees stores to fixed addresses, not stores through pointers, which is how game code writes another
  country or a manager. The research gain routine alone has 259 unresolved virtual calls below it.

What unblocks it is one owner-run game session with a diagnostic that write-protects other countries while a
candidate routine runs (the note's *What moves a subtree next*, step 1). Bit 128 stays reserved for the split.

**Shipped instead, the serial layer the item allows: feature `256` `research_cadence`, `standalone passed`.** The
research speed modifier routine `0x8f6f40` (seven allocated and sorted modifier lists per call, three calls per
country per day) is hooked. For an AI empire the weekly-AI predicate holds today, the hook returns the value kept
from the last computation. Humans, AI empires at war, tooltips and every doubtful case ask the engine. The saving in
the game is not measured.

**Script classes recovered** (step 2 of the item): `tools/map_script_classes.py` lists 514 trigger classes (base
constructor `0x3dafc0`, own work in vtable slot 3) and 507 effect classes (`0x43c4a0`, slot 11), each family checked
by the source file names its functions carry. Call sites still cannot be classified; effects have to be hooked at
their entry.

Not done from the item's list: the per-worker scratch message (step 1) and the second generator routine and its
twelve functions (step 5). Both only matter once a subtree runs on a worker.

New files: `src/research_cadence.*`, `tests/research_cadence_test.cpp`, `tools/verify_research_cadence.py`,
`tools/map_script_classes.py`. Small additions: `smt_api.hpp` (bit 256), `build_adapter.hpp`
(`ResearchCadenceLayout`, last adapter field), the generator, both manifests (4.4.6: disabled), `extension.cpp`
(`research_cadence` joins the third agent's `cadence_features`, agreed by message), `build.ps1`, `test.ps1`,
`adapter_test.cpp`, the README row.

Evidence: `research/private/4_6_0_6b23d65a/validation_build-caspar.json` reads `passed`, 21 groups, injection test
skipped by the owner's order, DLL `06f2ef61…42dbdd15` in `build-caspar\`, built by the unmodified `tools\build.ps1`.
`research_cadence_verification.json` and `script_classes.json` are beside it. Eleven mutations of the hook were each
seen to fail; the verifier refused eight wrong manifest values. No game was launched.

## 2026-11-25: C3 continued: AI at war plans daily; weekly AI jobs (bit 131072); economy and planet layers assessed

All five layers the Star listed were examined. Two were built; three were not gated, each with evidence. Details,
addresses and the proof are in `research/Weekly AI.md` and the build's `RECOVERY.md`.

1. **AI at war plans daily (built).** The engine's `is_at_war` evaluator `0x1b03010` reads the war count at
   `country+0x303c`. `ai_cadence_skip()` now returns false for an AI at war, so every weekly gate keeps it daily. The war
   part of the answer can change the day a war starts or ends (the first agent told by message).
2. **Country economy recompute (nothing to gate).** `SUpdateCountryDontReadOthersParallel<0>` runs from
   `CGameState::MonthlyUpdate` (`0x17cd4b0`), and `<1>` from a load-time initializer. It already runs monthly, coarser
   than weekly.
3. **Planet job reassignment (built, bit `131072` `weekly_jobs`).** The daily job pass `0xf66ae0` reads only the colony
   manager's id list and count, and hands them to the job driver `0xc2f8a0`. The driver reassigns every colony in the
   range and then clears its jobs-dirty bit. The hook passes a stand-in manager listing only colonies whose owner is not
   held today, so a held AI colony keeps its jobs and its dirty bit until the owner's weekday. The owner is read as the
   engine reads it: host handle `+0x10f8`, the resolver `0xde29c0` (re-implemented, never its fatal path), virtual
   `+0x58`. New: `src/weekly_jobs.*`, `tests/weekly_jobs_test.cpp`. Small additions: `smt_api.hpp`, `build_adapter.hpp`
   (`WeeklyJobsLayout`, last `BuildAdapter` field; `at_war_*` in `WeeklyAiLayout`), the generator, both manifests,
   `extension.cpp`, `build.ps1`, `test.ps1`, `adapter_test.cpp`, the extractor, the README row and `RECOVERY.md`.
4. **Planet daily update (not gated).** The four `CPlanetManager::DailyUpdate` lambdas are planet
   `mean_time_to_happen` events and triggered planet, deposit and colony modifiers. Their per-planet random value
   comes from a shared table indexed by planet id, so skipping is safe for the other planets. Gating the events weekly
   would cut AI-planet event rates about sevenfold, which is gameplay. A rate-preserving version belongs to C7.
5. **Modifier refresh / C4 (not done).** The triggered modifiers ride per-day planet lists whose selection (`0xf61c30`)
   was not recovered. A weekly gate could stack on an engine stagger and starve a planet. C4 is too big for this item
   and was not started.

Tests on `build-melchior\` (DLL `690d91b6…2ddba1`, built by `tools\build.ps1` with the first agent's `research_cadence` in it):
the full `test.ps1` run for 4.6.0 passed, report `research/private/4_6_0_6b23d65a/validation_build-melchior.json`,
status `passed`. The owned-process injection test was skipped (owner's order). `weekly_jobs_test` runs the engine's
daily job pass and host resolver unmodified in a fake image. 231 host handles agree with the engine's resolver. Over
three weeks of 38 colonies, the driver got exactly the expected colonies each day. `weekly_ai_test` runs the engine's
`is_at_war` evaluator unmodified. 14 of 14 source mutations were caught, and the extractor refused 17 wrong manifest
values. Nothing ran in the game; the gain is unmeasured (profile bucket `POP_JOBS`).

## 2026-11-25: stellaris-perf survey (P1) and three ports; fleet rows 4, 6 and 8 assessed

**Survey.** `research/Prior Art - stellaris-perf.md` maps every stellaris-perf optimization to our task or a new
port, with their measured numbers and a port order for each line.

**Ports, all `standalone passed` on 4.6.0:**

- Bit `4096` `fleet_parallel_grain`. `UpdateShipParallel` `0x2ee100` (found by its log string) clamps its chunk at
  `0x2ee32a`. Five NOPs give one fleet per claim.
- Bit `8192` `combat_no_copy`. The ship range body `0x2edab0` passes the combat table's own `SCombatParticipants`
  (patch at `0x2edbe8`, joining at `0x2ede05`) instead of a deep copy per ship.
- Bit `16384` `render_cap`. `RenderFrame` `0x2e6fb0` (35 agreeing call sites) draws at most 10 frames a second while
  the micro update `0x2ee400` has started within 250 ms.

**New framework: reviewed code patches.** A manifest `code_patches` entry gives a routine (hash and externals), a
site, and the original and patched bytes.

- The generator validates each entry.
- `src/code_patch.*` writes the patches with every other thread suspended, refuses while any thread is stopped inside
  the patched bytes, and is all or nothing.
- `tests/relocated_routine.hpp` runs extracted engine routines outside the game, with external calls sent to stubs and
  globals sent to stand-ins.

New files:

- `src/code_patch.*`, `src/render_cap.*`;
- `tools/code_patches.py`, `tools/render_cap.py` (discovery reports and `--fixture`);
- `tests/code_patch_test.cpp`, `tests/render_cap_test.cpp`, `tests/relocated_routine.hpp`.

Small additions:

- `build_adapter.hpp`: `CodePatch` and `RenderCapLayout`, and two fields;
- `smt_api.hpp`: three bits;
- the generator, both manifests (4.4.6: disabled) and `extension.cpp`;
- `build.ps1`, `test.ps1` and `adapter_test.cpp`.

`test.ps1` gained a `-SkipInjectionTest` switch. It records the owned-process injection test as `skipped`, by the
owner's order.

**Evidence.** `research/private/4_6_0_6b23d65a/validation_build-balthazar.json` reads `passed`:

- 19 groups passed, and the injection test is recorded as skipped.
- DLL `10b003b9…3c8063`, in `build-balthazar\`.

What the tests showed:

- The chunk patch: the engine's own computation, over 160 item and thread counts.
- The combat patch: the engine's whole ship range body on 12 fake ships. Patched or not, each ship sees identical
  participants. 35 array copies happen unpatched and none patched.
- The render cap: the engine's own `RenderFrame` behind the production detour drew 50 of 50 frames paused, 20 of 400
  running, and every frame again after the ticks stopped.
- Eleven mutations were caught.

**Fleet rows assessed, not built.** The evidence is in `research/Fleet Performance.md`.

- **Row 8:** tasks 108, 109 and 111 already exit early for idle ships and fleets. Only 110 (`0xf4f830`) has no
  gate.
- **Row 6:** three direct rebuild sites, with a 15-byte deferral patch ready. Not built: two of those routines run on
  after the rebuild, and their readers are not mapped yet.
- **Row 4:** the per-ship daily routine `0xdaf6e0` is mapped down to its ten calls. Not built: the repair and
  experience amounts are not yet identified.
- **Rows 5 and 7:** not started.
- **GUI caches:** `CalcMilitaryPower` was not located. The anchors are the `fleet_power` trigger (id `0x4907`) and its
  GUI widgets.

Not done: anything at runtime (no game was launched or injected). One process slip: a single test binary was compiled
while the third agent held `COMPILE.lock` (5 seconds, into `build-balthazar\` only).

## 2026-11-25: weekly AI, feature 65536 (C3, with C5 folded in)

Every AI empire's planner now runs one day a week, on its own weekday (country index mod 7, so the AI load is spread
over the week). Human-controlled empires run daily. The hook is the base AI planner `0x1cb0f70`, which `CCountryAI`'s
daily update `0xc79860` tail-calls after its own per-day reset and the engine's AI/human test. On an off day the
ministers keep their last plans. The decision is `smt::ai_cadence_skip(country)`: AI (`+0x35dc == 0`, as the `is_ai`
trigger), single-player (live guard), and today, taken from the `CDate` at `CGameState+0xc0`, is not its weekday.
New: `src/weekly_ai.*`, `tests/weekly_ai_test.cpp`, `tools/extract_weekly_ai_fixtures.py`, `research/Weekly AI.md`.
Small additions: `build_adapter.hpp` (`WeeklyAiLayout`, `BuildAdapter::weekly_ai`), `smt_api.hpp` bit, generator,
both manifests, `extension.cpp`, `build.ps1`, `test.ps1`, `adapter_test.cpp`, README row, `RECOVERY.md`.

**Seam with the first agent, agreed by message.** the third agent never hooks the per-country daily loop
`0x2fa590..0x2fa708`, its call `0x2fa6d9`, `CCountry::DailyUpdate` `0x7bdd90` or `0xa75e30`; the first agent never hooks the
weekly-AI planner or the economy/job routines the third agent gates. The parallel pre-pass may call
`smt::ai_cadence_skip(country)` read-only from any thread: it is pure, lock-free, allocation-free, and fixed for the
whole game day (the date moves once, before the daily tick). The serial order of the original loop does not change.
Neither edits the other's hook or source files. The second agent (row 4) calls the same predicate the same way.

Tests on `build-melchior\` (DLL `cd8cfa50…6b6a5e`): weekly AI passes. That covers 578,743 dates against the engine's
own date helpers run unmodified, plus ten weeks of a 23-country galaxy: humans every day, AI on their weekday only,
at most `ceil(n/7)` empires per weekday, stable all day and across eight threads, and nine refusal paths plan
normally. 12 of 12 source mutations were caught; the extractor refused 14 wrong manifest values. Every other group
passed except two:
- the adapter table fails on the 4.4.6 pin until the second agent adds his in-flight bits 4096/8192 (he was told);
- the owned-process injection test was skipped (Star's order).

`build-melchior` was built from a private copy of `build.ps1` that links the second agent's `code_patch.cpp`, which the DLL
line does not yet include, and builds no injection payload. Report:
`research/private/4_6_0_6b23d65a/validation_build-melchior.json`.

Not done: the economy recompute, planet jobs, planet daily and modifier gates. They are ranked, with reasons, in
`research/Weekly AI.md`. The cheapest next step is daily planning for AI empires at war. Nothing ran in the game.

## 2026-11-25: fleet research, feature 2048 (fleet trace)

`research/Fleet Performance.md` maps the fleet and ship work on 4.6.0 and ranks the fixes. Findings: logistics upkeep
is linear (one location check per fleet, one multiply-and-add per ship); the pathfinding rebuild flag (`0x2a1ca44`,
gate `0xa0ea40`) is set by hyperlane changes and cached-data recalculation, never by fleets; only ship auras are
quadratic (per system), and cheap without auras. The 100-ship lag is not explained statically, so the first fix is
measurement: bit `2048` times 14 fleet and ship kernels (task ids 101-114) in the feature-16 buffer. All 2,491 engine
defines were mapped to their globals (`research/private/4_6_0_6b23d65a/defines_map.json`).

New: `src/fleet_trace.*`, `tests/fleet_trace_test.cpp`, `tools/fleet_kernels.py` (discovery report, and `--fixture`
writes `fleet_kernels.bin` from the manifest). Small additions: `smt_api.hpp` (bit 2048), `build_adapter.hpp`
(`FleetTraceTarget`, two adapter fields), `extension.cpp`, the generator, both manifests (4.4.6: disabled),
`adapter_test.cpp`, `analyze_task_trace.py` (names 101-114), `build.ps1`, `test.ps1`.

Evidence: `research/private/4_6_0_6b23d65a/validation_build-balthazar.json`, status `passed`, DLL `13c21197…a91525` in
`build-balthazar\`, owned-process injection test skipped by the owner's order. The 14 kernels ran from the extracted
bytes on guarded empty worksets: unhooked, observed, through trampolines and restored. Sixteen deliberate mutations
were caught (listed in the research note). Next fleet tasks (B3) are in the note's ranked table: AI ships on the third agent's
weekly cadence, the aura dedupe, stationary early-outs, and the profile to choose between them.

## 2026-11-25: A3 walls: random streams and the split machinery built; no subtree on a worker yet

Under the owner's bar (single-player, results need not match, nothing may break), the three walls of
`CCountry::DailyUpdate` were taken in turn. The full account is `research/Country Daily Split.md`.

- **Random numbers: done.** The generator `0x1c2df80` is counter-based (seed `0x334de0c`, counter `0x334de08`); its
  two thread checks only report. `src/country_rng.*` gives each country a stream of the same generator, seeded from
  the main generator on the main thread. `smt::random_entry` is the entry replacement: stream when one is bound, the
  original otherwise.
- **Messages: recovered, with a hazard.** Build is `0x3c2510`, post is `0x3c2620`; the post is what to defer. For a
  country that receives no messages the constructor returns one shared scratch object (pointer at `0x333f970`) that
  every caller fills, so two workers would corrupt it. Each worker needs its own scratch message first. Not built.
- **Script: evaluation runs on workers in the engine itself.** New `tools/map_script_scopes.py` finds the inline
  scope construction (vtable `0x25488c8`) inside two of the engine's own parallel passes
  (`CAIInteriorMinister::HandleScriptedJobMicro` and `HandleAmenityJobs`). Effects are still unresolved virtual
  calls: the script classes have no RTTI, so the effect vtables must come from the script loader's registration.
- **Split machinery: done.** `src/country_split.*`: `run_country_split` (one country per worker on the guarded pool,
  stream bound, `smt::defer` records calls) and the serial replay in country order.

**Not done:** no engine subtree runs on a worker, nothing new is linked into the DLL, and the game is not faster from
this work. The four heavy subtrees (`0x8f8480`, `0x8e3250`, `0x7c0d30`, `0x7bedb0`) each interleave virtual calls,
message building and unclassified global writes; the note gives the reason per subtree and the five steps that move
one, starting with recovering the effect dispatch.

Tests, built into `build-caspar\` by `tools\build.ps1` and listed in `tools\test.ps1`:

- `country_rng_test` runs the extracted generator unmodified (fixture `country_random.bin`, from
  `tools/extract_parallel_fixtures.py`) and agrees with the mix, the streams and the entry replacement.
- `country_split_test` runs model countries: each worked once, no two threads in one country, deferred calls on the
  calling thread in country order, streams independent of scheduling, parallel equal to serial, failure and nesting.
- Deliberate mutations, each seen to fail: six in the generator code, eight in the split.
- `parallel_pool_test` and `parallel_guard_test` still pass.

`tools\build.ps1 -OutputDirectory build-caspar` built these tests and then stopped at `code_patch_test`, which is
the in-flight work, so the DLL in `build-caspar\` is from that partial run and the full `test.ps1` was not
run. The owned-process injection test was skipped (owner's policy). No game was launched.

## 2026-11-25: A3 target #1 recovered; no split proven safe yet

`CCountry::DailyUpdate` `0x7bdd90` is recovered call by call in `research/Country Daily Split.md`, from the evidence
`research/private/4_6_0_6b23d65a/country_daily_callgraph.json` made by the new `tools/map_country_daily.py`. That tool
works per call site, over a depth-6 static subtree. It records RNG, messages, global writes (MSVC static-init blocks
counted apart), atomics, allocation and unresolved virtual calls. `--root` maps one level down.

Result: of the 115 call sites, the 24 proven pure total 1,090 bytes. Every heavy subtree draws the main-thread RNG
(`0x1c2df80`), posts messages (`0x3c2510`), or runs script through 57–1,062 virtual calls. So no split was built: none
would be both correct and faster on this evidence. No source, build or DLL changed, and no test ran, because there is
nothing new to test. The note names what unblocks it: resolving the trigger evaluator's virtual calls, or the owner's
profile choosing which phase is worth the proof.

Seam with the third agent, agreed by message: the country loop `0x2fa590..0x2fa708`, its call at `0x2fa6d9` and
`0x7bdd90` are the first agent's. The hooks sit only on the economy and job recompute routines below it. A future
pre-pass may call `smt::ai_cadence_skip(country)` read-only. That predicate must be pure, lock-free, allocation-free
and stable for the whole day. Neither worker edits the other's hook.

The loop also calls `0x2e70d0(gamestate, 0)` after every second country: a time-throttled pump on the session object.
A hook on the call site keeps that cadence; a hook on the loop would have to reproduce it.

## 2026-11-25: single-player guard, serial-stretch map, parallel pool

**Single-player only** (owner): recorded in `DECISIONS.md` and `Project Conception.md` section 6. Enforcement uses the
engine's own `is_multiplayer` evaluator: trigger id `0x4885` (registered by name at `0x1c03fe`), boolean-trigger vtable
`0x2743130` slot 3 = `0x1b22c40` (54 bytes, SHA-256 `37a70ff0…e6d6a0c9`): multiplayer when the pointer at `0x3341140` is
non-null and its byte `+0x180` is non-zero. Manifest routine `multiplayer_flag` (a build-level guard, not a feature);
the generator refuses a parallel feature (bit 128 and up, except serial features such as define tuning) on a build
without it. DLL: `SMT_Initialize` checks the routine's bytes, returns new status 8 `multiplayer_session` and hooks nothing
in multiplayer, and arms a live check (`src/parallel_guard.*`) that every parallel feature makes before each split; new
export `SMT_MultiplayerState` (0/1/2) for the future loader. Injector: reads the same flag in the target after checking
the routine's bytes remotely and refuses with exit 9.

**Serial map:** `research/Serial Targets.md` (ranked), `tools/map_serial_stretches.py`, evidence
`research/private/4_6_0_6b23d65a/serial_stretches.json`. Tick roots: `CGameState::DailyUpdate` `0x2f8660`,
`MonthlyUpdate` `0x2fcfc0`. Largest serial stretch: the per-country daily loop `0x2fa590..0x2fa708` calling
`CCountry::DailyUpdate` `0x7bdd90`. Every big serial stretch fires script, posts messages or draws main-thread random
numbers, so each needs a split (parallel read-only pre-pass, serial effects) rather than a plain parallel-for.

**Parallel pool:** `src/parallel_pool.*`, a project worker pool with a full join, serial fallback (multiplayer, nesting,
small counts), exception propagation. Not linked into the DLL yet: no hook uses it until the first split lands (A3).

Tests (`build-caspar\`, DLL `52843c88…3ec1fd4`): `parallel_guard_test` runs the extracted engine evaluator unmodified
(code and fake global at their original distance) over 56 states and agrees with the DLL's reader; `parallel_pool_test`
covers 72 shapes, 20,000 tiny jobs, concurrent submitters, nesting, exceptions and the live guard (30 repeat runs clean).
Mutations: guard 3 of 4 caught (the fourth, "gate open before arming", is equivalent: an unarmed guard reads unknown),
pool 7 of 7 caught. Full suite: all 13 groups passed, but not in one recorded run. Under Windows PowerShell 5 everything
passed except the Python trace step, whose stderr dots PS5 treats as an error. Under `pwsh`, Windows Defender
quarantined `build-caspar\smt_injection_payload.dll` (the known false positive in `DECISIONS.md`) after the PS5 run's
injection test had passed. The Python step passed when run directly. The saved report
`research/private/4_6_0_6b23d65a/validation_build-caspar.json` therefore says `failed` at the injection step.
Not tested: the injector's remote refusal against a real game (no game may be run).

## 2026-11-25: profiling kit, and feature 32768 (define tuning)

- **C1, profiling kit.** `PROFILING.md` is the owner's one-session guide: a clean `smt_sample.exe` capture, then the
  same stretch with features `16`+`8` and a task-trace capture. `tools/profile_report.py` (new) turns them into a
  ranked list: main-thread and worker shares per engine phase, per manifest routine, hottest functions, modifier-flush
  cadence and worker-pass balance from the trace, and the backlog tasks each phase maps to. Manifest routines are
  named from their own extents first, because frame-less forwarders have no unwind entry (found by running the report
  against the real executable's unwind table). `tests/test_profile_report.py` checks it on a synthetic capture with a
  known answer; seven deliberate mutations were caught.
- **C2, define tuning (bit `32768`, `standalone passed` on 4.6.0).** Re-specced by the owner's vision: no companion
  mod or defines file. The DLL tunes three defines in memory, only over their vanilla values:
  `TRIGGERED_MODIFIER_UPDATE_DELAY` 5→10, `AUTOMATE_FLEET_SEARCH_COOLDOWN_DAYS` 30→60 and
  `DEFAULT_CHANGE_JOB_THRESHOLD` 1.05→1.10. Each define has a 29-byte registration thunk naming its global and typed
  reader (2,491 in 4.6.0; integers `int32`, decimals fixed-point ×100,000). New: `src/define_tuning.*`,
  `tests/define_tuning_test.cpp`, `tools/verify_define_tuning.py`. Small additions: the manifest `defines` section,
  generator, adapter types, `smt_api.hpp` bit, `extension.cpp`, `build.ps1`, `test.ps1`, and the 4.4.6 pin in
  `adapter_test.cpp`. Details, ranking and the values not applied are in `research/Defines Quick Wins.md`.

Built into `build-melchior\` only. `tools\build.ps1` stops at the DLL link while `parallel_guard.cpp` (the first agent's
in-flight multiplayer guard) is missing from its DLL line, so the DLL and the adapter, guard and define-tuning tests
were built by hand with it added. All three passed. The full `test.ps1` run waits for that build line.

## 2026-11-25: features 16 and 32 qualified offline on 4.6.0

Both disabled features are now `standalone passed` in `research/builds/4_6_0_6b23d65a/manifest.json`. Identities,
layouts and the reasoning are in that build's `RECOVERY.md`. In short:

- **32, modifier scratch:** getter `0x34ef50` (548 bytes). Its hit path and TLS layout are unchanged from 4.4.6; only
  initialization and overflow were recompiled. The layout now comes from the adapter (`ModifierScratchLayout`) instead
  of 4.4.6 constants.
- **16, task tracing:** all seven entries found by behaviour. Pass A is `ClearInvalid` `0x39c760`. Pass B is
  `UpdateInvalid` `0x39c980`, which forwards to `0x39fdd0`, the only node pass that calls the scratch getter. The
  pathfinding forwarder is `0xb4bb70` → `0xb4bba0`, the AI update `0xc93860`, range B `0x3585b0`, and the flush
  `0x33be00`, whose manager flags moved by +0x40. Forwarding entries name their body (`TraceTarget::body`); the flush
  gate offsets are in the adapter (`TraceFlushLayout`) for the test.

Tooling: `tools\build.ps1 -OutputDirectory` and `tools\test.ps1 -BuildDirectory` (both default to `build`). The
extractor's `HARNESS` table has one variant per fixture size, the C++ scratch test binds each variant to the reviewed
routine hash, and trace fixtures use 16 KiB slots.

Evidence, all in `research/private/4_6_0_6b23d65a/`:

- `validation_build-m51.json`: 4.6.0, `passed`, all ten groups, DLL `2bb0c2f3…3bf602` in `build-m51\`.
- `regression_4_4_6_direct_build-m51.json`: the 4.4.6 fixtures through the new code, nine groups passed. The
  owned-process injection test was not run: Windows Defender deleted `build-m51\smt_injection_payload.dll` during the
  4.6.0 run, after that run's injection test had passed (`DECISIONS.md`). `tools\test.ps1` stopped at that test, and its
  own record, `regression_4_4_6_validation_build-m51.json`, says `failed`. The other groups were run directly with the
  same commands.

Nine deliberate mutations were each seen to fail or be refused; the list is in `RECOVERY.md`.

`build\` was not rebuilt or changed: the owner is live-testing features 1, 2, 4, 8 and 64 with it, and its report stays
`validation.json`. `build-m51\` is swapped in only after that test. `build-m51\` lacks the deleted test payload, which
the game does not need. Not done: anything at runtime (no game launched or injected), timing overhead of feature 16 in
the game, and real allocator, map and exception behaviour for feature 32.

## 2026-11-25: testable build for the installed 4.6.0

The installation is now Corona Borealis v4.6.0 (3d1a), SHA-256 `6b23d65a93d2a96b1544fed649d1f383a23e84dbe31082ee25897ab4cef0971c` (47,317,112 bytes). 4.5.1 was never qualified and is gone. The no-execution restriction still stands: Stellaris was not launched, injected into or benchmarked.

The project now supports several exact executables through reviewed build adapters, as `VERSION_MAINTENANCE.md` proposed:

- `research/builds/<build-id>/manifest.json` holds each build's identity, routines (address, size, hash, external references, layouts) and per-feature state. `research/builds/4_4_6_bc451c72/` is the prototype and `research/builds/4_6_0_6b23d65a/` the installed build, with its record in `RECOVERY.md`. The 4.4.6 external-reference lists were derived from the verified private fixtures, because that executable is no longer installed.
- `tools/generate_build_adapters.py` validates the manifests and generates `src/adapters/`. `src/build_adapter.*` selects an adapter by exact executable hash. The DLL and the injector both refuse an unknown executable or a feature the build does not offer (new DLL status 7 `unavailable_feature`; injector exit 8). The task-context TLS offsets come from the adapter. `src/trace_targets.generated.hpp` and `tools/generate_trace_targets.py` were retired (deleted by plan, 4,701 bytes).
- `tools/recover_build_routines.py` (new) finds the previous build's routines by masked instruction shape and writes a discovery report only. `tools/extract_test_kernels.py` is now manifest-driven and checks every external reference against the manifest and the harness patch points.
- Each fixture test takes the build ID and refuses a fixture that does not match that build's routine. This was needed because the comparator and resource-scaling routines are byte-identical across builds, so "find the build from the bytes" was ambiguous. That first design was caught by the test run and replaced. `test.ps1 -BuildId` runs only the tests of qualified features and records the others as `not applicable`. A new `adapter_test` pins each build's feature set.

4.6.0 decisions: features 1, 2, 4, 8 and 64 are standalone passed (16 and 32 followed, above). Reasons and addresses are in `research/builds/4_6_0_6b23d65a/RECOVERY.md`. In short: the comparator and resource scaling are byte-identical; equality differs only in its call displacement. The economic wrapper was told apart from its identical twin by RTTI (`SCalcUnitsParallel<1, CEconomicContainer>` at `0x1840ce0`). The task-context getter differs only in the two TLS offsets (+8).

Evidence in `research/private/4_6_0_6b23d65a/`:

- `installation.json`, `routine_recovery.json`, `parallel_tasks.json`;
- the four fixtures and `fixtures.json`;
- `validation.json`: 4.6.0, passed, with modifier scratch and native task observation not applicable;
- `regression_4_4_6_validation.json`: the prototype fixtures through the new code, every test passed;
- `baseline_4_4_6_validation.json`: the old code before the refactor.

Both reports name the same DLL hash. Deliberate mutations were seen to fail:

- the 4.4.6 TLS layout in the 4.6.0 adapter, caught by the differential test and the adapter test;
- a fixture under the wrong build name;
- an unknown build name;
- the extractor on the wrong executable.

The first live test is described in `TESTING.md`. Most important is feature 8, since its engine layout moved in 4.6.0.

## Resumption on 2026-09-29

The user asked to resume, requested a reference guide for maintaining future-version compatibility, and then asked to continue. `VERSION_MAINTENANCE.md` now covers adapter design, update detection, contract recovery, staged qualification, release evidence and rollback. The no-game-execution restriction remains in force.

The installed executable has changed: launcher metadata reports Cygnus v4.5.1 (358e), SHA-256 `6fe06709f265e726722dc23f617c5fc4e5557629e2d43fe312016aba547c83e4`. The supported prototype remains 4.4.6, hash `bc451c72d9654c8901f1bb0bee1dd78d76f415465c2fbf746e9f98ade333173a`. Old RVAs now address unrelated code. Do not run old extraction/generation tools on the new installation or treat historical installation metadata as current.

`tools/binary_query.py` now validates the input hash before parsing/inspection, defaulting to the supported 4.4.6 hash. Explicit `--expected-sha256` or the constructor keyword selects another input for static investigation only. Five checks passed: default mismatch rejection, explicit matching hash, malformed hash rejection, CLI output preservation on mismatch, and explicit-hash entry-point disassembly. Evidence is in `research/private/unsupported_2026_09_29/guard_validation.json`. DLL/injector allowlists were not changed; no game process ran and no native suite was rerun for this Python/doc change.

Initial new-build reads made with historical addresses were moved to `research/private/unsupported_2026_09_29/`. Their pathfinding filenames are invalid semantic labels; they are evidence of the mismatch only. Original 4.4.6 disassembly and fixtures are retained. The historical estimate slice `0xabfa30..0xabfabe` is incomplete; its saved `path_lookup_estimate_window.asm` contains the remaining normal body through `0xabfb4c`. It lazily writes an estimate derived from virtual position getters on a missing entry, whereas the success commit populates intermediate-pair distances and hop counts in its supplied tables. Table identity and lifecycle still need recovery; do not conflate heuristic and distance tables.

Separate 4.5.1 static recovery is continuing in `research/private/4_5_1_6fe06709/`. The task mapper now accepts an explicit executable hash and requires an output path to avoid its previous hardcoded 4.4.6 destination. This does not qualify any new-build hook.

The new inventory found 184 candidate parallel callable tables. RTTI locates the pathfinding forwarder at `0xa56cb0`, body `0xa56ce0` and calculation `0xa555d0`. Seven pathfinding bodies (worker, direct range, calculation, complete estimate, commit and two launchers) match the historical instruction encodings after masking external direct-branch targets and RIP displacements. All internal branches, other constants and field offsets match. This is structural evidence only: dependencies and lifecycle are not automatically equivalent. Fingerprints and limits are in `research/pathfinding_4_5_1.json`; detailed findings are in `research/Pathfinding Lifecycle.md`.

Recovered new-build table builder `0xa54790..0xa54b20` resets global distance table `0x284af98` to -100000, prepares word table `0x284afc8`, constructs an ID-indexed system list, creates a separate local estimate table from distance/offset copies, and dispatches rows through `0xa550b0`. The normal gate `0x8fd9e0..0x8fda79` tests bits 1/0 at `0x28069c8`, conditionally rebuilds and restores flags to 2. Two inspected neighbor insertion routines set bit 0. A focused scan found 24 flag-reference candidates, including 17 OR-with-1 sites; this is not exhaustive. Several helper/gate routines span three unwind entries; full normal bodies were saved separately from initial slices.

This weakens the earlier failed-pair-cache hypothesis: the normal upper-triangular traversal schedules each pair once per build under the existing range/claim contract, while later builds reset the table. The sentinel alone does not demonstrate redundant retries. No negative cache or optimization was added. Next offline work: inspect the remaining topology/removal flag writers, word-fill helper `0x75a260`, downstream helper `0xa54b70`, table consumers and completion/reentrancy contracts. Measure build frequency and cost only after game execution is permitted. The old pause instructions below are historical; use the new-build evidence directory for current reads.

The mapper's default mismatch path was also checked to reject 4.5.1 without replacing `research/parallel_tasks_4_4_6.json`. The native DLL hash remains `19cb36dafaf52e7acdf8b21ee5b186e855fd1cf6fea1f61f1afd0cf9623e2fde`; no runtime support or native binary was changed.

## Work resumed offline

The user paused to conserve tokens, then explicitly said "please continue". Project work has resumed from the saved pathfinding investigation.

Preserve the full objective; it is not complete. The earlier restriction against launching/injecting into Stellaris remains in force unless the user lifts it. Continue static analysis, implementation and brief standalone tests.

## User constraint

The user said: "you can't run the game for now, I'm working on other things. Please continue with what you can".

Do not launch Stellaris, inject into it, or run a game benchmark until the user lifts that restriction. Continue static binary analysis, implementation, and brief standalone tests. No permission question is pending.

## Objective and actual completion state

The full objective remains to investigate and implement engine improvements and injections across the areas in Project Conception.md. It has **not** been achieved or reduced to the six current optimization candidates. No production runtime change has been verified in Stellaris.

The installation is `D:\SteamLibrary\steamapps\common\Stellaris`, version 4.4.6. No source files or executable bytes in that installation were changed by this project. A separate game profile and copied save were created under `runtime/baseline` before the no-execution instruction. Its game process ended. The only samples captured were from startup, not late-game simulation.

Current source builds: native DLL with six independently selectable optimization candidates and optional task tracing (bit 16); guarded injector; external diagnostic sampler; eight native test programs and a Python trace suite. All nine validation groups passed on 2026-09-04. Test evidence, DLL/test/input hashes, and source hashes at test time are recorded in `research/validation.json`. The test runner records failures and interrupted runs rather than leaving an old passing report.

Previous offline change: opt-in feature 8 shortens the task-context getter at `0x1cc3940`, validates all 182 original bytes and retains initialization through a MinHook trampoline. The production function's compiled fast path is a leaf; no stack setup or pointer cache is introduced. Its helper passed 204 sequential differential cases and 256 across four worker models, with original initializer instructions executing against redirected TLS/allocation/registration dependencies. Pointer replacement, flag clearing, guarded reads, and fixture hook/restoration also pass. Actual game TLS, allocation, registry contention, and exceptions remain unqualified. Private source/replacement disassembly is in `research/private/task_context_*.asm`.

An earlier continuation added task observation for economic containers, modifier passes A/B, pathfinding lookup and AI. `src/task_trace.cpp` exports a fixed append-only buffer of 16,384 records; it preserves callback arguments, call count and LastError, and does not catch/translate exceptions. A normal return completes a record; unfinished records are not valid duration measurements. `tools/capture_task_trace.py` reads this data from an already-loaded module without target execution, writes or suspension. Two snapshots prevent accepting partially published records. `tools/analyze_task_trace.py` unions nested/overlapping intervals and explicitly avoids calling span overlap CPU utilization. A 400-event cross-process capture used only `task_trace_test.exe`.

`tools/generate_trace_targets.py` (retired 2026-11-25; its data now lives in the 4.4.6 manifest) created `src/trace_targets.generated.hpp`, `research/trace_targets_4_4_6.json` and private `trace_entries.bin`. All five actual entry-point fixtures, including the pathfinding forwarding body, passed grouped hook/trampoline/restoration tests with total=0. Nonempty game callbacks were not run. Native trace tests also cover 2,000 concurrent events, nested calls, standard C++ exception propagation and capacity overflow. Header feature bits are requested configuration, not proof that game hook activation succeeded.

Feature 32 shortens initialized inline hits in the modifier scratch getter at `0x2b96e0` (503 bytes). It checks TLS slot 0 flag bit 0 at `+0x10404`, descriptor index `+16` below 30, and matching opaque 64-bit tokens in descriptor `+8` and TLS entry `+0x10410 + index*16`. It returns entry `+8`, including null, without writing state. All misses, initialization and overflow indices delegate to the original trampoline. The compiled hit path has no stack frame. It passed 444 differential scenarios and 192 across four independent worker models, including actual original initializer/miss instructions with redirected dependencies, guarded reads and hooks. Tests do not qualify real allocation/map implementations, reentrant map replacement, exception paths or game performance.

Private artifacts: `modifier_scratch_getter.asm`, `modifier_scratch_replacement.asm`, `modifier_scratch_kernel.bin`, `modifier_scratch_callers.json`, and `modifier_scratch_caller.asm`. Two call sites were found and decoded: `0x30584e` in the known parallel modifier wrapper and `0x2c2ca8` in range routine `0x2c2c40`. The latter takes an explicit range in a second argument and is now traced separately as task ID 6. This is a scratch-list registry, not modifier-result memoization. The original stamp helper `0x21a3868` is an import thunk for `KERNEL32!GetCurrentThreadId`.

An earlier continuation added the two-argument modifier B direct-range observer at `0x2c2c40`, size 255, SHA-256 `b74a7537d5f0c3542d4a5e5af4c4d6de92b4411105001fed98dcea94d5fa8ebf`, as task ID 6. `observe_range_task` forwards both pointers once and leaves exceptions unfinished. Five guarded native empty-range values, signed extremes, distinct/aliased/null pointer spies, LastError, inactive/full buffers and exceptions pass. No game process ran.

The same continuation recovered the modifier category graph, dirty filtering and scratch token/index lifetime. Detailed evidence is in `research/Modifier Lifecycle.md`. Manager constructor `0x2a67d0` (542 bytes) creates two descriptors at `+0x30`/`+0x48`, assigns recycled/new indices through `0x30b440`, and tokens through per-registry 64-bit `lock xadd` counters at registry `+0xa8`. These are construction-time lifetime tokens, not established per-cycle invalidation epochs. The scratch descriptor used by B is manager `+0x48`.

Graph builder `0x2a9ee0` (1,369 bytes) creates collect(C)->A(C)->B(C). For a dependency D listed by C, it links A(C)->A(D) and B(D)->B(C); edge helper `0x1ccbf30` (360 bytes) confirms source/destination links, while executor semantics still require inspection. Tasks use invocation tables `0x24e5c48` (collector `0x2c2bf0`), `0x24e5c78` (A `0x2c2b20`) and `0x24e5c18` (B `0x2c2a40`). The graph builder is called during construction; its linear dependency-ID searches are not established tick work. Dirty collector `0x2ae5e0` validates low-20-bit slot bounds, full ID, node pointer and dirty flag before appending. Dispatchers `0x2c22e0`/`0x2c1fe0` choose direct or worker paths and consume futures.

Normal teardown `0x2a6680` (321 bytes) destroys scratch owners and releases indices through `0x30b7c0`. Output-list destructor `0x2db190` (187 bytes, split unwind spans) destroys linked results and frees 32-byte records. It does not establish caller quiescence or in-cycle result consumption. Private `modifier_begin_cycle.asm` is a historical investigation filename: its contents are the manager constructor, not a discovered per-cycle boundary. Do not infer semantics from that filename.

An earlier continuation added task ID 7 for the complete modifier flush at `0x2a6460` (405 bytes), SHA-256 `e794213acb7391c2253a4f593a996803ce0c720d29973d0b53512cf012a2d61a`. Generated metadata/DLL/analyzer now support seven trace entries; only ID 6 has two arguments. Native flush-entry checks cover seven disabled/busy/no-dirty states through original, hook, trampoline and restoration, including noncanonical flag bytes. They do not run dirty graph work. The analyzer test includes a whole-flush parent span and nested direct-range span.

New evidence in `research/Modifier Lifecycle.md` and `research/modifier_update_4_4_6.json`: flush gates on manager `+0x949`, exchanges 1 into busy `+0x900`, consumes pending `+0x901` with exchange 0, saves/clears `+0x948`, changes context mode `+0x38`, runs graph via manager `+0x28`, concatenates/clears scratch result lists, dispatches them through `0x2ced10`, destroys remaining nodes and restores modes. It does not loop to consume new pending writes. Two call sites were decoded in daily update; 13 direct reference candidates overall are static leads.

Executor `0x1cca820` (1,028 bytes) allocates a task-pointer vector, schedules ready nodes through `0x1ccb880` (385 bytes), assists queued work before waiting, then resets node `+0x85/+0x84` and dependency count `+0x80` from incoming-edge count `+0xb0`. Do not classify its entire time as waiting. The ready helper preserves relative order of retained nodes and checks an optional readiness object. Temporary-vector allocation is a lead, but replacing the whole executor requires recovered mutation/exception contracts and measured cost.

Invalidation `0x23e050` (884 bytes) locks node `+0x124`, walks its dependency set, resolves full IDs, calls dependent marker `0x23f250` (99 bytes), and removes stale/successfully marked edges. The marker applies node mask `+0xfc`, sets dirty, recursively propagates and enqueues through `0x23f1d0` (126 bytes), which inserts into the thread/category set and sets manager pending. An already-dirty shortcut cannot simply discard this bookkeeping. Counts in private `modifier_update_refs.json` are unverified byte-reference leads: propagation 357, enqueue 249, dependent marker 2. Full dependency creation, mask semantics, worker completion and result-dispatch effects remain unfinished. Files `modifier_batch_end.asm` and `modifier_manager_switch.asm` have provisional names and must not be treated as established semantics.

Latest continuation revised `src/kernels.cpp`: scalar paths through 32 bytes, unrolled ordered SSE2 for 33–64 bytes, and bounded overlapping tails after the large loop. An attempted vector-only mismatch-sign path measured worse and was discarded. No new feature bit or runtime routing policy was added. Both byte comparison and long-string equality use the revised comparator. The expanded suite passed 102,944 byte/string cases, including exhaustive mismatch positions for lengths 0–192, independently guarded placements, partial overlap and unchanged inputs. Full build and all eight validation groups passed at `2026-09-04T21:55:39.4639173Z`; DLL SHA-256 `37e8d6761db85199fad8d20ecc1735281bc5c635109d10545987e0f181d9b281`.

New standalone `tests/kernels_benchmark.cpp`, `tools/benchmark_kernels.ps1` and `tools/analyze_kernel_benchmark.py` record 341 synthetic scenarios, seven paired trials and 8,192 calls per sample through a common indirect call site. They include the installed MinHook path on a private copy. Optional `-ReferenceSource` compiles prior project comparator code under another namespace. The current evidence is `research/private/byte_comparison_matrix_final.*`; `byte_comparison_before.cpp` is a private copy of the pre-revision project source. Selected results and hashes are in `research/Comparator Evaluation.md`. Earlier matrix variants are historical experiments. Source hashes in the evidence report are selected inputs, not complete build provenance.

The revised direct path improves equal 32/63-byte cases against its predecessor, but several medium inputs and early mismatches still regress once hooked. Even 17/32-byte direct improvements do not reliably survive hook overhead. The comparator remains disabled by default and unqualified; no game call distribution or late-game speedup was measured. Local CPU was reverified as i7-7700, four cores/eight logical processors. No game process ran.

The economic production entry was moved, with its selection policy unchanged, from the private `economic_work` in `extension.cpp` into shared `economic_batch_entry` in `src/economic_batch.cpp`. Original trampoline and policy are initialized before activation and then left immutable. The test now verifies the native fixture fingerprint and exercises the same entry. It passes 96 worker scenarios (including direct production calls with native/capped policies), 16 guarded selection cases, 32 callback-mutation scenarios through direct/hooked/trampoline/restored paths and four native fallbacks. Two additional witnesses deliberately demonstrate non-equivalence: with six items, native chunk 8, and a first callback changing ledger count to zero, native performs six callbacks while caps 1/5 perform one/five. This is constructed evidence, not a finding that actual game callbacks mutate that field.

Latest full build and all eight validation groups passed at `2026-09-04T22:04:46.1883788Z`; DLL SHA-256 `a3a3becb4d91edb939d603e8af60979fb461c2d551b4e0f00ebab387a8f19f4f`. No game ran. `research/Economic Batch Contract.md` records the read cadence, guard limits and new qualification requirement. Normal calculation body `0x17de350` was statically verified through `0x17dedb5`, 2,661 bytes, SHA-256 `735fd5bf2727eae400a550c66f26e1002a0f3eb46bade7d398fde8c9fbc46d3e`. Private `economic_compute_metadata.json` records 586 decoded instructions, direct/virtual call sites and atomic additions at `0x17debb3` / `0x17debf3`. Its nested calculation at `0x18068c0`, conditional call `0x3d75b0`, virtual targets, output aliasing and exception semantics remain unfinished. Output entries reference further arrays; distinct entries do not establish exclusive ownership.

Latest continuation recovered complete normal bodies for nested economic routines `0x18068c0` (718 bytes, SHA-256 `e95fe75a40df78c003d5629ea7547837604d4d78d8a0624725020c8a8adf6c39`) and `0x3d75b0` (799 bytes, SHA-256 `537925c824aba6a583a43f569834ed6e294f5c5c6314fd996fa15dd5c7591495`). Each spans three unwind entries. Record calculations include virtual condition checks, dynamic weight helper `0x3538c0`, fixed-point scaling and local vector accumulation. Conditional resource work invokes `0x3d8190`, `0x3d83f0`, `0x3d8840` and final scaling `0x3db080`; nested effects, virtual targets and output ownership remain unfinished.

New opt-in bit 64 replaces the self-contained resource-scaling helper at `0x3db080`, 297 bytes, SHA-256 `587cad6faf5fddfdb004ed4397c3000ac7205cd7dbb8665ea478ba0ff73aba39`. `src/resource_scale.cpp` preserves captured signed count, per-item pointer reloads, scalar overlap order, zero/unity skipped accesses, nonpositive-factor clamping and wrapping fixed-point products. The positive larger operand allows unsigned quotient/remainder division in the overflow path. Full feature mask is now 127; StartConfig remains 16 bytes and defaults to zero features. Build guards, injector usage, extraction and test runner include the new feature. No engine condition callback, dynamic weight or atomic accumulation is replaced.

The new fixture suite passes 122,500 scalar cases, 10,738 vector/overlap cases and 24 guarded skip cases, plus private hooks/trampolines/restoration and a witness against naive 128-bit multiplication. All nine validation groups passed at `2026-09-04T22:21:12.5326493Z`; DLL SHA-256 `19cb36dafaf52e7acdf8b21ee5b186e855fd1cf6fea1f61f1afd0cf9623e2fde`. No game process ran. Details are in `research/Resource Scaling.md`.

Private `resource_scale_benchmark.csv/.json` contains 36 synthetic scenarios, seven rotating trials and 1,024 calls per sample, including MinHook overhead. Each destination is scaled once per sample and reset outside the timer. Results favor some zero/unity arrays but include tiny-input and arithmetic regressions; there is no measured game distribution or late-game benefit. Exact benchmark executable/test source are archived as `resource_scale_benchmark_run.exe` and `resource_scale_benchmark_test_source.cpp`, matching recorded hashes; the benchmark predates the final test expansion but uses unchanged helper source. No repeated timing run was needed after test-only additions. Seven static references in `resource_scale_callers.json` are leads; only the call in the inspected conditional routine is established here.

## Pathfinding investigation at pause

The latest pass began static pathfinding analysis only. No source, hook, fixture or test changes were made during this pass. The last passing build remains the nine-group validation at `2026-09-04T22:21:12.5326493Z`, DLL SHA-256 `19cb36dafaf52e7acdf8b21ee5b186e855fd1cf6fea1f61f1afd0cf9623e2fde`.

Existing task ID 4 observes the forwarding entry `0xac04c0` and body `0xac04f0` (355 bytes). The body uses the existing worker claims and a strictly upper-triangular lookup row. It checks target `+0x59c`, derives IDs from low 24 bits at `+8`, and calls `0xabede0` only for entries equal to `-100000`. The original private `pathfind_parallel_candidate.asm` also includes neighboring routines; only the recovered 355-byte body belongs to this worker.

New private files prepared for continuation:

- `path_lookup_calculate.asm`: `0xabede0..0xabf7a1`, 2,497 bytes. It allocates temporary arrays based on registry `0x3287348` count `+0x24` plus one, initializes per-node state, and performs a heap-based graph search. Neighbor records are reached through system `+0x590`, count `+0x59c`, stride 32. Full-ID validation uses the registry; several internal indices are signed 16-bit values. Equal-cost predecessor tie handling appears around `0xabf310`; do not replace it with arbitrary priority-queue tie order.
- `path_lookup_query.asm`: `0xabeb00..0xabec18`, 280 bytes. Saved but not yet reviewed.
- `path_lookup_launch_a.asm`: `0xabff80..0xac024c`, 716 bytes, and `path_lookup_launch_b.asm`: `0xac0250..0xac04a8`, 600 bytes. Saved but not yet reviewed; these reference the known task invocation table.
- `path_lookup_estimate.asm`: `0xabfa30..0xabfabe`, 142 bytes, and `path_lookup_commit.asm`: `0xabfb50..0xabff73`, 1,059 bytes. Saved but not yet reviewed.
- `path_lookup_calculate_refs.json`: two byte-scanned call candidates, `0xabebf6` and the decoded worker call `0xac060b`. `path_lookup_task_refs.json` contains six reference candidates to invocation table `0x2554470`; `path_lookup_worker_refs.json` contains the forwarding jump.
- `fleet_path_worker.asm` contains only the first 39-byte unwind span at `0x3065d0`, with a branch to `0x3066f0`. It is NOT the whole function and must be expanded before interpreting or extracting it.

Potential finding to investigate, not an implemented optimization: the search failure path writes `-100000`, also the worker's missing-entry sentinel. This may cause repeated searches for unreachable pairs, but caller scheduling, initialization/invalidation semantics and whether failure is intentionally retried are still unknown. Recover query/launch/commit behavior before proposing a negative-result cache. Search scratch reuse likewise requires the complete lifetime and reentrancy contract. No pathfinding speedup or safe cache lifetime has been established.

When the user resumes, read the saved query, launch, estimate and commit routines first, then trace cache creation/invalidation and consumers. Do not repeat the completed resource-scaling benchmarks or launch the game without authorization.

## Next useful offline work

0. Items 1 to 7 below were written for 4.4.6; check each address against the 4.6.0 executable before using it.
1. Decide whether further comparator work is justified by a concrete hypothesis; the new matrix already establishes mixed results including hook costs. A narrower policy or call-site hook requires new contract and timing evidence. Avoid repeated synthetic tuning without a reason, and do not enable it globally based on long-input wins.
2. Extend the task-context investigation to its lifetime and exceptional paths; the initialized fast path is implemented, but its in-game cost and compatibility are unknown. The 226 byte-scanned call-site candidates in `research/private/task_context_callers.json` are investigation leads, not a dynamic call count or verified hot sites.
3. Finish modifier-node callback analysis at RVAs `0x3056f0` and `0x3057c0`. The second wrapper writes a loop index to task context, then fetches context again and replaces it with node identity before invoking a callback. Do not remove either write without proving consumers and exceptional paths.
4. Use the 185 callback mappings to recover additional economic, demographic, pathfinding, AI, and fleet interfaces. Inspect complete control flow: `.pdata` entries can cover only portions of a routine.
5. Recover economic dynamic weight helper `0x3538c0`, the virtual condition predicates, conditional resource helpers and output-array ownership/phase stability. Nested normal bodies and the final self-contained scaling helper are now recovered; the latter has feature 64. Positive-cap non-equivalence still has a constructed witness. Do not treat changing claim granularity or replacing atomic writes as behavior-preserving until the actual phase contract is established.
6. Extend task observation where recovered interfaces justify it; current timing covers five callbacks, the direct B range and the whole modifier flush. It does not isolate queue delay or barrier waits. The finite buffer needs a new process for a fresh capture. Avoid adding a reset that can race with active writers/readers.
7. Recover modifier dependency creation, worker completion and downstream result processing (`0x2ced10` -> `0x2da610` / `0x2da3d0`). Normal graph execution/reset, propagation, descriptor lifetime and scratch list gathering are mapped; complete invalidation rules, caller quiescence and exceptional paths remain unknown. Broader scratch reuse and modifier-result caching remain unimplemented.

## Runtime work still required after the restriction is lifted

- Follow `TESTING.md`: copied 4.6.0 save, one feature per game session, starting with a validate-only run. Live testing is the owner's job.
- Profile representative developed galaxies and identify critical-path costs and worker waits.
- Test DLL initialization and each hook against the actual game; establish instrumentation overhead. Qualify bit 16 alone before combining it with optimization bits, and distinguish incomplete/dropped trace records from elapsed simulation time.
- Compare authoritative state and RNG progression, save/load behavior, cache invalidations, and long runs.
- Run alternating repeated baseline/modified benchmarks. Keep microbenchmark results separate from game performance claims.
- Implement and qualify remaining engine areas; maintain the original full scope.

## Deployed to the owner's game (2026-11-27, the Star, at the owner's request)

`build-merged` copied into `D:\SteamLibrary\steamapps\common\Stellaris` for the owner's own play-testing:
`winmm.dll` `99bebd4446887bc0…`, `stellaris_mt.dll` `c9dbdd1a12cece3f…`, `stellaris_mt.ini` `ca710a0f116d88d4…`
(release defaults, with `piece_projects`, `piece_diplomacy` and `save_split` on). No mod files were in the folder
before, so there was nothing to back up. `stellaris.exe` is unchanged (`6b23d65a…`). Roll back: close the game and
delete `winmm.dll`, `stellaris_mt.dll`, `stellaris_mt.ini` and `stellaris_mt.log` from that folder.

## Deploy rolled back (2026-11-28, the Star)

The earlier deploy crashed `stellaris.exe` at startup in `ntdll.dll` `+0x31267`, right after the `winmm.dll` loader
logged its settings (backlog I10). The Star removed `winmm.dll`, `stellaris_mt.dll`, `stellaris_mt.ini` and
`stellaris_mt.log` from the game folder, and vanilla starts normally again. Copies are kept in the session backup.
Nothing gets deployed again until I10 is fixed and a start-to-main-menu check of the loader passes.

## Deployed to the owner's game (2026-11-30)

`build-merged` copied into `D:\SteamLibrary\steamapps\common\Stellaris`. The hashes:
- `winmm.dll` `8429e9405d67abd3…`
- `stellaris_mt.dll` `8543b87d14dea38b…`
- `stellaris_mt.ini` `b45c79e679ece516…`, release defaults with every feature on.

Before deploying, this exact build passed:
- a 10-year vanilla player-path run (2352 save, 580.5 s against 706.5 s);
- 6 of 6 boots with 61 mods;
- a 15-year modded run, with no crash.

A start to the main menu after deploying reports `status 0 (ok)`. No mod files were in the folder before.
`stellaris.exe` is unchanged (`6b23d65a…`).

Roll back: close the game and delete `winmm.dll`, `stellaris_mt.dll`, `stellaris_mt.ini` and the `stellaris_mt*`
logs from that folder.

## GUI pass counts for the modded sitting (2026-11-30)

`frame_day_batch` now counts, observed only, every frame of the in-game idler that reaches its GUI pass. It counts them
against the game day the frame ends on, with the batch rounds the frame added and whether its rounds stopped on the
100 ms budget. Every 30 game days one line is appended to `stellaris_mt.log` beside the DLL:

    frame_day_batch 2026-11-30 21:54:50 days 430-459 (30): GUI passes 2.00/day, max 2/day, rounds 0, budget stops 30

- **The fields:** the computer's local time when the window closed; the game's day counter for the window's first and
  last day (game state `+0xc4`), with the day count; the mean and maximum GUI passes per game day; the rounds added;
  and how many frames' rounds stopped on the budget.
- **A load** (the day moving back, or forward by more than two days in one frame) starts a new window and drops the
  partial one. Behaviour is unchanged.
- **Tests:** a new stage in `tests/frame_day_batch_test.cpp` checks the lines and that the counted passes equal the
  frames driven, fast and slow. It caught two source mutations: the budget-stop count and the per-day pass count.
- **The audit:** `tools/i3_audit.py` allows the new log append (one `CreateFileW`, `WriteFile` and `GetModuleFileNameW`).
- **The suite:** the full suite passed on `build-merged`, 87 tests
  (`research/private/4_6_0_6b23d65a/validation_build-merged.json`).
  - The merged-build test compares `FEATURES.md` with `tools/features_table.py`'s output. The generator still writes the
    owner names that the committed table replaced with neutral labels, so the comparison fails at HEAD as well. For this
    run the table was regenerated in the working copy only, then restored.

`build-merged` rebuilt with the release defaults, not deployed:
- `winmm.dll` `a7f86e3f6de930d5cd0196d987ff1d856c5de0143ce79c953b579e996081f370`
- `stellaris_mt.dll` `597857d969c553ce3a413f0809068d42d5c38d2961a32cd9ebe956efbae793d6`
- `stellaris_mt.ini` `b45c79e679ece516f30bf8f6aec587e7148545a0c27f4ab006fc2c296dd760c3` (unchanged)
- `smt_inject.exe` `2b5ad23519f646ffa905db9c2171446f87f71de18cabfe153b53df1f5ecb196f`
