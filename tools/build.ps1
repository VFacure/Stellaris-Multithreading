param(
    [string]$Toolchain = "$PSScriptRoot\..\.tools\llvm-mingw-20260826-ucrt-x86_64",
    # Every binary and object goes here. A separate folder leaves a build under live test untouched.
    [string]$OutputDirectory = "$PSScriptRoot\..\build",
    # The build whose release defaults go into the output folder's stellaris_mt.ini.
    [string]$ReleaseBuildId = '4_6_0_6b23d65a',
    # The stable release's loader: winmm.dll built with SMT_STABLE reads no settings file and starts the fixed set of the
    # game's build (docs/DIRECTION.md, All or nothing). winmm_stable.dll is built either way, for the loader test.
    [switch]$Stable,
    # Only the files a release or the installer ships (stellaris_mt.dll, winmm.dll, winmm_stable.dll, smt_inject.exe,
    # smt_install.exe and stellaris_mt.ini), no tests or tools: tests\test_reproducible_build.py rebuilds them this way.
    [switch]$ReleaseOnly
)
$ErrorActionPreference = 'Stop'
$projectRoot = (Resolve-Path -LiteralPath "$PSScriptRoot\..").Path
$compiler = Join-Path $Toolchain 'bin\clang++.exe'
if (-not (Test-Path -LiteralPath $compiler)) { throw 'Portable LLVM-MinGW toolchain is missing.' }
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$out = (Resolve-Path -LiteralPath $OutputDirectory).Path
# The project version (VERSION) is compiled into the DLL, the loader and the installer; the loader starts only a DLL of
# its own version.
$version = (Get-Content -LiteralPath "$projectRoot\VERSION" -Raw).Trim()
if ($version -notmatch '^\d+\.\d+(\.\d+)?$') { throw "VERSION must read like 1.4 or 1.4.1, not '$version'" }
# Reproducible output: two builds of one commit give the same bytes, from any folder. The debug data names the project's
# files from its root (.) and the toolchain's by its folder name, never by this checkout's or this machine's path (the
# toolchain as clang finds it, links resolved; the root also with its backslashes doubled, as the assembler keeps a .S
# file's name), and the PE timestamp is a hash of the image (lld's /Brepro), not the time of the link. Every compile
# and link below takes them. tests\test_reproducible_build.py rebuilds the shipped files and compares them byte for byte.
$toolchainReal = Split-Path (Split-Path (Split-Path (& $compiler -print-resource-dir)))
$reproducible = @("-ffile-prefix-map=$projectRoot=.", "-ffile-prefix-map=$($projectRoot.Replace('\', '\\'))=.",
    "-ffile-prefix-map=$toolchainReal=$(Split-Path -Leaf $toolchainReal)", '-fdebug-compilation-dir=.')
$reproducibleLink = @('-Wl,--Xlink=-Brepro')
if (-not $ReleaseOnly) {  # tests and tools, not shipped
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -municode "$projectRoot\src\sampler.cpp" -ldbghelp -o "$out\smt_sample.exe"
if ($LASTEXITCODE -ne 0) { throw 'Sampler build failed' }
}
$cCompiler = Join-Path $Toolchain 'bin\clang.exe'
$minhook = Join-Path $projectRoot 'third_party\minhook-1.3.4'
$objects = @()
# mimalloc (Microsoft, MIT), one translation unit, for feature mimalloc_heap. Its build settings live in
# src\mimalloc_build.c (encoded free lists).
$mimalloc = Join-Path $projectRoot 'third_party\mimalloc-2.1.7'
& (Join-Path $Toolchain 'bin\clang.exe') --target=x86_64-w64-mingw32 @reproducible -O2 -DNDEBUG -I "$mimalloc\include" -c "$projectRoot\src\mimalloc_build.c" -o "$out\mimalloc.o"
if ($LASTEXITCODE -ne 0) { throw 'mimalloc build failed' }
foreach ($source in @('buffer.c','hook.c','trampoline.c','hde\hde64.c')) {
    $object = Join-Path $out ((Split-Path $source -Leaf) + '.o')
    & $cCompiler --target=x86_64-w64-mingw32 @reproducible -O2 -c "$minhook\src\$source" -o $object
    if ($LASTEXITCODE -ne 0) { throw "MinHook build failed: $source" }
    $objects += $object
}
if (-not $ReleaseOnly) {  # tests and tools, not shipped
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\kernels_test.cpp" "$projectRoot\src\kernels.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\kernels_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Kernel test build failed' }
}
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -shared "-DSMT_VERSION=$version" -I "$projectRoot\src" -I "$minhook\include" -I "$mimalloc\include" "$projectRoot\src\extension.cpp" "$projectRoot\src\multiplayer_latch.cpp" "$projectRoot\src\fleet_trace.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\define_tuning.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\weekly_jobs.cpp" "$projectRoot\src\research_cadence.cpp" "$projectRoot\src\research_split.cpp" "$projectRoot\src\country_pieces.cpp" "$projectRoot\src\split_enablers.cpp" "$projectRoot\src\ships_monthly.cpp" "$projectRoot\src\country_safety_net.cpp" "$projectRoot\src\country_split.cpp" "$projectRoot\src\country_rng.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\country_write_watch.cpp" "$projectRoot\src\save_writer.cpp" "$projectRoot\src\save_split.cpp" "$projectRoot\src\world_stop.cpp" "$projectRoot\src\save_format.cpp" "$projectRoot\src\modifier_cascade_gate.cpp" "$projectRoot\src\modifier_coalesce.cpp" "$projectRoot\src\colony_batch.cpp" "$projectRoot\src\flag_scan.cpp" "$projectRoot\src\ai_weight_cache.cpp" "$projectRoot\src\ai_update_caches.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\ai_mid_fixes.cpp" "$projectRoot\src\ai_build_plan.cpp" "$projectRoot\src\numeric_fixes.cpp" "$projectRoot\src\pulse_spread.cpp" "$projectRoot\src\threat_cache.cpp" "$projectRoot\src\scripted_trigger_cache.cpp" "$projectRoot\src\tooltip_cache.cpp" "$projectRoot\src\cursor_path_cache.cpp" "$projectRoot\src\ship_daily.cpp" "$projectRoot\src\fleet_hibernate.cpp" "$projectRoot\src\war_front.cpp" "$projectRoot\src\logistics_cache.cpp" "$projectRoot\src\path_cache.cpp" "$projectRoot\src\galaxy_offscreen.cpp" "$projectRoot\src\offload.cpp" "$projectRoot\src\strike_craft_speed.cpp" "$projectRoot\src\strike_angle_wrap.cpp" "$projectRoot\src\fixed_sine.cpp" "$projectRoot\src\planet_icon_resources.cpp" "$projectRoot\src\ship_step_skip.cpp" "$projectRoot\src\aura_apply_skip.cpp" "$projectRoot\src\fleet_prefetch.cpp" "$projectRoot\src\fleet_prefetch_relay.S" "$projectRoot\src\micro_prefetch.cpp" "$projectRoot\src\micro_prefetch_relay.S" "$projectRoot\src\combat_map_lean.cpp" "$projectRoot\src\combat_map_lean_relay.S" "$projectRoot\src\daily_ship_prefetch.cpp" "$projectRoot\src\daily_ship_prefetch_relay.S" "$projectRoot\src\strike_craft_prefetch.cpp" "$projectRoot\src\strike_craft_prefetch_relay.S" "$projectRoot\src\tech_scan.cpp" "$projectRoot\src\engine_task_threads.cpp" "$projectRoot\src\ai_item_order.cpp" "$projectRoot\src\mega_scores.cpp" "$projectRoot\src\component_weights.cpp" "$projectRoot\src\pass_grain.cpp" "$projectRoot\src\render_cap.cpp" "$projectRoot\src\fleet_power_cache.cpp" "$projectRoot\src\fleet_upgrade_cache.cpp" "$projectRoot\src\fleet_reinforce_throttle.cpp" "$projectRoot\src\gui_cache.cpp" "$projectRoot\src\combat_skip_empty.cpp" "$projectRoot\src\mega_afford_cache.cpp" "$projectRoot\src\tick_batch.cpp" "$projectRoot\src\heap_swap.cpp" "$projectRoot\src\block_guard.cpp" "$projectRoot\src\instance_lock.cpp" "$projectRoot\src\modifier_links.cpp" "$projectRoot\src\ai_decisions_weekly.cpp" "$out\mimalloc.o" "$projectRoot\src\crash_dump.cpp" "$projectRoot\src\kernels.cpp" "$projectRoot\src\economic_batch.cpp" "$projectRoot\src\resource_scale.cpp" "$projectRoot\src\task_context.cpp" "$projectRoot\src\modifier_scratch.cpp" "$projectRoot\src\task_trace.cpp" "$projectRoot\src\spam_guard.cpp" "$projectRoot\src\fleet_ceiling.cpp" "$projectRoot\src\script_watch.cpp" "$projectRoot\src\script_sampler.cpp" "$projectRoot\src\script_watch_mods.cpp" "$projectRoot\src\map_end_guard.cpp" "$projectRoot\src\guard_report.cpp" "$projectRoot\src\feature_activity.cpp" "$projectRoot\src\combat_capture.cpp" "$projectRoot\src\resource_table_memo.cpp" "$projectRoot\src\modifier_scan.cpp" "$projectRoot\src\isqrt_exact.cpp" "$projectRoot\src\asset_read_ahead.cpp" "$projectRoot\src\phase_clock.cpp" "$projectRoot\src\phase_clock_install.cpp" "$projectRoot\src\phase_relay.S" "$projectRoot\src\engine_caller.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\settings_file.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\start_report.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -lshell32 -o "$out\stellaris_mt.dll"
if ($LASTEXITCODE -ne 0) { throw 'Extension build failed' }
if (-not $ReleaseOnly) {  # tests and tools, not shipped
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -municode -I "$projectRoot\src" "$projectRoot\tests\guard_test.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\guard_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Guard test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\adapter_test.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\adapter_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Adapter test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\phase_map_test.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\phase_map_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Phase map test build failed' }
}
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -municode -I "$projectRoot\src" "$projectRoot\src\inject_main.cpp" "$projectRoot\src\inject.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\smt_inject.exe"
if ($LASTEXITCODE -ne 0) { throw 'Injector build failed' }
if (-not $ReleaseOnly) {  # tests and tools, not shipped
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -Wall -Wextra -static -municode "$projectRoot\tests\injection_fixture.cpp" -o "$out\smt_injection_fixture.exe"
if ($LASTEXITCODE -ne 0) { throw 'Injection fixture build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -Wall -Wextra -static -shared "$projectRoot\tests\injection_payload.cpp" -o "$out\smt_injection_payload.dll"
if ($LASTEXITCODE -ne 0) { throw 'Injection payload build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -Wall -Wextra -static -municode -I "$projectRoot\src" "$projectRoot\tests\injection_test.cpp" "$projectRoot\src\inject.cpp" -o "$out\injection_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Injection test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\economic_batch_test.cpp" "$projectRoot\src\economic_batch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\economic_batch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Economic batch test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\resource_scale_test.cpp" "$projectRoot\src\resource_scale.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\resource_scale_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Resource scale test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\task_context_test.cpp" "$projectRoot\src\task_context.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\task_context_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Task-context test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\task_trace_test.cpp" "$projectRoot\src\task_trace.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\task_trace_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Task trace test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\modifier_scratch_test.cpp" "$projectRoot\src\modifier_scratch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\modifier_scratch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Modifier scratch test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\define_tuning_test.cpp" "$projectRoot\src\define_tuning.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\define_tuning_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Define tuning test build failed' }
# Weekly AI: the planner gate against the engine's date helpers, and its ten-week behaviour.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\weekly_ai_test.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\weekly_ai_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Weekly AI test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\weekly_jobs_test.cpp" "$projectRoot\src\weekly_jobs.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\weekly_jobs_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Weekly jobs test build failed' }
# Research cadence: the research modifier hook over a model galaxy with the reviewed layout.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\research_cadence_test.cpp" "$projectRoot\src\research_cadence.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\research_cadence_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Research cadence test build failed' }
# Country write watch: the production hooks and exception handler over model countries in a fake image.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\country_write_watch_test.cpp" "$projectRoot\src\country_write_watch.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\country_write_watch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Country write watch test build failed' }
# Parallel line: multiplayer guard against the engine's own evaluator, and the guarded worker pool.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\parallel_guard_test.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\parallel_guard_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Parallel guard test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\parallel_pool_test.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" -o "$out\parallel_pool_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Parallel pool test build failed' }
# The offload framework (offload.hpp): the three shapes, the check, the guard and the fallback.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\offload_test.cpp" "$projectRoot\src\offload.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" -o "$out\offload_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Offload framework test build failed' }
# Country split: per-country random streams against the engine generator, and the split on model countries.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\country_rng_test.cpp" "$projectRoot\src\country_rng.cpp" -o "$out\country_rng_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Country random-stream test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\country_split_test.cpp" "$projectRoot\src\country_split.cpp" "$projectRoot\src\country_rng.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" -o "$out\country_split_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Country split test build failed' }
# Safety net (A6): the guarded country split on model countries; its engine is the test's own .engine section.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\country_safety_net_test.cpp" "$projectRoot\src\country_safety_net.cpp" "$projectRoot\src\country_split.cpp" "$projectRoot\src\country_rng.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" -o "$out\country_safety_net_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Country safety net test build failed' }
# What one safety-net pass costs: a benchmark, not a test; research\Market and Armies.md has its numbers.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\safety_net_overhead_benchmark.cpp" "$projectRoot\src\country_safety_net.cpp" "$projectRoot\src\country_split.cpp" "$projectRoot\src\country_rng.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" -o "$out\safety_net_overhead_benchmark.exe"
if ($LASTEXITCODE -ne 0) { throw 'Safety net overhead benchmark build failed' }
# Research split (A6, Feature2::research_split): the modifier pass over a model galaxy with the reviewed layout.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\research_split_test.cpp" "$projectRoot\src\research_split.cpp" "$projectRoot\src\research_cadence.cpp" "$projectRoot\src\country_pieces.cpp" "$projectRoot\src\split_enablers.cpp" "$projectRoot\src\country_safety_net.cpp" "$projectRoot\src\country_split.cpp" "$projectRoot\src\country_rng.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\research_split_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Research split test build failed' }
# Country pieces and split enablers (A7 option 1, Feature2::piece_*): a model galaxy with the reviewed layout.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\country_pieces_test.cpp" "$projectRoot\src\country_pieces.cpp" "$projectRoot\src\split_enablers.cpp" "$projectRoot\src\country_safety_net.cpp" "$projectRoot\src\country_split.cpp" "$projectRoot\src\country_rng.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\country_pieces_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Country pieces test build failed' }
# The safety net's sub-page fence (A7): objects smaller than a page, each one run's own.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\safety_net_owner_test.cpp" "$projectRoot\src\country_safety_net.cpp" "$projectRoot\src\country_split.cpp" "$projectRoot\src\country_rng.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" -o "$out\safety_net_owner_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Safety net owner test build failed' }
# Ships monthly (A6 target #4, Feature2::ships_monthly): model fleets on the net's sub-page fence.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\ships_monthly_test.cpp" "$projectRoot\src\ships_monthly.cpp" "$projectRoot\src\split_enablers.cpp" "$projectRoot\src\country_safety_net.cpp" "$projectRoot\src\country_split.cpp" "$projectRoot\src\country_rng.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\ships_monthly_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Ships monthly test build failed' }
# Fleet line: fleet and ship kernel observation (feature fleet_trace).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\fleet_trace_test.cpp" "$projectRoot\src\fleet_trace.cpp" "$projectRoot\src\task_trace.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\fleet_trace_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Fleet trace test build failed' }
# Fleet line: reviewed in-place code patches (features fleet_parallel_grain and combat_no_copy).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\code_patch_test.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\code_patch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Code patch test build failed' }
# AI code patches: ai_war_distance and ai_survey_monthly, from stellaris-engine-fixes (Anodarai, MIT).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\ai_code_patches_test.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\ai_code_patches_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'AI code patch test build failed' }
# Mid-routine hooks: the framework on a routine of its own, then the AI planner counters and C6, then
# the three AI fixes on the engine's own routines.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\mid_hook_test.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\mid_hook_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Mid-routine hook test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\ai_cadence_test.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\ai_cadence_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'AI cadence test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\ai_mid_fixes_test.cpp" "$projectRoot\src\ai_mid_fixes.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\ai_mid_fixes_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'AI mid-routine fixes test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\ai_build_plan_test.cpp" "$projectRoot\src\ai_build_plan.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\ai_build_plan_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'AI build plan test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\numeric_fixes_test.cpp" "$projectRoot\src\numeric_fixes.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\numeric_fixes_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Numeric fixes test build failed' }
# Pulse spread (C7, second word): the hooks behind the engine's own call sites.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\pulse_spread_test.cpp" "$projectRoot\src\pulse_spread.cpp" "$projectRoot\src\script_sampler.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\pulse_spread_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Pulse spread test build failed' }
# AI threat day cache (C8, second word): the engine's threat sum behind its own call sites.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\threat_cache_test.cpp" "$projectRoot\src\threat_cache.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\threat_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Threat cache test build failed' }
# AI decisions weekly (second word): the engine's country getter, and the hook on the engine's planner bytes.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" -I "$minhook\include" "$projectRoot\tests\ai_decisions_weekly_test.cpp" "$projectRoot\src\ai_decisions_weekly.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\feature_activity.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\ai_decisions_weekly_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'AI decisions weekly test build failed' }
# Coalesced modifier recalculation (C4): the production gate and coalescer on the engine's site routines.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\modifier_coalesce_test.cpp" "$projectRoot\src\modifier_coalesce.cpp" "$projectRoot\src\modifier_cascade_gate.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\modifier_coalesce_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Modifier coalesce test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\render_cap_test.cpp" "$projectRoot\src\render_cap.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\render_cap_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Render cap test build failed' }
# Combat skip-empty: the engine's combat map insert, relocated, behind the production hook.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\combat_skip_empty_test.cpp" "$projectRoot\src\combat_skip_empty.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\combat_skip_empty_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Combat skip-empty test build failed' }
# Megastructure affordability cache: the engine's CanAfford, relocated, behind the production hooks.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\mega_afford_cache_test.cpp" "$projectRoot\src\mega_afford_cache.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\mega_afford_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Megastructure affordability test build failed' }
# Tick batching: the engine's CheckTick, relocated, behind the production hook.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\tick_batch_test.cpp" "$projectRoot\src\tick_batch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\tick_batch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Tick batching test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\spam_guard_test.cpp" "$projectRoot\src\spam_guard.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\spam_guard_test.exe"
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\script_watch_test.cpp" "$projectRoot\src\script_watch.cpp" "$projectRoot\src\script_sampler.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" "$projectRoot\src\settings_file.cpp" "$projectRoot\src\script_watch_mods.cpp" -lbcrypt -lshell32 -o "$out\script_watch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'script_watch_test build failed.' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\script_sampler_stress_test.cpp" "$projectRoot\src\script_watch.cpp" "$projectRoot\src\script_sampler.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" "$projectRoot\src\settings_file.cpp" "$projectRoot\src\script_watch_mods.cpp" -lbcrypt -lshell32 -o "$out\script_sampler_stress_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'script_sampler_stress_test build failed.' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\script_sampler_test.cpp" "$projectRoot\src\script_sampler.cpp" -o "$out\script_sampler_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'script_sampler_test build failed.' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" "$projectRoot\tests\map_end_guard_test.cpp" "$projectRoot\src\map_end_guard.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" -lbcrypt -o "$out\map_end_guard_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'map_end_guard_test build failed.' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" "$projectRoot\tests\isqrt_exact_test.cpp" "$projectRoot\src\isqrt_exact.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\isqrt_exact_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'isqrt_exact_test build failed.' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\combat_capture_test.cpp" "$projectRoot\src\combat_capture.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" -lbcrypt -o "$out\combat_capture_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'combat_capture_test build failed.' }
# Resource table memo: the engine's two modifier steps and every routine they reach, behind the hooks (feature resource_table_memo).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" -I "$minhook\include" "$projectRoot\tests\resource_table_memo_test.cpp" "$projectRoot\src\resource_table_memo.cpp" "$projectRoot\src\modifier_scan.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\resource_table_memo_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'resource_table_memo_test build failed.' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" "$projectRoot\tests\asset_read_ahead_test.cpp" "$projectRoot\src\asset_read_ahead.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\asset_read_ahead_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'asset_read_ahead_test build failed.' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" -I "$minhook\include" "$projectRoot\tests\modifier_scan_test.cpp" "$projectRoot\src\modifier_scan.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\modifier_scan_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'modifier_scan_test build failed.' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\spam_loops_test.cpp" "$projectRoot\src\spam_guard.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\spam_loops_test.exe"
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\fleet_ceiling_test.cpp" "$projectRoot\src\fleet_ceiling.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\fleet_ceiling_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Spam guard test build failed' }
# mimalloc heap: the engine's five C runtime heap routines, relocated, behind the production hooks.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" -I "$mimalloc\include" "$projectRoot\tests\heap_swap_test.cpp" "$projectRoot\src\heap_swap.cpp" "$projectRoot\src\block_guard.cpp" "$out\mimalloc.o" "$projectRoot\src\crash_dump.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\heap_swap_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'mimalloc heap test build failed' }
# mimalloc heap: the engine's shared scripted trigger instances, a model of their load race, behind the lock.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$mimalloc\include" "$projectRoot\tests\instance_lock_test.cpp" "$projectRoot\src\instance_lock.cpp" "$out\mimalloc.o" -lbcrypt -o "$out\instance_lock_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Instance lock test build failed' }
# Crash evidence: a complete minidump, written without dbghelp beside a thread holding the loader and heap locks.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -municode -I "$projectRoot\src" "$projectRoot\tests\crash_dump_test.cpp" "$projectRoot\src\crash_dump.cpp" -o "$out\crash_dump_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Crash dump test build failed' }
# Freed-block guard: stale and overflowing accesses to guarded blocks, caught through the production heap hooks.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" -I "$mimalloc\include" "$projectRoot\tests\block_guard_test.cpp" "$projectRoot\src\heap_swap.cpp" "$projectRoot\src\block_guard.cpp" "$out\mimalloc.o" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\block_guard_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Freed-block guard test build failed' }
# The engine's deferred modifier links: the modded load crash's link pass replayed through the production heap
# hooks, the destructor entry and the run before the pass's loop, without and with the fix.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" -I "$mimalloc\include" "$projectRoot\tests\modifier_links_test.cpp" "$projectRoot\src\modifier_links.cpp" "$projectRoot\src\heap_swap.cpp" "$projectRoot\src\block_guard.cpp" "$out\mimalloc.o" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\modifier_links_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Modifier links test build failed' }
# Fleet line: the GUI's fleet power answers kept per fleet (feature fleet_power_cache).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\phase_clock_test.cpp" "$projectRoot\src\phase_clock.cpp" "$projectRoot\src\phase_relay.S" "$projectRoot\src\engine_caller.cpp" @objects -lwinmm -o "$out\phase_clock_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'phase clock test build failed' }
# A detour behind the clock's relay sees the engine's call site (engine_caller.hpp).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\engine_caller_test.cpp" "$projectRoot\src\phase_clock.cpp" "$projectRoot\src\phase_relay.S" "$projectRoot\src\engine_caller.cpp" @objects -o "$out\engine_caller_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'engine caller test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\phase_clock_install_test.cpp" "$projectRoot\src\daily_ship_prefetch.cpp" "$projectRoot\src\daily_ship_prefetch_relay.S" "$projectRoot\src\phase_clock_install.cpp" "$projectRoot\src\phase_clock.cpp" "$projectRoot\src\phase_relay.S" "$projectRoot\src\engine_caller.cpp" "$projectRoot\src\ship_step_skip.cpp" "$projectRoot\src\aura_apply_skip.cpp" "$projectRoot\src\fleet_prefetch.cpp" "$projectRoot\src\fleet_prefetch_relay.S" "$projectRoot\src\micro_prefetch.cpp" "$projectRoot\src\micro_prefetch_relay.S" "$projectRoot\src\combat_map_lean.cpp" "$projectRoot\src\combat_map_lean_relay.S" "$projectRoot\src\combat_skip_empty.cpp" "$projectRoot\src\offload.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -lwinmm -o "$out\phase_clock_install_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'phase clock install test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\fleet_power_cache_test.cpp" "$projectRoot\src\fleet_power_cache.cpp" "$projectRoot\src\feature_activity.cpp" "$projectRoot\src\gui_cache.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\fleet_power_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Fleet power cache test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\fleet_upgrade_cache_test.cpp" "$projectRoot\src\fleet_upgrade_cache.cpp" "$projectRoot\src\gui_cache.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\fleet_upgrade_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Fleet upgrade cache test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\fleet_reinforce_throttle_test.cpp" "$projectRoot\src\fleet_reinforce_throttle.cpp" "$projectRoot\src\gui_cache.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\fleet_reinforce_throttle_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Fleet reinforce throttle test build failed' }
# Tooltip cache: the engine's CString assign and tooltip reset, relocated, behind the production call redirects.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\tooltip_cache_test.cpp" "$projectRoot\src\tooltip_cache.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\gui_cache.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\tooltip_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Tooltip cache test build failed' }
# Cursor path cache: the production detour on a stand-in CalcCanMoveTo, called from the two GUI sites.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\cursor_path_cache_test.cpp" "$projectRoot\src\cursor_path_cache.cpp" "$projectRoot\src\feature_activity.cpp" "$projectRoot\src\gui_cache.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\cursor_path_cache_test.exe"
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\ship_daily_test.cpp" "$projectRoot\src\ship_daily.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\ship_daily_test.exe"
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\fleet_hibernate_test.cpp" "$projectRoot\src\fleet_hibernate.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\ship_daily.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\fleet_hibernate_test.exe"
# War fronts: the weekly gates' war test over a world of empires, fleets and systems (feature war_front_cadence).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\war_front_test.cpp" "$projectRoot\src\war_front.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\feature_activity.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\war_front_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'War front test build failed' }
if ($LASTEXITCODE -ne 0) { throw 'Cursor path cache test build failed' }
# Fast save writer: the engine's writer routines, plain and behind the hooks (feature save_fast_writer).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\save_writer_test.cpp" "$projectRoot\src\save_writer.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\save_writer_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Save writer test build failed' }
# Save sections: the splice, the section hooks' path, the save split and the save watch, over the
# engine's writer routines behind the fast writer's hooks (Feature2::save_split, the watch's `save`).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\save_sections_test.cpp" "$projectRoot\src\save_split.cpp" "$projectRoot\src\world_stop.cpp" "$projectRoot\src\save_writer.cpp" "$projectRoot\src\country_write_watch.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\save_sections_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Save sections test build failed' }
# The world stop: the save watch suspends the rest of the process for each section window.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\world_stop_test.cpp" "$projectRoot\src\world_stop.cpp" -o "$out\world_stop_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'World stop test build failed' }
# The game epoch: the load and new-game signal every listening cache uses.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\game_epoch_test.cpp" "$projectRoot\src\game_epoch.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\game_epoch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Game epoch test build failed' }
# Fast save formats: the engine's printf thunks, plain and behind the hooks (feature save_fast_format).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\save_format_test.cpp" "$projectRoot\src\save_format.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\save_format_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Save format test build failed' }
# Modifier cascade gate: the engine's rebuild and both site routines around the hook (feature modifier_cascade_gate).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" -I "$minhook\include" "$projectRoot\tests\modifier_cascade_gate_test.cpp" "$projectRoot\src\modifier_cascade_gate.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\modifier_cascade_gate_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Modifier cascade gate test build failed' }
# Colony monthly batch: the engine's rebuild, clear, invalidate and site routines around the hooks (feature colony_monthly_batch).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" -I "$minhook\include" "$projectRoot\tests\colony_batch_test.cpp" "$projectRoot\src\colony_batch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\colony_batch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Colony monthly batch test build failed' }
# Flag scan: the engine's has-flag evaluator, plain and behind the hook (feature flag_simd).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" -I "$minhook\include" "$projectRoot\tests\flag_scan_test.cpp" "$projectRoot\src\flag_scan.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\flag_scan_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Flag scan test build failed' }
# Logistics class cache: the engine's class routine at its RVA in a fake image, behind the hooks (feature logistics_class_cache).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\logistics_cache_test.cpp" "$projectRoot\src\logistics_cache.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\logistics_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Logistics cache test build failed' }
# Path cache: the engine's path request and waypoint append at their RVAs in a fake image, behind the hooks (features path_day_cache, cursor_eta_throttle).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\path_cache_test.cpp" "$projectRoot\src\path_cache.cpp" "$projectRoot\src\gui_cache.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\path_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Path cache test build failed' }
# Galaxy map off-screen skip: the engine's system entry prepare and update, camera direction and projection at their RVAs in a fake image, behind the hooks (feature galaxy_offscreen_skip).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\galaxy_offscreen_test.cpp" "$projectRoot\src\galaxy_offscreen.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\galaxy_offscreen_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Galaxy off-screen test build failed' }
# Strike craft speed: the engine's strike craft manager and per-craft update at their RVAs in a fake image, behind the five runs (feature strike_craft_speed).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\strike_craft_speed_test.cpp" "$projectRoot\src\strike_craft_speed.cpp" "$projectRoot\src\offload.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\strike_craft_speed_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Strike craft speed test build failed' }
# Strike angle wrap: the engine's wrap loops and the closed form on the same inputs, and the patch in a fake image (feature strike_angle_wrap).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\strike_angle_wrap_test.cpp" "$projectRoot\src\strike_angle_wrap.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\strike_angle_wrap_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'strike_angle_wrap_test build failed.' }
# Fixed sine: the engine's sine series and the rewrite on the same inputs, every register and flag compared, and the patch in a fake image (feature fixed_sine).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\fixed_sine_test.cpp" "$projectRoot\src\fixed_sine.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\fixed_sine_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'fixed_sine_test build failed.' }
# Ship step skip: the engine's micro update and per-ship step at their RVAs in a fake image, the per-ship loop behind the two runs (feature ship_step_skip).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\ship_step_skip_test.cpp" "$projectRoot\src\ship_step_skip.cpp" "$projectRoot\src\offload.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\ship_step_skip_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Ship step skip test build failed' }
# Hangar refill: the engine's micro update, per-ship step, hangar update and capacity at their RVAs in a fake image, the loop behind the skip's two runs with the refill (feature hangar_refill).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\hangar_refill_test.cpp" "$projectRoot\src\ship_step_skip.cpp" "$projectRoot\src\offload.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\hangar_refill_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Hangar refill test build failed' }
# Aura apply skip: the engine's aura dispatcher, apply, hash and inner routine at their RVAs in a fake image, the serial loop behind the two runs (feature aura_apply_skip).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\aura_apply_skip_test.cpp" "$projectRoot\src\aura_apply_skip.cpp" "$projectRoot\src\offload.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\aura_apply_skip_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Aura apply skip test build failed' }
# Tech scan: the engine's research alternatives scan and its stack probe at their RVAs in a fake image, over a model world, alone and behind the three runs (feature tech_scan).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\tech_scan_test.cpp" "$projectRoot\src\tech_scan.cpp" "$projectRoot\src\offload.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\tech_scan_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Tech scan test build failed' }
# Fleet prefetch: the engine's micro update and movement routine at their RVAs in a fake image, both fleet loops run alone and through the relays (feature fleet_prefetch).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\fleet_prefetch_test.cpp" "$projectRoot\src\fleet_prefetch.cpp" "$projectRoot\src\fleet_prefetch_relay.S" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\fleet_prefetch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Fleet prefetch test build failed' }
# Micro prefetch: the engine's micro update at its RVA in a fake image, its engagement loop and alive list loop run alone and through the relays (feature micro_prefetch).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\micro_prefetch_test.cpp" "$projectRoot\src\micro_prefetch.cpp" "$projectRoot\src\micro_prefetch_relay.S" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\micro_prefetch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Micro prefetch test build failed' }
# Daily ship prefetch: the engine's daily update at its RVA in a fake image, its ship loop run alone and through the relay (feature daily_ship_prefetch).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\daily_ship_prefetch_test.cpp" "$projectRoot\src\daily_ship_prefetch.cpp" "$projectRoot\src\daily_ship_prefetch_relay.S" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\daily_ship_prefetch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Daily ship prefetch test build failed' }
# Strike craft prefetch: the engine's strike craft task body at its RVA in a fake image, run alone and through the relay (feature strike_craft_prefetch).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\strike_craft_prefetch_test.cpp" "$projectRoot\src\strike_craft_prefetch.cpp" "$projectRoot\src\strike_craft_prefetch_relay.S" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\strike_craft_prefetch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Strike craft prefetch test build failed' }
# Combat map lean: the engine's micro update and the map's lookup at their RVAs in a fake image, the fifth fleet loop run alone and through the two redirected calls (feature combat_map_lean).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\combat_map_lean_test.cpp" "$projectRoot\src\combat_map_lean.cpp" "$projectRoot\src\combat_map_lean_relay.S" "$projectRoot\src\combat_skip_empty.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\combat_map_lean_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Combat map lean test build failed' }
# The start-up failure report: what a failed start writes before the loader's status line (start_report.hpp).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\start_report_test.cpp" "$projectRoot\src\start_report.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\start_report_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Start report test build failed' }
# The whole start at once: every feature of a bench settings file on a build's real executable, mapped into the test.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -municode -I "$projectRoot\src" "$projectRoot\tests\start_all_test.cpp" "$projectRoot\src\start_report.cpp" "$projectRoot\src\settings_file.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\start_all_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Start all test build failed' }
# Engine task threads: the engine's job-system spawn, publish and resize routines at their RVAs in a fake image, the spawn hooked (feature engine_task_threads).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\engine_task_threads_test.cpp" "$projectRoot\src\engine_task_threads.cpp" "$projectRoot\src\feature_activity.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\engine_task_threads_test.exe"
# Pass grain: the engine's range split and task wait at their RVAs in a fake image, both hooked (feature pass_grain).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\pass_grain_test.cpp" "$projectRoot\src\pass_grain.cpp" "$projectRoot\src\feature_activity.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\pass_grain_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Engine task threads test build failed' }
# Planet icon resources: the engine's planet icon helper and resources routine at their RVAs in a fake image, behind the four runs (feature planet_icon_resources).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\planet_icon_resources_test.cpp" "$projectRoot\src\planet_icon_resources.cpp" "$projectRoot\src\offload.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\planet_icon_resources_test.exe"
# Component weights: the engine's best-component search and component weight at their RVAs in a fake image, with their unwind data, behind the three runs (feature component_weights).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\component_weights_test.cpp" "$projectRoot\src\component_weights.cpp" "$projectRoot\src\ai_weight_cache.cpp" "$projectRoot\src\offload.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\component_weights_test.exe"
# Megastructure placement scores: the engine's placement search and its scoring routine at their RVAs in a fake image, behind the fork run and the three redirected calls (feature mega_scores).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\mega_scores_test.cpp" "$projectRoot\src\mega_scores.cpp" "$projectRoot\src\ai_weight_cache.cpp" "$projectRoot\src\feature_activity.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\offload.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\mid_hook.cpp" "$projectRoot\src\call_redirect.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\mega_scores_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Megastructure placement scores test build failed' }
# AI item order: the engine's AI dispatcher at its RVA in a fake image behind its hook, its items through the country AI update window (feature ai_item_order).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\ai_item_order_test.cpp" "$projectRoot\src\ai_item_order.cpp" "$projectRoot\src\ai_weight_cache.cpp" "$projectRoot\src\feature_activity.cpp" "$projectRoot\src\dll_files.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\ai_item_order_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'AI item order test build failed' }
if ($LASTEXITCODE -ne 0) { throw 'Planet icon resources test build failed' }
# AI weight cache: the engine's weight routine, country AI update and scope constructor around the hooks (feature ai_weight_cache).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" -I "$minhook\include" "$projectRoot\tests\ai_weight_cache_test.cpp" "$projectRoot\src\ai_weight_cache.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\ai_weight_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'AI weight cache test build failed' }
# Rule cache: the engine's game rule evaluator inside its country AI update (feature rule_cache).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" -I "$minhook\include" "$projectRoot\tests\ai_update_caches_test.cpp" "$projectRoot\src\ai_update_caches.cpp" "$projectRoot\src\ai_weight_cache.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\ai_update_caches_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Rule cache test build failed' }
# Scripted trigger cache (C7, second word): the engine's scripted trigger evaluation inside its country AI update.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$projectRoot\tests" -I "$minhook\include" "$projectRoot\tests\scripted_trigger_cache_test.cpp" "$projectRoot\src\scripted_trigger_cache.cpp" "$projectRoot\src\script_sampler.cpp" "$projectRoot\src\ai_weight_cache.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\scripted_trigger_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Scripted trigger cache test build failed' }
# The one-sitting kit (I7): the stand-in game its dry run drives (tests\test_owner_sitting.py).
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -Wall -Wextra -static -municode "$projectRoot\tests\owner_sitting_fake_game.cpp" -lwinmm "-Wl,-e,fake_entry" -o "$out\owner_sitting_fake_game.exe"
if ($LASTEXITCODE -ne 0) { throw 'Sitting kit stand-in game build failed' }
}
# Delivery (I4): the loader (winmm.dll), the installer (smt_install.exe) that carries it and the DLL, and
# their tests. The loader and the installer embed VERSION; the loader starts only a DLL of the same version.
$versionDefine = "-DSMT_VERSION=$version"
$loaderDefines = @($versionDefine)
if ($Stable) { $loaderDefines += '-DSMT_STABLE=1' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -shared @loaderDefines -I "$projectRoot\src" "$projectRoot\src\loader\winmm_proxy.cpp" "$projectRoot\src\settings_file.cpp" "$projectRoot\src\loader\winmm.def" -o "$out\winmm.dll"
if ($LASTEXITCODE -ne 0) { throw 'Loader build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -shared $versionDefine -DSMT_STABLE=1 -I "$projectRoot\src" "$projectRoot\src\loader\winmm_proxy.cpp" "$projectRoot\src\settings_file.cpp" "$projectRoot\src\loader\winmm.def" -o "$out\winmm_stable.dll"
if ($LASTEXITCODE -ne 0) { throw 'Stable loader build failed' }
$installerPayload = Join-Path $out 'installer_payload.rc'
$versionParts = ($version.Split('.') + @('0','0')) | Select-Object -First 4
@(
    "SMT_LOADER RCDATA `"$($out.Replace('\','/'))/winmm.dll`""
    "SMT_EXTENSION RCDATA `"$($out.Replace('\','/'))/stellaris_mt.dll`""
    "1 VERSIONINFO FILEVERSION $($versionParts -join ',') PRODUCTVERSION $($versionParts -join ',')"
    'BEGIN BLOCK "StringFileInfo" BEGIN BLOCK "040904b0" BEGIN'
    "VALUE `"ProductName`", `"Stellaris Multithreading`" VALUE `"FileDescription`", `"Stellaris Multithreading installer`""
    "VALUE `"ProductVersion`", `"$version`" VALUE `"FileVersion`", `"$version`""
    'END END BLOCK "VarFileInfo" BEGIN VALUE "Translation", 0x409, 1200 END END'
) | Set-Content -LiteralPath $installerPayload -Encoding ascii
& (Join-Path $Toolchain 'bin\x86_64-w64-mingw32-windres.exe') $installerPayload -O coff -o "$out\installer_payload.res.o"
if ($LASTEXITCODE -ne 0) { throw 'Installer payload build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -municode $versionDefine -I "$projectRoot\src" "$projectRoot\src\installer\installer_main.cpp" "$projectRoot\src\installer\install.cpp" "$projectRoot\src\settings_file.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" "$out\installer_payload.res.o" -lbcrypt -lshell32 -lole32 -luuid -o "$out\smt_install.exe"
if ($LASTEXITCODE -ne 0) { throw 'Installer build failed' }
if (-not $ReleaseOnly) {  # tests and tools, not shipped
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\installer_test.cpp" "$projectRoot\src\installer\install.cpp" "$projectRoot\src\settings_file.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\installer_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Installer test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\settings_file_test.cpp" "$projectRoot\src\settings_file.cpp" -o "$out\settings_file_test.exe"
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\log_rotation_test.cpp" "$projectRoot\src\dll_files.cpp" -o "$out\log_rotation_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'log_rotation_test build failed.' }
if ($LASTEXITCODE -ne 0) { throw 'Settings file test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\multiplayer_latch_test.cpp" "$projectRoot\src\multiplayer_latch.cpp" -o "$out\multiplayer_latch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Multiplayer latch test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -shared $versionDefine -I "$projectRoot\src" "$projectRoot\tests\loader_fake_extension.cpp" "$projectRoot\src\dll_files.cpp" -o "$out\loader_fake_extension.dll"
if ($LASTEXITCODE -ne 0) { throw 'Loader stand-in extension build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -municode "$projectRoot\tests\loader_host.cpp" -lwinmm -o "$out\loader_host.exe"
if ($LASTEXITCODE -ne 0) { throw 'Loader stand-in game build failed' }
# The stand-in that starts like the game (I10): no C runtime, Microsoft's start-up shape, a heap only after its
# runtime start. Then the start finder on the real game's start-up bytes.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -nostartfiles "-Wl,-e,msvc_entry" "$projectRoot\tests\loader_msvc_host.cpp" -lwinmm -lkernel32 -o "$out\loader_msvc_host.exe"
if ($LASTEXITCODE -ne 0) { throw 'Loader MSVC-shaped stand-in game build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\game_start_test.cpp" -o "$out\game_start_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Game start test build failed' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -municode $versionDefine -I "$projectRoot\src" "$projectRoot\tests\loader_test.cpp" -o "$out\loader_test.exe"
# Thread stacks: the built loader and extension let a thread with a small stack reservation start.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -municode "$projectRoot\tests\thread_stack_test.cpp" -o "$out\thread_stack_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'thread_stack_test build failed.' }
# The race guards' 30-day report.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\guard_report_test.cpp" "$projectRoot\src\guard_report.cpp" -o "$out\guard_report_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'guard_report_test build failed.' }
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\feature_activity_test.cpp" "$projectRoot\src\feature_activity.cpp" -o "$out\feature_activity_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'feature_activity_test build failed.' }
if ($LASTEXITCODE -ne 0) { throw 'Loader test build failed' }
}
# The release defaults (I2): smt_settings writes the stellaris_mt.ini the loader reads, for the newest supported build,
# from release_defaults.hpp, the same function `smt_inject ... defaults` uses. FEATURES.md lists every bit.
& $compiler --target=x86_64-w64-mingw32 @reproducible @reproducibleLink -std=c++20 -O2 -g -Wall -Wextra -static $versionDefine -I "$projectRoot\src" "$projectRoot\src\settings_main.cpp" "$projectRoot\src\settings_file.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\smt_settings.exe"
if ($LASTEXITCODE -ne 0) { throw 'Settings writer build failed' }
& "$out\smt_settings.exe" $ReleaseBuildId "$out\stellaris_mt.ini"
if ($LASTEXITCODE -ne 0) { throw "Release settings for $ReleaseBuildId could not be written" }
