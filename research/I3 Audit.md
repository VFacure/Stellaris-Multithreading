# I3: the final audit of what the product touches

2026-11-26. Build `4_6_0_6b23d65a`, binaries from `build-merged\` (I2, DLL `5f71f79a…015fc7`). Static
only: no game was launched or injected into.

**Result: passed.** The shipped product writes no game script, defines, localisation or mod file, and ships nothing
as a file that belongs in the DLL. The rule is that it never adds, changes, moves or deletes such a file. Since 2026-12-01 it
reads one kind, read-only: the script watch reads the playset's event files once at start-up to name each event's mod
in its log (`src/script_watch_mods.cpp`; see *Files the product reads and writes*). It touches the game only in memory, at the places listed below. One point
needs a decision before release: the loader writes a short log beside the game (see *Files in the game folder*).

The check is repeatable: `tools/i3_audit.py` runs it against any build folder, and `tests/test_i3_audit.py` proves it
passes on the built product and catches 11 deliberate mutations. Run it again whenever a feature lands, because the
inventory below is the state on the date above.

## What was checked

| # | Check | How | Result |
|---|---|---|---|
| 1 | Every file API call in the shipped sources is known | The sources `tools/build.ps1` compiles into `stellaris_mt.dll`, `winmm.dll` and `smt_inject.exe` (the injector the sitting and the diagnostic use; it is not in the release zip), plus every project header they include (128 files). Each call is matched to an allow list by file, API and count | 15 call sites, all on the list |
| 2 | No shipped source names a script path | Every string literal (comments excluded) against script folders (`common/`, `events/`, `localisation/`, `interface/`, `gfx/`, `map/`, `history/`, `mod/` and more), the file types mods edit (`.txt`, `.yml`, `.mod`, `.gui`, `.gfx`, `.asset`, `.shader`, `.csv`), `descriptor.mod`, `Paradox Interactive`, `settings.txt`, `dlc_load.json`. The one reader may hold `.txt`, `Paradox Interactive` and `dlc_load.json`, and must open files for reading only (no write access, no create or truncate, no delete on close) | none outside the reader |
| 3 | The binaries cannot change the file system | The import tables of the three built binaries: no API that creates folders, deletes, moves, copies or renames files, or opens files through the C runtime. The reader's three read-only imports (`FindFirstFileExW`, `FindNextFileW`, `SHGetFolderPathW`) are listed and explained | none imported |
| 4 | No binary names a script path or a foreign file | Every ASCII and UTF-16 string of the three binaries, against the patterns of check 2, and every `name.ext` against the files the product owns, the system DLLs and `dlc_load.json` (read only) | none |
| 5 | Every in-memory touch is listed | the I2 tables (`tools/hook_overlaps.py`, which the merged test keeps complete) resolved against the reviewed manifest, plus the manifest's define list | 89 detoured routines, 17 written code ranges, 3 define values |

A source search also found every protection change in the DLL: the code writers (`code_patch.cpp`, `call_redirect.cpp`,
`mid_hook.cpp`, MinHook) and the two fences (`country_safety_net.cpp`, `country_write_watch.cpp`), which make pages
read-only for one pass and restore them. Nothing else writes the game's memory from outside a hooked routine.

## Files the product reads and writes

| File | Who | What happens | When |
|---|---|---|---|
| `stellaris.exe` | DLL (`build_guard.cpp`) | Opened read-only and hashed: the exact-build check | Every start |
| `stellaris_mt.ini` | Loader | Read (at most 64 KB): which features start | Every start |
| `stellaris_mt.dll` | Loader | Loaded by full path from the loader's folder | Every start |
| `stellaris_mt.log` | Loader | Created or replaced, a few lines: version, game path, settings, start status | Every start |
| `stellaris_mt_save_parallel.ini` | DLL (`save_split.cpp`) | Read only, when it exists beside the DLL: the save sections to write on workers | Only with `save_split` on, which is off by default. The sitting writes it for one session and removes it (`tools/owner_sitting.ps1`); the release ships without it, so the manifest's flags decide |
| `dlc_load.json`, each enabled mod's descriptor, and every `events/*.txt` of the base game and the enabled mods | DLL (`script_watch_mods.cpp`) | Read only, once, on a background thread: which mod defines each event id. Never written, created, moved or deleted | With `script_watch` on (the default), at start-up |
| `stellaris_mt_script.log` | DLL (`dll_files.cpp`) | Appended: the script watch's report, and one line when the mod names are ready | With `script_watch` on, once every 30 game days |
| `stellaris_mt_a3.jsonl` | DLL (`country_write_watch.cpp`) | Appended: the A3 diagnostic's log, beside the DLL | Only when `smt_inject.exe` starts the write watch. The INI refuses that feature (`settings_file.cpp`: "started by the injector only"), so the shipped product never writes it |
| Save games | The game | The game writes its own saves. `save_fast_writer` and `save_fast_format` speed up the routines that write them, and each checks itself against the engine at start-up so the bytes are identical (`research/Save Writer.md`) | When the game saves |

The DLL also reads the `MIMALLOC_*` environment variables through mimalloc's options. That reads no file.

File APIs the binaries import, and why:

| Binary | Imports | Why |
|---|---|---|
| `stellaris_mt.dll` | `CreateFileW`, `ReadFile`, `WriteFile`, `GetModuleFileNameW` | The build check, the diagnostic log; `WriteFile` also serves the C runtime's console output, and the game has no console |
| | `LoadLibraryA` | mimalloc loads system DLLs by name (`ntdll`, `kernel32`, `psapi`) for optional APIs |
| | `GetFullPathNameA` | mimalloc's `realpath`, linked in and never called by this project |
| `winmm.dll` | `CreateFileW`, `ReadFile`, `WriteFile`, `GetFileSizeEx`, `GetModuleFileNameW`, `LoadLibraryExW` | The INI, the log, loading `stellaris_mt.dll` |
| `smt_inject.exe` | `CreateFileW`, `ReadFile`, `GetModuleFileNameW`, `GetFullPathNameW`, `LoadLibraryExW` | Hashes the game's executable (the build check), makes the DLL argument absolute, maps the DLL unresolved to read its export offsets. It writes no file |

## Files in the game folder

The release puts three files beside `stellaris.exe`: `winmm.dll`, `stellaris_mt.dll` and `stellaris_mt.ini`. The INI
stays a file, because the project chose it as the player's settings (BACKLOG, *The product*). The release defaults are
also built into the DLL, through `smt_settings` and `release_defaults.hpp`, so the INI only chooses what starts.

**One more file appears at run time: `stellaris_mt.log`.** The loader creates it beside the game at every start and
replaces it the next time, so it never grows past a few lines. It is not script, and neither the game nor any mod reads
it. It is also what a player attaches to a crash report. It does break the letter of "nothing else in the game folder",
so it is the one open point:

- **Recommended: keep it**, and name it in the release notes as the file to send with a report and to delete on
  uninstall. `RELEASE_README.md` is drafted that way.
- The alternative is to write it under `%LOCALAPPDATA%\Stellaris Multithreading\`. That keeps the game folder to the
  three files, but a player has a harder time finding it, and uninstalling then means two places.

The loader is parked (I4), so it was not changed. The decision goes to the tester.

## Every place the DLL touches the game

The manifest as it stood for the earlier merged build. An earlier change (`path_keep_days`, 15 more hooks, in flight while
this was written) is not in the tables. `tools/i3_audit.py --json` prints the current list. With every feature the build
offers switched on, observers and the diagnostic included. The release defaults leave out
`task_trace`, `fleet_trace` and `country_write_watch`. Addresses are RVAs of the 4.6.0 executable. Each routine and
range is hash-checked against the reviewed bytes before anything is hooked or written (`build_guard.cpp`,
`SMT_Initialize`), and a multiplayer session turns every feature off (`multiplayer_latch.cpp`).

### Detoured routines (MinHook), by feature

| Feature | Routines |
|---|---|
| ai_build_plan_keep | `0xccfd90` |
| ai_construction_ships | `0xccbf80` |
| ai_ship_regen_weekly | `0xdcffc0` |
| ai_threat_day_cache | `0xcb0e90` |
| ai_war_plan_check | `0xd519f0` |
| ai_weight_cache | `0x3d7640` |
| ai_weight_cache, rule_cache, opinion_cache, scripted_trigger_cache (one hook: the country AI update window) | `0xc79860` |
| alloc_cache | `0x21da170` `0x21e8ed4` |
| byte_compare | `0x21dd480` |
| colony_monthly_batch | `0xee2a50` `0xef5d90` `0x33be00` |
| colony_monthly_batch, pop_jobs_node_batch (one hook) | `0x2d1270` |
| combat_skip_empty | `0x362ed0` |
| country_write_watch (diagnostic, injector only) | `0x8f8480` `0x8e3250` `0x7c0d30` `0x7bedb0` |
| cursor_path_cache | `0xf53010` |
| define_tuning (the define readers) | `0x41cb30` `0x41cc30` |
| economic_batch, task_trace (one hook) | `0x1840ce0` |
| flag_expiry_skip | `0x1c2fd70` |
| flag_simd | `0x1b017c0` |
| fleet_intel_cache | `0x828310` `0xf7b000` `0xf7bac0` |
| fleet_power_cache | `0xd947d0` |
| fleet_reinforce_throttle | `0x15f85d0` |
| fleet_trace (observer) | `0x3a1a60` `0x3a1cb0` `0x39e490` `0x3a0170` `0x3a17e0` `0x3a3fb0` `0x3a6a80` `0xf5bd00` `0xf5b7e0` `0xf5bf80` `0xf5ba40` `0xeae670` `0x1843c20` `0x1843ec0` |
| fleet_upgrade_cache | `0xf92820` |
| galaxy_offscreen_skip | `0x178dc40` |
| income_target_rounds | `0xc5ccb0` |
| logistics_class_cache | `0xd9a470` `0x17de540` |
| mega_afford_cache | `0xe69400` `0xce6400` |
| mimalloc_heap | `0x220e1cc` `0x220e0ec` `0x2210b60` `0x220e0ac` `0x2204900` |
| modifier_cascade_gate | `0x2d18c0` |
| modifier_scratch | `0x34ef50` |
| opinion_cache | `0x7d2d30` |
| path_day_cache | `0xb49640` `0x96afd0` |
| path_day_cache, cursor_eta_throttle (one hook) | `0xf49110` |
| pop_jobs_single_pass | `0xc2f8a0` |
| pulse_spread | `0x5429c0` `0xa75e30` |
| render_cap | `0x2e6fb0` `0x2ee400` |
| research_cadence, research_split (one hook) | `0x8f6f40` |
| research_split (refused together with the write watch) | `0x8f8480` |
| resource_scale | `0x463e20` |
| rule_cache | `0x626b20` |
| save_fast_format | `0xe50500` `0x1cfb990` |
| save_fast_writer | `0x1cfd200` `0x182c10` `0x1d61010` `0x1d62300` `0x1d60af0` |
| scripted_trigger_cache | `0x1af2f60` |
| ship_exp_idle | `0xdb3670` |
| string_equal | `0x173d60` |
| task_context | `0x1cfa690` |
| task_trace (observer) | `0x1840ce0` `0x39c760` `0x39c980` `0xb4bb70` `0xc93860` `0x3585b0` `0x33be00` |
| tick_batch | `0xa3e2d0` |
| weekly_ai | `0x1cb0f70` |
| weekly_jobs | `0xf66ae0` |

### Code written in place

| Feature | Site | Bytes | Kind |
|---|---|---|---|
| fleet_parallel_grain | `0x2ee32a` | 5 | code patch |
| combat_no_copy | `0x2edbe8` | 11 | code patch |
| ai_war_distance | `0xd5204d` | 11 | code patch, inside the war score detour |
| ai_survey_monthly | `0xcc1c36` | 2 | code patch |
| ai_colony_ships | `0xcc2b7e` | 6 | mid-routine run |
| ai_construction_ships | `0xccae25`, `0xccbdf8` | 7 each | mid-routine runs |
| ai_boss_threat_floor | `0xcb0d1f` | 8 | mid-routine run |
| ai_opportunist_wars | `0xc847ab` | 15 | mid-routine run |
| ai_war_plan_check | `0x78e95c` | 15 | mid-routine run |
| ai_build_plan_keep | `0xcd031a` | 10 | mid-routine run, inside the walk detour |
| ai_build_plan_skip | `0xccfe5f` | 6 | mid-routine run, inside the walk detour |
| galaxy_offscreen_skip | `0x178dd61` | 15 | mid-routine run |
| numeric_resource_amount | `0x8dce72`, `0x8dcebb` | 2, 3 | code patches |
| tooltip_cache | `0x1143536`, `0x11435a6` | 6 each | call redirects |

### Define values written in memory (define_tuning)

Each is written only while its global still holds the vanilla value, so a mod that changes the define keeps its own
value. The reader hooks above tune it again if the game reads its defines again. Multiplayer puts the vanilla value back.

| Define | Global | Vanilla | Tuned |
|---|---|---|---|
| `NGameplay.TRIGGERED_MODIFIER_UPDATE_DELAY` | `0x3341a58` | 5 | 10 |
| `NGameplay.AUTOMATE_FLEET_SEARCH_COOLDOWN_DAYS` | `0x33415f8` | 30 | 60 |
| `NPop.DEFAULT_CHANGE_JOB_THRESHOLD` | `0x337d650` | 105000 (fixed point, 105.0) | 110000 |

## Limits

- The binaries checked are the merged build of the date above. A later build is covered by running the tool again.
- The source check finds a file API by name. A call through a function pointer fetched at run time with
  `GetProcAddress` would show in neither check. The project's DLL source never calls `GetProcAddress`. In the DLL only
  mimalloc does, for memory, NUMA and random-number APIs (`prim/windows/prim.c`), plus MinHook's `MH_CreateHookApi`,
  which the DLL does not use.
- Third-party code (MinHook, mimalloc) is covered by the binary checks, not the source check.
