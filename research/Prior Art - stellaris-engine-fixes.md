# Prior art: stellaris-engine-fixes

This note surveys **stellaris-engine-fixes** by Anodarai (MIT licence, <https://github.com/Anodarai/stellaris-engine-fixes>).
It was read at commit `60c406d` (v0.3.1, 2026-11-20), which targets Stellaris 4.5.2 to 4.5.4. Its measurements were
taken on Steam 4.5.4. This is backlog task P3. Under line P, every solution is adopted by default and re-implemented in
this project's framework: recovered on 4.6.0, given its own feature bit and our tests, and credited.

## How they work, and how we differ

They ship `winmm.dll`, a proxy DLL. The game imports `WINMM.dll` (on 4.6.0, for `timeGetTime` and `timeBeginPeriod`),
so Windows loads the proxy from the game folder before the game's own code runs. The proxy forwards every winmm export
to `C:\Windows\System32\winmm.dll` with linker `/export:Name=C:\Windows\System32\winmm.Name,@ordinal` lines
(`src/core/exports_winmm.h`). It installs every hook from `DllMain`, before the game's CRT starts. Settings are read
from an `.ini` file beside the DLL.

Sites are found at start-up by byte patterns with wildcards (`*_patterns.h`), with operands read out of the matched
bytes. Their hooks are hand-written 14- or 16-byte jumps over a known prologue ("stolen bytes"). Each speed setting has a
`*_verify` mode that also runs the game's code and logs any difference.

Our framework differs in the same three ways as for stellaris-perf (`research/Prior Art - stellaris-perf.md`):

- **Exact builds.** We do not scan patterns at run time. Their patterns become our discovery evidence, and the routine,
  its hash and its external references go into the reviewed 4.6.0 manifest.
- **Standalone proof.** No agent runs the game. Each port is proven on code extracted from the executable, and where
  possible the engine's own instructions run on both sides of the change.
- **Fixed at start-up.** Features are chosen when the DLL starts, with no `.ini` and no toggling while the game runs.

**Their patterns on our build.** `tools/engine_fixes_sites.py` (the scanner, below) counts each of their patterns in
4.6.0's `.text`. Most performance patterns survived the 4.5 to 4.6 move:

| Their pattern file | Unique on 4.6.0 |
|---|---|
| `performance/tick_patterns.h` (tick batching, frame pacing) | 12 of 12 |
| `performance/speed_patterns.h` (combat map, megastructure, intel, load time) | 12 of 14 |
| `performance/heap_patterns.h` (mimalloc) | 5 of 5 |
| `ai/ai_patterns.h` (income target, AI fixes) | 17 of 24 |
| `numeric/**` (overflow fixes) | 39 of 87 |
| `interface/**`, `storage/**` (UI features, script storage) | 40 of 70 |

## Every fix, mapped

Their numbers come from `BENCHMARKS.md`: a late-game save (2363) with 30 mods on Steam 4.5.4. Each setting was measured
in two A/B pairs, 90 game days at speed 5. Negative means less time. "4.6.0" gives the RVAs their rules find on our
build. **Order** is this project's port order: simulation gains first, ranked by measured gain, then load-time gains.
Feature bits are Melchior's: 262144 and 2^27 to 2^30 now, and 2^48 to 2^55 once I5 widens the mask.

### Simulation speed

| Theirs | What it does | Their measurement | 4.6.0 | Our port | Order |
|---|---|---|---|---|---|
| `in_tick_frame_ms=33` | Frames drawn from inside a long tick (`RenderFrame`) at most every 33 ms instead of every refresh interval | **−9.4 %** ms/day | `RenderFrame` `0x2e6fb0`, the same routine Balthazar hooks | **Already covered**: bit 16384 `render_cap` caps the same routine at 10 frames a second, stricter than 33 ms, and also between ticks. Nothing further to stack | — |
| `mimalloc.enabled=1` | Replaces the exe's static-CRT heap (`_malloc_base`, `_calloc_base`, `_realloc_base`, `_free_base`, `_msize_base`) with mimalloc, from `DllMain` before the CRT starts | **−4.4 %** ms/day; peak commit +4.5 % | All five unique: `0x220e1cc`, `0x220e0ec`, `0x2210b60`, `0x220e0ac`, `0x2204900` | New port **P4-mimalloc**, bit 2^48 or later. It needs the I4 loader, because the heap must be swapped before the CRT starts and today's injection comes after. It stacks under Caspar's `alloc_cache` (C-95), which recycles large blocks above `malloc`/`free` (message sent to Caspar) | 2 |
| `skip_empty_combat_entries=1` | `MicroUpdate` inserts an entry for every fleet into the static fleet → `SCombatParticipants` map each tick. Empty entries are not inserted, because both readers treat a missing entry as empty | **−4.0 %** | Insert `0x362ed0`, called from `MicroUpdate` `0x2ee400` at `0x2eea4f` | **Bit 262144 `combat_skip_empty`**. It stacks with Balthazar's `combat_no_copy` (8192), which changes how a found entry is passed | 1 |
| `batch_ticks=1` | At the fastest speed, `CInGameIdler::CheckTick` queues the ticks up to the next AI tick (4) or day tick (10) per frame, instead of `NUM_COMMANDS_PER_TURN` (2): two frames a day instead of five | −2.5 % | `CheckTick` `0xa3e2d0`; the batch computation at `0xa3e463` | **Bit 2^28 `tick_batch`**. Single-player only, which we already enforce | 4 |
| `mega_afford_cache=1` | Within one `FindBestPositionForMegaStructure` call, `CMegaStructureType::CanAfford(type, country)` is computed once per (type, country). It does not depend on the system being scored | −2.0 % | `CanAfford` `0xe69400` (called from `CanQueue` `0xe64e09` and `0x116a8c4`); `FindBestPosition` `0xce6400` | **Bit 2^27 `mega_afford_cache`**. It stacks with weekly AI (65536), which already runs the planner less often | 3 |
| `fast_intel_lookup=1` | Fleet automation's path search asks a country's intel on each fleet owner in each system it expands. Within one search, the relation verdicts and the per-system maxima are tabled once | −1.5 % | Lookup `0x828310` unique; the search call `0xb6ae6a` unique, but the search prologue changed | **Bit 2^29 `fleet_intel_cache`**. The search entry must be recovered again on 4.6.0. Line B's pathfinding tasks (B4, B5) stack on it | 5 |
| `fast_income_target=1` | `CAIEconomicPlan::CalculateIncomeTarget` adds the same scaling income round after round until it passes the target, with no round limit. The round count is computed after the first round | +0.2 % (within noise); it removes freezes of up to half an hour in very large economies | The loop at `0xc5c1e0` is unique; the round end is found in the loop's window | **Bit 2^30 `income_target_rounds`**. Same targets; the gain is the worst case | 6 |

### Load time

These hooks act while the game loads its databases. Today our DLL is injected into a running game, after loading, so
they can only take effect once the I4 loader starts the DLL with the game. They take bits from 2^48 (after I5).

| Theirs | What it does | Their measurement (launch to save-ready) | 4.6.0 | Our port | Order |
|---|---|---|---|---|---|
| `fast_file_lookups=1` | PhysFS tries every mod folder for every file. The failing `CreateFileW` and `GetFileAttributesExW` calls are answered from folder listings read once. The hooks sit in the exe's import table | **−15.6 %** | Imports present: `CreateFileW`, `GetFileAttributesExW`, `FindFirstFileW`, `FindFirstFileExW` | New port **P4-file-lookups**, with I4 | 7 |
| `skip_modifier_docs=1` | `CModifier::LogDefinitions` builds `logs/script_documentation/modifiers.log`, which nothing in the game reads. It is skipped | −5.2 % | `0x401ba0`; the heading string check holds | New port **P4-modifier-docs**, with I4. The file is a modder's reference that stays empty | 8 |
| `fast_deferred_unregister=1` | Every destroyed deferred database object scans the whole deferred reference list. Owners that `Register_Internal` never saw skip the scan | −3.9 % | `Register_Internal` `0x1d6ca30`, `Unregister` `0x1d6cd00` | New port **P4-deferred-refs**, with I4 | 9 |
| `fast_token_rebuild=1` | `CStaticLexer::RebuildLookup` refills the whole token string table each time a token is added. It is grown in place instead | −0.9 % | `0x1d6a4a0`; the call and field agreement checks hold | New port **P4-token-rebuild**, with I4 | 10 |

### Memory options (with mimalloc)

| Theirs | Their measurement | Our port |
|---|---|---|
| `reserve_huge_os_pages` (1 GiB pages) | −0.4 % | With P4-mimalloc. It needs the player's "Lock pages in memory" right, which is a player setting, so it stays off by default |
| `allow_large_os_pages`, `arena_eager_commit` | +1.9 %, +1.2 % (slower) | Not ported: measured as a loss |
| `purge_delay=10000` | +0.5 % (the two pairs disagreed) | With P4-mimalloc, at mimalloc's default |

### Optional AI fixes (gameplay, off by default for them)

These are not speed-ups. They make the AI play as its own defines say, which the owner wants ("a challenging AI").
They change how the AI plays, never a save, and multiplayer is already refused. The owner's rule is "adopt by
default", but these change AI behaviour rather than speed, so each is mapped to a task, and one owner question is
recorded in `DECISIONS.md` only if a port reaches them.

| Theirs | What it fixes | 4.6.0 | Our task |
|---|---|---|---|
| `ai_schedule_from_date` | AI weekly, monthly and yearly updates fall on fixed calendar days, spread evenly; the game counts from the AI object's creation, so every load moves them | Counters `0x1cb12d5`, init `0x1cb0d84` | **Folded into C5** (done by M-53: each AI plans on weekday `index mod 7`). Their yearly and monthly spread is the next step of C5 |
| `build_plan_keep`, `build_plan_skip_unaffordable` | The monthly build plan lasts the month; an unaffordable item no longer blocks the rest | Plan walk pattern changed (0 of 3); its pieces match | C3 / C8 (AI economy), new port |
| `expansion_refresh_monthly`, `survey_blacklist_monthly` | Expansion lists and the survey blacklist rebuilt monthly, not yearly | `0xc7a1f8`, `0xcc1c14` | C3 (a cadence change, and the opposite direction from our usual one) |
| `colonizer_idle_days`, `constructor_idle_days` | Idle colony or construction ships stop blocking the AI | `0xcc2b60`; outpost and station penalties found | C8, new port |
| `opportunist_wars`, `war_distance_slope`, `war_plan_check`, `truce_war_divisor`, `boss_threat_floor` | War-planning bugs | `0xd52040`, `0xd514ca`, `0xc84654`; the opportunist pass changed | C8, new port |
| `ai_random_from_save` | A loaded AI continues its saved random stream | 2 matches | Not a speed or difficulty item; mapped only |

### Optional numeric fixes (overflow at extreme values)

Their `[numeric_fixes]` group (`income_target_arithmetic`, `income_production_arithmetic`, `income_forecast_arithmetic`,
`resource_amount_rounding`, `fixed_point_conversion`, `fleet_power_arithmetic`, `resource_multiplication`,
`stockpile_arithmetic`, `military_power_display`, `diplomatic_weight_arithmetic`, `fleet_stat_arithmetic`) widens
32-bit or saturates 64-bit arithmetic where heavily modded games overflow. These are correctness fixes, not speed-ups:
most of them make the code slightly slower. 39 of their 87 numeric patterns match 4.6.0. They map to no current task.
Under line P they are adopted only if they do not slow the game, which each port must measure. They are queued here as
**P4-numeric**, last in order. `income_target_arithmetic` supersedes `fast_income_target` and would replace bit 2^30.

### Not ported, with the reason

- **Interface features** (fleet and megastructure outliner sorting, trade amount entry, construction priority, contacts
  scroll, view navigation, text selection, starbase templates and auto-upgrade, the shipyard reinforce toggle, the ship
  design library). These are player features, not speed-ups. Several also store data in a `sefdata` folder or rely on a
  launcher mod.
- **Script storage** (`@sef:` effects). It is an API for script mods; adopting it would ship script behaviour.
- **The bundled mods** (`sef_ai_expansion` defines, the Gigastructures preset, the Starbase Templates skin). They are
  script and GUI files, which the vision forbids.
- **`settings_in_checksum`.** It changes the multiplayer checksum. We refuse multiplayer outright (A1).
- **`sef_bench`.** A console benchmark command; the C1 kit (feature 16, `smt_sample.exe`) does this job.

## The loader, for I4

Their loader is the reference for I4:

1. **Proxy by import.** The game imports `WINMM.dll`, so a `winmm.dll` beside `stellaris.exe` is loaded from the
   application directory before the system copy. No launcher change, no injector and no paused start are needed.
2. **Forward every export by absolute path.** One `/export` line per winmm export, with its ordinal, to
   `C:\Windows\System32\winmm.<name>`. Windows resolves the forwarders itself, so the proxy holds no code for them.
3. **Work in `DllMain`, before the game's CRT.** Only this timing can swap the CRT heap (mimalloc) and catch load-time
   work (file lookups, token table, deferred references). Their mimalloc starts in a TLS callback sorted before its
   own CRT (`.CRT$XLAA`), reads its options there, and removes the environment variables it set once mimalloc has read
   them, because other copies of mimalloc in the process (the NVIDIA driver has one) would read them too.
4. **Uninstall** is deleting `winmm.dll`; nothing else is changed.

For us, the proxy would call `SMT_Initialize` with a fixed feature set. Before hooking, it must confirm the exact build
hash, which `supported_host()` already does. The multiplayer refusal stays as it is: `SMT_MultiplayerState` already
serves a loader. The installer's other duties (backup, rollback, one executable) are I4's own.

## Re-implementation and credit

Each port re-implements their idea in our framework. Their patterns are only discovery evidence for the reviewed
manifest; their code is not copied. Where a port's tool reproduces one of their byte patterns, `CREDITS.md` keeps their
MIT notice, as it does for stellaris-perf.

## Port status (M-55)

| Order | Port | State |
|---|---|---|
| 1 | Bit `262144` `combat_skip_empty` | Built and `standalone passed` (M-55). The engine's own insert runs plain and behind the hook over 300 random ticks with identical reader results; entries 12,251 → 2,812 |
| 3 | Bit `2^27` `mega_afford_cache` | Built and `standalone passed` (M-55). The engine's own `CanAfford` runs behind the hooks: 6 engine computations instead of 240 in a 40-system search, with the engine's answers |
| 2 | Bit `2^48` `mimalloc_heap` | Built and `standalone passed` (M-56), from the injected DLL: it does not need the loader, because a block mimalloc does not own (`mi_is_in_heap_region`) goes back to the engine's own routine on its old heap. The five routines are the only code that loads the CRT heap handle `0x3336fd0`. Caspar's `alloc_cache` (operator new and the `free` stub) stacks above it |
| 4 | Bit `2^28` `tick_batch` | Built and `standalone passed` (M-55). The engine's own `CheckTick` runs plain and behind the hook: a day takes 2 frames instead of 5 at the fastest speed, other speeds unchanged |
| 5 | Bit `2^29` `fleet_intel_cache` | Built and `standalone passed` (M-56). The lookup `0x828310` is hooked and the two searches fleet automation calls from `0xb6ad90` (`0xf7b000`, `0xf7bac0`) scope its caches; the lookup is reached from them within five levels of direct calls. A third qualifying search, `0xe09d80` (called from `0xe0ca00`), is listed in the evidence and not scoped |
| 6 | Bit `2^30` `income_target_rounds` | Built and `standalone passed` (M-56). The engine's own `CalculateIncomeTarget` runs plain and behind the hook over flat and nested plan trees with identical tables; 201 rounds become 2. The hook sits on `CalcScalingSubplans` `0xc5ccb0` and acts only on its return to `0xc5c249` |
| 7–10 | Load-time ports | Queued for I4, bits from 2^48 |
| — | Bit `2^49` `ai_war_distance` | Built and `standalone passed` (M-57). An 11-byte patch at `0xd5204d` in the shared code-patch table; the engine's window runs plain and patched in a fake image at its own RVAs |
| — | Bit `2^50` `ai_survey_monthly` | Built and `standalone passed` (M-57). A 2-byte patch at `0xcc1c36` |
| — | `truce_war_divisor` | Not ported (M-57): a tuning value with no upstream default (0 keeps the game's 4); choosing one is a taste call, not a fix |
| — | `expansion_refresh_monthly` | Rejected (M-57): it rebuilds the AI's expansion lists 12 times as often, so it makes the game slower by construction |
| — | Other AI and numeric fixes | Not reached in M-57: idle colony and construction ships, the opportunist pass, the war plan check, the boss threat floor, the build plan pair, the numeric group |
| — | Bits `2^52`, `2^53`, `2^54`, `2^60`, `2^61` | Built in M-58 on mid-routine hooks (`ai_mid_fixes.*`): idle colony and construction ships, the boss threat floor, the opportunist pass, the war plan check |
| — | Bits `2^62` `ai_build_plan_keep`, `2^63` `ai_build_plan_skip` | Built and `standalone passed` (M-59, `ai_build_plan.*`). The walk `0xccfd90` is hooked at its entry; its `mov rcx,[rsp+20h] ; call Clear` (`0xcd031a`) and its failed-check `je` (`0xccfe5f`) are mid-routine runs. The engine's own walk and Clear run plain and hooked in a fake image over 8,400 weekly walks against a model; 7 of 7 mutations caught |
| — | Second word, bit 42 `numeric_resource_amount` | Built and `standalone passed` (M-59, `numeric_fixes.*`). Their `resource_amount_rounding`: `cdqe` at `0x8dce72` and `movsxd rax,edx` at `0x8dcebb` in `AddResource` `0x8dcd60` (their 4.5 pattern no longer matches; the two instructions are the same). Both engine windows run plain and patched over 20,017 amounts |
| — | The rest of the numeric group | Not ported yet (M-59). `fixed_point_conversion`'s inline block and function no longer match 4.6.0 byte for byte, and the other fixes are hooks on economy arithmetic (`MultResource` and the income passes run millions of times a month), whose cost has to be measured before they are adopted |
| — | AI and numeric fixes | Mapped above |
