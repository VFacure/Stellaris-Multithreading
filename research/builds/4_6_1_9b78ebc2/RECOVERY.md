# Stellaris 4.6.1: build record

| | |
|---|---|
| Build id / label | `4_6_1_9b78ebc2`, Corona Borealis v4.6.1 (419c), Steam Windows 64-bit |
| Executable | SHA-256 `9b78ebc26d2a11e08a9d19bd158cae23e3b01797eb96505c775311f375948c8f`, 47,366,776 bytes |
| Steam | BuildID 26940520, installed 2026-12-01; depot 281991 manifest 7346868841298249361, 281992 manifest 5154428503492682566 |
| Previous build | `4_6_0_6b23d65a` (its executable was recovered from Steam's depot cache, `steamapps\content\app_281990\depot_281992`) |
| Method | `tools/port_new_build.py` (the map, the translated manifest, the diffs) and `review.json` (the decisions) |
| Game launched | No |

[manifest.json](manifest.json) is the reviewed manifest. The C++ adapter is generated from it by
`tools/generate_build_adapters.py`. [port_report.md](port_report.md) lists every section and feature as the porter found
them. Every changed routine's instruction diff is in `research/private/4_6_1_9b78ebc2/routine_diffs.md` (private: it is the game's code). [review.json](review.json)
holds the decisions below, which the porter applies on top of each draft.

## 1. The map

- `tools/build_map.py` pairs 138,312 of 4.6.0's 142,256 unwind ranges with 4.6.1's (97.2%) by masked instruction shape:
  equal bytes once RIP displacements, image-relative table offsets and outbound branch targets are masked.
- The paired code's 219,531 reference targets map the rest:
  - globals, vtables and strings;
  - routines without unwind data, checked by their masked instructions.
- An address inside a changed routine maps by instruction alignment.
- A routine reached only through a vtable maps through its slot.
- Nothing maps on a guess: an address without unanimous evidence is reported, not translated.

## 2. What 4.6.1 changed, among the routines the extension uses

26 of the manifest's routines changed. Each stretch is in the private `routine_diffs.md`, classified as a source line number, an
operand, or code.

| Change | Routines | Effect on the extension |
|---|---|---|
| Source line numbers handed to the engine's log, assert and random calls | `CCountry::DailyUpdate`, the daily, monthly and yearly updates, the gamestate writer, ships monthly, the modifier link pass, a watch candidate | None. One of them is a value the DLL passes: `pulse_spread.random_line` moved 0x1738 to 0x1739 (discovery). |
| The per-thread context grew 0x10 bytes from about 0x10400 | task-context getter (flags 0x10658 to 0x10668, pointer 0x10660 to 0x10670), modifier-scratch getter (flags 0x10404 to 0x10414, entries 0x10410 to 0x10420), war score, split-enabler generator | The four getter offsets updated from the getters' own diffs. The DLL reads no other of them. |
| Thread scratch and search scratch sizes | watch scratch slot 0x348 to 0x358; path searches 0x368 to 0x378 | The watch slot updated. The searches are only identified by call site. |
| A live-id check in the economic pass | `0x18444c0`: before each compute, `index < [0x2abcf2c]` and `[0x2abcf20][index] == id` | `economic_batch` replays it (adapter `economic_id_check`, `src/economic_batch.cpp`). |
| Field offset 0x1b28 to 0x1b30 | colony monthly pass | None: hooked at its entry around the original; the DLL reads no such field. |
| A table bound 0x2d4c80 to 0x2d4fe0 | save lexer rebuild | None: `save_writer`'s check re-derives every fact it uses. |
| One more key token, switch tables | the save load key handler, the action factory | None: entry hooks. The declare-war action type re-derives unchanged. |
| Code: frame layout and a new virtual check | path cache load fixup | None: hooked at its entry around the original. Its record follows `path_cache`'s discovery. |
| Code: registers and an id check | ship upkeep kernel (a fleet trace target) | None: the trace observes entries only. |

## 3. Per feature

- **31 features: unique matches.** Every address they use translated with unanimous evidence, and every routine they
  hook or read is the same code.
- **41 features: depend on a changed routine**, so the draft disabled them. Each was reviewed. Its reason is the note on
  its state in `manifest.json`, recorded in `review.json`.
- **All 72 features are on for 4.6.1**, as on 4.6.0. None needed to stay off.

**The tools.** Every feature tool re-derives its facts on 4.6.1, in its check, discovery or fixture mode. Each discovery
report agrees with the manifest on every fact both hold, about 11,000 in all. Five values came from a tool's discovery or
write mode (`review.json`).

Tools generalized during this port:
- `defines_map.py` writes the defines map. It reproduces 4.6.0's map entry for entry, and three tools read it per build.
- `game_epoch.py` and `save_sections.py` derive the writer's vtable slot and key writer from the code.
- `split_enablers.py` and `ships_monthly.py` read their data words from the manifest.
- `combat_skip_empty.py` and `fleet_kernels.py` find their build by its hash.
- `threat_cache.py` trims a routine at its switch tables when they no longer decode.

## 4. The crash at 0x3dd683

The game crashed on 4.6.1 with the extension inactive, a null read at RVA `0x3dd683`. That address is in the routine
`0x3dd600` (166 bytes). No feature's routine, call site or reference lies inside it. This build changes nothing there.

## 5. Validation

- **4.6.1: 88 of 88 passed.** `tools/test.ps1 -BuildId 4_6_1_9b78ebc2` on `build-merged` (`stellaris_mt.dll`
  `b79f61cf…`); the record is `research/private/4_6_1_9b78ebc2/validation_build-merged.json`.
- **4.6.0: 88 of 88 passed** on the same build, from its own record.

**How the tests run per build.** The fixture tests name engine addresses as 4.6.0 has them.
- `tests/ported_addresses.json` and its header, written by the porter, give each one's place in 4.6.1.
- The fixture harness (`tests/relocated_routine.hpp`) and `P()` (`tests/ported.hpp`) apply them for the build
  `test.ps1` names (`SMT_TEST_BUILD`).
- Only engine addresses are translated: those 4.6.0's manifest names, those inside or referenced by its routines, and the
  defines' globals.

Two test harnesses gained a 4.6.1 variant, each bound to the reviewed routine hash:
- **The modifier-scratch getter:** the same patch points.
- **The economic pass:** it runs 4.6.1's own routine bytes with a live-id table the test owns. Stale items are skipped
  by the engine and by `economic_batch` alike. A mutation that drops the check fails the test.

**Not tested:** the game itself. The in-game smoke test is the next step: a save, a month at the fastest speed, a save
and a load. `stellaris_mt.log` should show `status 0 (ok)`.
