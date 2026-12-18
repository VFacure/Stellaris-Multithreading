# Stellaris 4.6.2: build record

| | |
|---|---|
| Build id / label | `4_6_2_acacab22`, Corona Borealis v4.6.2 (9281), Steam Windows 64-bit |
| Executable | SHA-256 `acacab222b23eac42b350ce6f0eb951b036cde3c6f282625dee33b2b3e710f38`, 47,419,512 bytes |
| Steam | BuildID 27144646, installed 2026-12-11; depot 281991 manifest 369177761158327641, 281992 manifest 4802867264419367976 |
| Previous build | `4_6_1_9b78ebc2` (its executable kept from its own port) |
| Method | `tools/port_new_build.py` (the map, the translated manifest, the diffs) and `review.json` (the decisions) |
| Game launched | No |

[manifest.json](manifest.json) is the reviewed manifest. The C++ adapter is generated from it by
`tools/generate_build_adapters.py`. [port_report.md](port_report.md) lists every section and feature as the porter found
them. Every changed routine's instruction diff is in `research/private/4_6_2_acacab22/routine_diffs.md` (private: it is
the game's code). [review.json](review.json) holds the decisions below, which the porter applies on top of each draft.

## 1. The map

- `tools/build_map.py` pairs 132,361 of 4.6.1's 142,343 unwind ranges with 4.6.2's 142,477 (93.0%) by masked
  instruction shape.
- The paired code's 208,902 reference targets map the rest. 63 targets had conflicting evidence and weren't translated.
- Nothing maps on a guess: an address without unanimous evidence is reported, not translated. Every value the draft
  could not translate was re-derived by its feature's tool (section 3).

## 2. What 4.6.2 changed, among the routines the extension uses

160 of the manifest's routines changed. Each stretch is in the private `routine_diffs.md`, classified as a source line
number, an operand, or code. Most of them come from a handful of layout changes.

| Change | Where it shows | Effect on the extension |
|---|---|---|
| The country grew 0x40 bytes at about 0x28f0 (size 0x3c48 to 0x3c88); every field from there moved +0x40 | Every routine that reads those country fields | Each value the DLL reads re-derived: the watch's country size and projects candidate (0x2930), human players 0x361c, at war 0x307c, the opportunist's wars 0x3070, war count 0x307c and personality 0x38c8, the country type 0x2f28 (pulse spread, path cache flags object), the daily argument 0x3b48, used naval capacity 0x3428. |
| The country AI's fields from 0x478 moved +0x20 (AI flags 0x560 to 0x580) | The AI constructor, the country update, the AI fixes | The country AI's vtable re-derived from its constructor; the AI fixes' discovery proves every run. |
| The game objects' vtable lost two slots: every virtual call at slot 0x1c0 or above moved -0x10 | About 40 routines (for example 0x318 to 0x308, 0x350 to 0x340) | The DLL calls only lower slots. Tools that pin a reviewed instruction shape gained a second reviewed shape for 4.6.2 (tech scan, component weights, mega scores, the day's ship loop, the resource table memo); colony batch's first site routine has a new hash. |
| One engine type id inserted low in the range: ids from about 0x2a39 up moved +1 | The colonize order (0x2d15), declare war (0x2d7f), several site routines | `ai_mid_fixes.py` accepts the colonize order on both builds; the declare-war factory re-derives. |
| One script token inserted before the `buildable_*` tokens | The save load key handler, the event routine, the fleet capacity reads | The write tools re-derive their sections. |
| The game state grew 0x40 between 0x1e00 and 0x2c90 | The gamestate writer's date section | The save split replays `lea rcx, [rbx+0x2cd0]` from the manifest. The memory-file routines are unchanged, so the 0xa0 file clone holds. |
| Code: the planet resources routine keeps the viewing country in r15 (r14 before) | `planet_icon_resources.resources` | **A DLL change.** The adapter now carries the register (`viewer_register`: 14 on 4.6.0 and 4.6.1, 15 on 4.6.2), and `src/planet_icon_resources.cpp` reads it from there. The tool proves no instruction writes that register between the load and the resume. |
| Code: the texture load hands its read to a helper | `asset_read_ahead.texture_load` | None: the same open, read and close routines. `asset_read_ahead.py` proves both forms. |
| Code: the event routine now ends in switch tables | `script_watch.event_run` | None: `script_watch.py` decodes the tables and checks each entry lands in the code. |
| Code: the ship daily update reorders its flag-byte bookkeeping | The ship update, fleet trace kernel 102 (746 to 646 bytes) | None: `ship_daily` and `fleet_hibernate` re-derive every fact; the trace observes entries only. |
| Code: the engine's task spawn no longer raises its worker count to at least 4 (the core query less one, `lea ebx,[rax-1]`) | `engine_task_threads.spawn` | No code change: the feature grows the group to the threads less one from whatever the engine starts. On machines of four threads or fewer the engine now starts fewer workers than that, so the feature grows the group there too (2 cores and 4 threads: to 3, as 4.6.1's engine had it). Its check re-derives spawn, pool and resize. |
| Code: a site routine of the threat cache now sits right before the next routine | `ai_threat_day_cache` site 0xd24000 | None: `kernel_size` cuts a run at its first indexed table when a branch lands inside an instruction, giving 2448 bytes as on 4.6.1. |
| Code, smaller: a log-text choice in the modifier link pass, a global test in the idler's frame, registers in the build plan's create routine, the path cache load fixup's tables | Those routines | None: entry hooks, or hash-checked only. |

## 3. Per feature

- **25 features: unique matches.** Every address they use translated with unanimous evidence, and every routine they
  hook or read is the same code.
- **63 features depend on a changed routine or a value under review**, so the draft disabled them. Each was reviewed.
  Its reason is the note on its state in `manifest.json`, recorded in `review.json`.
- **All 88 features are on for 4.6.2**, as on 4.6.1. The stable set is 4.6.1's 82 features, unchanged.

**The tools.** Every feature tool re-derives its facts on 4.6.2, in its check, discovery or fixture mode: 65 checks
and 64 fixtures pass. The 32 discovery reports agree with the manifest on all 16,449 facts they compare. `review.json`
sets 13 values by hand (each with its evidence), takes 18 from a tool's discovery report and runs 14 tools' write
modes.

Tools generalized during this port, each still passing on 4.6.0 and 4.6.1:
- `planet_icon_resources.py` knows both register forms of the resources routine.
- `resource_table_memo.py`, `tech_scan.py`, `component_weights.py`, `mega_scores.py` and `daily_ship_prefetch.py`
  accept 4.6.2's reviewed shapes beside the old ones.
- `engine_task_threads.py` handles the inlined normal-group resize.
- `script_watch.py` decodes a routine that ends in switch tables.
- `ai_mid_fixes.py` and `pulse_spread.py` accept both builds' order id and daily argument offset.
- `asset_read_ahead.py` follows the read into its helper.
- `fleet_kernels.py`'s `kernel_size` also cuts a run whose table bytes happen to decode.

## 4. Validation

One `build-merged` build, `stellaris_mt.dll` SHA-256
`c228b989cd8dd1cd4e6011f8b98e31ed7cce4be77b409fe2734c10fe4626809c`, its stable loader (`winmm_stable.dll`, shipped as
`winmm.dll`) `070b32bc4b7a02c10034e06bf410c215b396b4b7a3d5fd1bb17bf3f7db42a9c0`. The same build on each supported
build, 2026-12-18:

| Build | Suite | Record |
|---|---|---|
| `4_6_2_acacab22` | 136 of 136 passed | `research/private/4_6_2_acacab22/validation_build-merged.json` |
| `4_6_1_9b78ebc2` | 136 of 136 passed | `research/private/4_6_1_9b78ebc2/validation_build-merged.json` |
| `4_6_0_6b23d65a` | 136 of 136 passed | `research/private/4_6_0_6b23d65a/validation_build-merged.json` |

Self-location: 83 of 83 rows of 4.6.2's plan resolve, and the suite's self-location test finds every row on the real
executable with no address differing from the manifest.

**How the tests run per build.** The fixture tests name engine addresses as 4.6.0 has them.
`tests/ported_addresses.json` and its header, written by the porter, give each one's place in 4.6.2, and the fixture
harness applies them for the build `test.ps1` names. The planet icon test finds the routine's direct visibility call
where 4.6.2 has it.

**The tests' stand-in objects.** The first 4.6.2 run of the suite failed in 17 fixture tests, all for the same reason:
the stand-in objects they build were laid out as 4.6.0 and 4.6.1 have them. No DLL code was involved: the DLL reads
every layout it uses from the adapter. The changes:
- `tests/engine_layout.hpp` (new) gives each test the build's layout, read from `SMT_TEST_BUILD` like `P()`. It holds
  four moves, each seen in the routine diffs: country fields +0x40 from 0x28f0, country AI fields +0x20 from 0x478 to
  0x560, game object virtual slots -0x10 from 0x1d0, and type ids +1 from 0x2a39. Each value a test now takes from it
  was checked against the routine that reads it. The tests: AI cadence (the country's relation table and store),
  AI mid fixes (the colonize order), threat cache, the modifier cascade gate and coalesce (the country's modifier
  node), megastructure affordability, ship daily (country rules, and the alive check's slot), colony batch (the
  carrier's tail and invalidate slots), daily ship prefetch (the part's slot), component weights, and the AI weight,
  rule and scripted trigger caches.
- Stand-ins enlarged where 4.6.2 reads past the old end: the build plan's strategy (to 0x200; the walk's flag is at
  +0x120 now) and the AI update caches' country (to 0x3700; human players at +0x361c).
- Harness variants for 4.6.2's routine hashes, where a test binds its patch points to them: the modifier scratch
  getter (the same code, references moved) and the fleet grain probe (the same code, moved).
- Engine task threads: the test reads the engine's default count from the spawn's own bytes (section 2). On 4.6.2 its
  table of 17 machines gives 8 grown and 9 kept, as the engine's rule now says.
- The adapter test checks that the stable start goes on for 4.6.2 too.
- `tools/port_new_build.py` also writes `phase_map.bin`, which the phase map and phase clock tests read; it was missing
  from a fresh build's fixtures.

**Not tested:** the game itself. The in-game smoke test is the next step: a save, a month at the fastest speed, a save
and a load. `stellaris_mt.log` should show `status 0 (ok)`.
