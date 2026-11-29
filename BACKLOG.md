# Backlog: the optimization plan

## The product (owner's vision, 2026-11-25)

A player installs Stellaris, then drops **three files** from the owner's release zip beside `stellaris.exe`: the
`winmm.dll` loader, `stellaris_mt.dll` and `stellaris_mt.ini`. There is no installer executable (owner, 2026-11-26):
uninstalling means deleting the three files. The release notes tell players to add a Windows Defender exclusion,
because a DLL loaded into the game will be flagged. Nothing else is changed, and from then on the player plays single-player Stellaris, modded as much as they like, with the
speed-ups active. The speed-ups live **in the engine**. Mods that change events, `common/`, ethics or anything else
in script must keep working untouched, so the project ships no script, event, `common/`, defines or localisation
files, and no Stellaris mod folder. Anything already built that contradicts this gets rebuilt to spec (task V1 and
the re-specced C2).

**Versioning.** Releases start at **0.01**, and each build handed to the owner for a live test bumps it by 0.01.
**1.0** is reserved for the official public release. The current version is in `VERSION`, and `CHANGELOG.md` keeps
one entry per version. Git tags are `v0.01`, `v0.02` and so on. Only the Star commits, tags and pushes, to the
private `VFacure/Stellaris-Multithreading` repository.

**Models.** Workers run on Opus medium. For a particularly hard task, such as deep engine decoding or the parallel splits, the Star may launch the worker on Opus high or Fable medium at its own judgement (owner, 2026-11-25; this project only). The Status column names the model when it isn't Opus medium.

**Assignment record.** This file is the single record of who does what. The Star keeps every row's Status and
worker current whenever a task starts or finishes. Workers read it and never edit it.

**Testing policy (owner, 2026-11-25).** The owner does not live-test each step. When the whole plan is done, the owner runs one profile of vanilla and one of the modded game, and compares them. Until then, the gate for every task is the project's standalone tests: fixtures, differential or behavioural tests, and caught mutations. **Any change that breaks nothing is kept, however small the gain; even 1% is worth taking.** Less accurate AI economics and the loss of multiplayer are not costs. **The owned-process injection test runs again.** On 2026-11-26 the Star added a Windows Defender exclusion for this project folder only, with the owner's authorization, so the test DLL is no longer quarantined. In-game tests get per-file exclusions for our files in the game folder, removed again afterwards.

**Autonomy (owner, 2026-11-26).** The owner gave the Star full autonomy to complete the project. The Star, not the workers, may boot Stellaris for tests, including the A3 diagnostic session, through computer use. Before any test it backs up the game executable and every file that might be replaced or written beside it, and it restores them afterwards. The release ships **all** our solutions at once, enabled by default: parallelisation, the maths changes, every cache and cadence. Workers may add files to the release if they need to.

**One test sitting (owner, 2026-11-26).** The owner needs their PC, so every remaining in-game test happens in **one sitting** at the end. That covers the remaining A3 diagnostic runs, the load checks of the merged build, and the vanilla-vs-modded profile. The Star prepares a single script and a one-page checklist, so the owner only loads a save and presses keys when told. Nobody asks the owner for extra in-game runs in between. Workers design for this: diagnostics must accept every candidate in one run, and anything that needs the game waits for the sitting.

**Overnight test window (owner, 2026-11-27 01:50 until 10:20 local).** Once everything is final, the Star has full control of the machine and runs the sitting itself: boot the game, run the kit (C, then the Star's go, then B and A), read the results, turn on clean switches, test more, send fixes back to the workers, retest, and repeat as often as useful. Then deploy. A hard stop at 10:12 restores and verifies the game files and writes the owner a morning report.

**Full autonomy to the done state (owner, 2026-11-29).** The Star needs no authorization for anything that gets SMT to done (I12's definition), including disabling mods for the modded test. Nothing waits for the owner, and the owner expects to find the work either in progress or done.

**Test length (owner, 2026-11-29).** Test runs are 10 game years (`-ProfileDays 3650`). 50-year runs are only for the final milestone in I12: the full modded run with no crash (owner, 2026-11-29: 2260 to 2275, 15 years). If it crashes, fix the cause and run it again. Mid-progress debugging stays light. No long runs to measure what one feature saves: every feature ships anyway.

**All features, no partial builds (owner, 2026-11-29, definitive).** No version ships with any feature switched off, the mimalloc allocator included. The Star loops on the whole machine: run the full build on the 2352 save until it crashes, have a worker fix the cause, rebuild, and test again, until every feature runs crash-free at the full speed-up. Feature-off runs are diagnosis only.

## Owner's decisions, 2026-11-25
- **Single-player only.** The mod refuses multiplayer. Cross-machine determinism and desync are not constraints.
  Within one game, results must still be correct: no races, no corruption, no crashes.
- **Every idea below is adopted.** Each row is one task. The Star assigns tasks to Caspar, Balthazar and Melchior
  (Opus) and fires the next unblocked task the moment a worker finishes, non-stop, until the list is done.
- **The AI runs on weekly updates.** Every AI empire updates weekly as a rule; monthly is fine where it fits.
  Only the player's own empire needs day-by-day precision. Owner: "The player doesn't care about if the
  calculations for the AI are correct down to a cent". What the player wants is a challenging AI, not exact AI
  arithmetic.
- **Engine only; never touch mod-editable files.** Never add or change game script files: nothing in `events/`,
  `common/` (`defines` included), `localisation/`, or any other `.txt` or `.yml` that mods can edit. Changes that
  would naturally be a define, such as update intervals, are applied by the DLL in memory after the game has loaded
  its defines, so a mod's own defines still load normally. Task I3 at the end checks that the shipped product
  touches no script file.
- **No agent launches Stellaris or injects into it.** The owner live-tests. Each worker builds into its own folder,
  `build-<role>\`, and never into `build\` (the owner's test build) or `build-m51\`.

How a task is done: recover the routines on the installed 4.6.0 (`6b23d65a…`) into the build manifest, implement
behind its own feature bit, then write fixtures, differential or behavioural tests, and deliberate mutations that are
caught. Record the result in `SESSION_STATE.md` and in the task's research note. A research task is done when its note
in `research/` ranks the fixes by expected gain and risk.

Feature bits: Caspar 128–1024 and 2^19–2^22; Balthazar 2048–16384 and 2^23–2^26; Melchior 32768–262144 and 2^27–2^30.
Once I5 widens the mask to 64 bits, the ranges continue as Caspar 2^32–2^39, Balthazar 2^40–2^47, Melchior 2^48–2^55.

Status legend: **running** / **queued** / **blocked by X** / **done** / **owner** (waits for the owner).

## Line A: parallelising the engine (Caspar)

| ID | Task | Depends on | Status |
|---|---|---|---|
| A1 | Multiplayer refusal (DLL/injector), and the single-player decision recorded in `DECISIONS.md` and `Project Conception.md` | none | done (C-91, Caspar: DLL refuses multiplayer, status 8; injector exit 9) |
| A2 | Map the largest serial stretches of the daily and monthly tick; ranked list in `research/` | none | done (C-91, Caspar: `research/Serial Targets.md`, 9 stretches) |
| A3 | **Diagnostic first (owner agreed 2026-11-26):** Caspar builds the diagnostic DLL (C-98), the Star runs it in game with backups, and the logged cross-empire writes decide which pieces go parallel. Parallelise the top one or two serial stretches from A2 | A2 | done: run 1, by the owner in game on 2026-11-26 (2245 save, 1,792 watched calls). The research subtree touches no other country; its only out-of-country writes are the main RNG (`random_state`/`random_last` from `0x1c2df80`), which the per-country streams cover. Runs 2 (`research,reads`) and 3 (`projects,diplomacy,detection`) are still to do |
| A4 | One AI empire per thread for daily and monthly country work | A2 | queued |
| A5 | Work ahead: compute the next day's independent work while today finishes | A3 | done, nothing buildable (B-31, Balthazar: every day-N+1 candidate either runs beside the serial tail without a snapshot or reads inputs that wars and the country update rewrite; `research/Work Ahead.md`). The one gain it found, paths kept across days, runs in B-32 |
| A7 | **Evidence-based parallelism (owner, 2026-11-26: options 1 and 2).** (2) Widen the write watch so it also sees writes into general heap memory (message lists, shared containers, allocator lists) made during a candidate run, not just country objects and the named globals, so the combined A3 run in the owner's sitting covers everything. (1) Every country-update piece the combined run shows clean (no cross-empire or shared writes apart from the RNG, which streams cover) runs in parallel on that evidence, behind its own feature the owner can switch off, with streams and deferred posts bound. Option 3 (private per-thread copies of each empire) is the owner's **nuclear option**, only if the sitting's results disappoint | A3 combined run for (1) | in-game evidence: projects and diplomacy clean (narrow re-verify, 2026-11-27), two game years stable with both on; made default-on in C-105. Research and detection stay off (they touch shared state); option 3 is the owner's call |
| A8 | **Main-thread offload sweep (owner, 2026-11-26): "offload from the main CPU as many processes as possible."** Map everything that runs on the main thread during play: the daily and monthly tick, but also GUI preparation, map and outliner data, tooltips, path requests, AI evaluations, save serialization and message handling. For each, decide whether it truly needs the main thread. Every piece that doesn't (read-only, self-contained, or answerable from a snapshot) moves to the worker threads, behind its own feature, with the safety net or the A3 evidence as the guard. Rank by main-thread time saved | A2 map | done (M-64 and M-65, Melchior: AI already on workers, save_split second word bit 46, on by default since M-68 with 62 sections parallel; B-33, Balthazar: GUI mapped, route_line_throttle second word bit 23; the sector list waits for the sitting's capture) |
| A6 | Parallelise the next targets from A2's list, one task per target | A3 | partly done (C-99, Caspar: the runtime safety net, plus research_split (second word bit 2) running the research-speed getter ahead on workers for AI empires; the rest of 0x8f8480 writes its own country and stays serial; projects, diplomacy and detection wait for the combined A3 run). Next targets run in C-100 after I2 |

## Line B: fleets and pathfinding (Balthazar)

| ID | Task | Depends on | Status |
|---|---|---|---|
| B1 | Fleet research: everything that scales with ship or fleet count, incl. logistics upkeep, the galaxy-changed flag, idle stationary fleets; `research/Fleet Performance.md` | none | done (B-23, Balthazar: `research/Fleet Performance.md`, 14 kernels mapped, defines map) |
| B2 | Implement the top fleet fixes from B1 | B1 | partly done (B-24, Balthazar: 4096 fleet_parallel_grain, 8192 combat_no_copy, 16384 render_cap, code-patch framework); the rest runs in B-25 |
| B3 | Implement the remaining fleet fixes from B1, one task per fix | B2 | done (B-25..B-27, Balthazar: GUI caches 2^23–2^26 and 2^40, ship_exp_idle 2^41, ai_ship_regen_weekly 2^42; rows 5/6/8 settled with evidence; row 7's logistics cache moves to B-28) |
| B4 | Pathfinding table: incremental rebuild, or coalesce rebuilds to once per day | B1 | done (B-25: the direct rebuilds are galaxy generation and one player command, so there is no gain in play) |
| B5 | Pathfinding off the main thread: a fleet waits a tick for its path | B4 | done (B-29 path_day_cache 2^44; B-32 path_keep_days, second word bit 22: AI fleet paths kept across days until something the search reads changes) |

## Line C: less work, done less often (Melchior)

| ID | Task | Depends on | Status |
|---|---|---|---|
| C1 | End-of-project profiling kit: one guide and script for the owner's single vanilla-vs-modded comparison on the same late-game save (same seed, same days, same speed), plus the capture analysis that turns feature 16 and `smt_sample.exe` data into a hotspot list | none | done (M-52, Melchior) |
| C2 | Engine-side defines: find the 4.6 defines that set update intervals and recalculation frequency, and have the DLL set better values in memory after load (no companion mod, no files); `research/Defines Quick Wins.md` lists each with its effect and risk | none | done (M-52, Melchior: feature 32768 define_tuning) |
| C3 | Weekly AI: every AI empire's planet economy, job reshuffles and country updates settle weekly (monthly where it fits) on cached values; the player stays daily | none | done (M-53/M-54, Melchior: 65536 weekly_ai with daily planning at war, 131072 weekly_jobs; country economy is already monthly; planet daily left to C7) |
| C4 | Coalesce modifier recalculation: a planet or empire marked dirty many times in one day recalculates once | none | done (M-57, Melchior: 2^51 modifier_coalesce on Caspar's 2^22 gate, rebuilds −28%) |
| C5 | Spread AI thinking: each AI empire evaluates on its own day | none | done (M-53: AI empires plan on their own weekday, country index mod 7) |
| C6 | Even coarser updates for empires the player has not met (monthly, scaled results), on top of C3's weekly AI | C3 | done (M-58, Melchior: 2^55 ai_unmet_monthly) |
| C7 | Scripted events and triggers, engine side only (no event or script files edited): spread the periodic pulses across days and cache repeated trigger results within a day | none | done (M-60/M-61, Melchior: Feature2 43 pulse_spread, Feature2 45 scripted_trigger_cache) |
| C8 | Cheaper approximate maths where exactness doesn't matter (AI scoring, threat, fleet power estimates) | none | done (M-60, Melchior: Feature2 44 ai_threat_day_cache) |
| C9 | UI and rendering: throttle outliner, planet-view and tooltip refresh, and skip preparing off-screen systems (ghosting is acceptable) | none | done (B-29/B-30, Balthazar: cursor_eta_throttle 2^45, galaxy_offscreen_skip; the planet view and rows already self-throttle under render_cap; the outliner was settled at −0.1% upstream) |
| C10 | Autosave off the main thread | none | done as far as evidence allows (save_fast_writer 2^19 and save_fast_format 2^21; the engine already zips and writes saves on its job system, and moving gamestate serialization off-thread needs a full state snapshot, see `research/Event Pulses and AI Maths.md`) |
| C11 | Memory: reuse hot short-lived allocations through pools | none | done (alloc_cache 2^32 and mimalloc_heap 2^48; B-30 found no further pool worth building, see `research/Memory Pools.md`) |

## Line P: adopting prior art (owner, 2026-11-25)

Two open-source (MIT) projects already speed up Stellaris at engine level. The owner adopts their solutions. We do
not copy their files blindly. For each one: read how they did it, re-implement it the way this project works
(recovered on 4.6.0 into the manifest, its own feature bit, our tests), and credit them in `CREDITS.md`. Where code is
ported closely, keep their MIT copyright notice in `CREDITS.md`. Skip anything that ships script or mod files, or
that duplicates a task above; in that case fold their idea into that task instead.

**Adopt by default, stack, never copy (owner, 2026-11-25).**
- **Adopt everything that works.** Every prior-art solution is adopted, even one that gives a 1% gain. It is
  rejected only when it is shown to make the game slower or to break something (a crash, corruption, or a wrong
  result the player would notice). "It's not the best way" or "we'd do it differently" is not grounds to reject:
  implement both and stack them.
- **Our research is still independent and exhaustive.** Prior art adds to it and never replaces it.
- **Stack every layer per hotspot:** less work, less often, in parallel, cheaper, cached. Owner: "there are
  obviously dozens of solutions to the same problem, and they can all be stacked on top of each other."
- **Re-implement in our framework.** Recover on 4.6.0, give it its own feature bit, test it, and credit it. A raw
  transplanted patch fails review; the idea is adopted, our implementation ships.

| ID | Task | Depends on | Status |
|---|---|---|---|
| P1 | **stellaris-perf** ([Yidhar](https://github.com/Yidhar/stellaris-perf), 4.5.x, launcher plugin). Survey every optimization (fleet parallel grain, alloc cache, combat no-copy, flag SIMD and expiry skip, colony monthly batch, pop-jobs single pass, faction batch, modifier cascade gate, AI weight cache, fast save writer, render cap, GUI caches, and the off-by-default ones) into `research/Prior Art - stellaris-perf.md`. Map each to our task or a new port task, with their measured numbers. | none | done (B-24, Balthazar: `research/Prior Art - stellaris-perf.md`) |
| P2 | Port the stellaris-perf solutions from P1, one task per solution or group, highest measured gain first | P1 | done for the non-fleet ports (C-95..C-97, Caspar: 2^19–2^22, 2^32–2^39; pop_faction_batch does not apply to 4.6.0) and the fleet/GUI ports (B-24..B-26, Balthazar), except the outliner |
| P3 | **stellaris-engine-fixes** ([Anodarai](https://github.com/Anodarai/stellaris-engine-fixes), 4.5.2–4.5.4, `winmm.dll` proxy). Survey every fix (file-lookup and script-loading speed-ups, frame skipping at max speed, combat bookkeeping, fleet automation, AI megastructure placement, AI income target, mimalloc, and the optional numeric fixes) into `research/Prior Art - stellaris-engine-fixes.md`. Map each to our tasks. Its `winmm.dll` proxy is the reference for the installer's loader (I4). | none | done (M-55, Melchior: `research/Prior Art - stellaris-engine-fixes.md`) |
| P4 | Port the stellaris-engine-fixes solutions from P3, one task per solution or group | P3 | done except the four load-time ports, which wait for the loader (M-55..M-59, Melchior: build-plan pair 2^62/2^63, numeric fixes, plus the earlier ports) |

## Integration (Star)

| ID | Task | Depends on | Status |
|---|---|---|---|
| I1 | Swap `build-m51\` in as `build\` (details below); no live test gates it any more | none | done in effect: superseded by I2's merged build (`build-merged\`); `build\` stays as the owner's old test build until release packaging |
| I2 | Merge every finished line into one build and one validation report, and keep it merged as tasks land; the owner tests only the final build | finished tasks | done (C-100, Caspar: `build-merged\` with 58 release-default features from release_features(); validation_build-merged.json passed 67/67 groups incl. injection; FEATURES.md; no hook clashes found) |
| I3 | Final audit: confirm the shipped product touches no script file (`.txt`, `.yml`, defines, mod folders); anything found moves into the DLL | all other tasks | done (M-63, Melchior: `research/I3 Audit.md`, the product touches no script file, 11/11 mutations; `RELEASE_README.md` drafted) |
| I5 | Widen the feature mask from 32 to 64 bits (StartConfig, injector, adapters, tests), since the plan needs more features than 32 bits hold | none | done (C-95, Caspar: 64-bit mask) |
| I6 | More than 64 features: a second mask word (or named features from the INI), since the 64 bits are nearly used | none | done (C-98, Caspar: second 64-bit mask word) |
| I7 | **The one-sitting test kit:** one script and a one-page checklist for the owner's single sitting. It covers the combined A3 diagnostic run (all four candidates), load checks of the merged build with every feature on, and the vanilla-vs-modded profile on the same save, with backups, Defender per-file exclusions and hash checks around each step | none | done (M-61, Melchior: `OWNER_SITTING.md` and `tools/owner_sitting.ps1`; dry-run tested) |
| I8 | **Robustness before the sitting:** every hook and cache under the game's whole lifecycle (start, load another save, return to the menu, new game, exit, multiplayer latch), and every cache keyed by pointers or ids invalidated on load and new game, so the sitting can't crash or serve stale data | none | done (B-34, Balthazar: no crash path found, `research/Lifecycle Robustness.md`; M-66, Melchior: seven caches now reset on load and new game through one game-epoch hook, `research/Cache Invalidation.md`; suites 75/75 and 77/77) |
| I10 | **Top priority: the `winmm.dll` loader crashes the game at startup** (found by the Star, 2026-11-28). With the M-68 deploy (`winmm.dll` `99bebd44…`, `stellaris_mt.dll` `c9dbdd1a…`, `stellaris_mt.ini` `ca710a0f…`) beside `stellaris.exe` (`6b23d65a…`), every start crashes in `ntdll.dll` at offset `0x31267` (C0000005) right after `stellaris_mt.log` writes its settings line, twice, both logged by Windows Error Reporting (the launcher's Play button had failed the same way twice earlier that day). The same DLL injected with `smt_inject` runs normally. The deploy has been rolled back. Fix the loader path and add a start-to-main-menu check of the loader itself to the kit, so a release can't ship untested. Evidence: `research/Sitting 2026-11-28.md`. | none | fixed (C-106, Caspar, 2026-11-29: the loader now starts at WinMain, after the C runtime; research/I10 Loader Start.md); Star's live boot test pending |
| I11 | **Top priority: an in-game crash with the release defaults that does not repeat** (2026-11-28). Step B of the 50-year sitting crashed at about 2361.10, after 3,553 modded days: access violation in game code at `0x7FF67B728C28`, on one of the game's own job threads. The return address in our DLL is `smt::country_ai_update_entry` (`src/ai_weight_cache.cpp:118`, the call to the original country AI update), so a country AI update was running when it crashed, through our hook. A rerun from a save made with the mod at 2360.01 passed 2361.10 and reached 2362.07 without a crash, so this is probably a race. Find it from the minidump (`research/private/4_6_0_6b23d65a/owner_sitting_2026-11-28_1942/crash_step_B/`), bisect the features touching country AI updates and job threads, and fix it. | none | fixed (B-36, Balthazar, 2026-11-29: colony_monthly_batch replayed freed pop group nodes; it no longer defers them; research/I11 Crash.md); the Star's 50-year run confirms it |
| I12 | **The heavily modded test (owner, 2026-11-29); it starts only after the vanilla build is stable** (all features on, crash-free in 10-year test runs from 2352, speed-up confirmed). Use the owner's *other* Paradox Launcher playlist: every subscribed mod, not the VF's Buildings-only one.<br>1. Boot vanilla Stellaris (no multithreading) with the whole playlist. Only if it crashes, read the crash logs and disable the strictly necessary mods, then tell the owner which ones and why. Run with as many mods as possible.<br>2. Start a new game in observe mode and age it in vanilla to **2260** (owner, 2026-11-29: the 61-mod game ages too slowly for 2300). Save.<br>3. Run **2260 to 2275** (owner, 2026-11-29, shortened from 2290) in vanilla, then the same span with multithreading (all features). Compare the speed, crashes, and the AI economy (the census, with a second vanilla run for noise).<br>4. Any multithreading crash under mods gets fixed the same way, by looping until it is gone: mods can push the engine in ways vanilla doesn't.<br>**The project is done only when multithreading, with every feature on, is crash-free and faster in both vanilla and this heavily modded game.** | stable vanilla build (I10, I11, C-107) | started 2026-11-29 05:20 by the Star. The 61-mod boot crashed in 3 of 5 MT boots while loading (C-108, Caspar). Found and locked: the engine builds shared scripted trigger instances on several threads with no lock (`mimalloc_heap` now serves them under one lock). Not found: the writer of a 32-bit value (about 0x1e87a) over the low half of a trigger node's list pointer, seen in all three crashes. Boots of C-108's lock: 4 of 5 crashed (Star, 11:52). B-38 (Balthazar): in all seven crashes the field written sits at page offset `0xa80`, whatever object is there, so the writer holds a stale pointer into a page-aligned block (mimalloc's 4 KiB and medium classes). Not named yet. The Star's 4 guarded boots (2 crashed) logged nothing: B-39 (Balthazar) found the guard ran out of its 3 GiB budget mid-load and went blind, and in all 7 crashes the field written sits at an address ≡ 0x80 mod 0x200 (two guarded crashes at page offsets 0x680, 0x480), which points to a writer block of 225–3,584 bytes the guard never covered. Rebuilt: pages for ≥3,585 B with an 8 GiB budget, a zeroing quarantine for every smaller block that reports stale writes with offset, value, class and free site, declines logged; the crash dump keeps the game's data again. The Star's 3 guarded boots (all crashed) logged 12 and 13 stale writes at +0x280 of freed 2,048-byte blocks. B-40 (Balthazar, `research/B-40 Stale Stamp.md`): the dumps show one value stamped at +0x280 of consecutive 2,048-byte slots of a page mimalloc had since given to 896-byte objects. The engine stamps objects of 1,793 to 2,048 bytes long after their free (more than 4 Mi frees later), and the script-text buffers the guard named were later tenants. The Win32 heap recycles the same way in a model (19 of 20), so vanilla is lucky, not safe. Fixed: `mimalloc_heap` always gives that class pages of its own, never reused, and logs the stamp's instruction (`stale_stamp_test`: the crash on plain mimalloc, none with the shield; 5 of 5 mutations caught). The instruction is not named yet. Next: the Star boots the 61 mods 6 times on `build-merged` with `freed_block_guard = off`, sends `stellaris_mt_guard.log` (its `after_free` trips name the writer), and runs the 10-year step P for the shield's cost. |
| I13 | **The player-path crash in `mi_malloc`** (found by the Star, 2026-11-29). Step P with `build-merged` (C-106 + B-36) from 2352.02.08 ran 1,539 days and died in `stellaris_mt.dll` `+0x3875f` (C0000005), inside mimalloc's inlined fast path: a small page's free list held an unmapped link, so a freed block's first word had been overwritten (a write into freed memory, an overflow from the block before, or a double free). WER and the game's reporter kept nothing. | I10, I11 | contained (C-107: checked free lists; B-37: the audit is clear and reports name the free site). The full build ran four clean 10-year step P runs (2026-11-29: 563, 620, 571 and 545 s against vanilla 706.5 s, so 1.14x to 1.30x) with no corruption report. The writer is unnamed; the detector stays on through I12, and any report goes straight to a worker. |
| I14 | **The sitting kit's stalled-day check races the stand-in** (found by Balthazar, B-39, 2026-11-29). In `tests/test_owner_sitting.py` `stalled_day`, the stand-in stops its date after 8 days (`SMT_FAKE_STALL_AFTER=8`, 25 ms a day). The kit spends 2 on the warm-up and 1 on the first window, so it has about 5 days (125 ms) of PowerShell time between windows before the stall lands ahead of the timed window, which then reads `never unpaused` and fails. It failed 1 of 2 on `build-merged` (B-38) and 1 of 2 on `build-balthazar` when run right after the trace test, as the suite does, and the suite stops at its first failure. Step C runs with mask `0,1`, so the DLL's heap features play no part. Make the stall count from the timed window (for example from the last unpause), not from the start. | none | open; for the Star to assign (the kit is Melchior's, I7) |
| I9 | **Pre-sitting integration:** once B-34 and M-66 land, rebuild `build-merged\`, record the full suite, dry-run the kit against it, and add `tools/star_go.py`, which turns step C's analyser verdicts into `star_go.json` (the clean pieces and save sections), so the Star's go takes minutes | B-34, M-66 | running (C-103, Caspar) |
| I4 | **Delivery: the release zip** (no installer exe, owner 2026-11-26). Finish the `winmm.dll` loader and the INI; a packaging script builds a stripped release `stellaris_mt.dll`, writes `SHA256SUMS` and the zip with player instructions (Defender exclusion, uninstall = delete). Earlier spec: It checks the exact Stellaris build, installs a loader so the DLL loads by itself when the game starts (no manual injection, no paused game), refuses multiplayer, and offers a clean uninstall and rollback. It changes nothing outside what it installs. Replaces today's manual `smt_inject.exe` step. | A1 | owner: parked. The installer waits until the owner considers the engine work stable (owner, 2026-11-26). Any loader work already started is kept, unfinished and unshipped. M-69 (Melchior): `tools/package_release.ps1` builds `release\` (the three files, `SHA256SUMS`, the readme) from a build with a passing suite record; it copies the tested DLL unstripped, so the shipped bytes are the tested ones, and neither zips nor publishes. The sitting kit's step P tests those files as a player runs them |
| V1 | **Review features 1–64** (Astra's work): check each against the vision and against how often the engine really calls it, improve whatever can be made faster or broader (for example cover more call sites or more routines of the same kind), keep what is already right, and rebuild anything that contradicts the vision | none | done (C-98, Caspar: `research/Features 1-64 Review.md`; string_equal improved 11–41%, byte_compare rewrite measured slower and dropped, the rest kept with reasons) |

### I1 details (from M-51)

`build-m51\` carries all seven 4.6.0 features. Features 16 and 32 were added and pass standalone; the report is
`research\private\4_6_0_6b23d65a\validation_build-m51.json`. `build\` holds the binaries the owner is live-testing for
features 1, 2, 4, 8 and 64, so it was not touched. Once that test ends and no Stellaris process is running:

1. Back up `build\` as the one rollback, then make `build-m51\` the new `build\`.
2. Rename the report to `validation.json`, keeping the old one with the rollback.
3. Rewrite TESTING.md's "Features 16 and 32" section and the README's 4.6.0 row so they no longer mention `build-m51\`.

Done when `build\stellaris_mt.dll` hashes to the DLL named in `validation.json`, and the docs name one build folder.
