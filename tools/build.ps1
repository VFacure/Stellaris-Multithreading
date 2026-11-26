param(
    [string]$Toolchain = "$PSScriptRoot\..\.tools\llvm-mingw-20260826-ucrt-x86_64",
    # Every binary and object goes here. A separate folder leaves a build under live test untouched.
    [string]$OutputDirectory = "$PSScriptRoot\..\build"
)
$ErrorActionPreference = 'Stop'
$projectRoot = (Resolve-Path -LiteralPath "$PSScriptRoot\..").Path
$compiler = Join-Path $Toolchain 'bin\clang++.exe'
if (-not (Test-Path -LiteralPath $compiler)) { throw 'Portable LLVM-MinGW toolchain is missing.' }
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$out = (Resolve-Path -LiteralPath $OutputDirectory).Path
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -municode "$projectRoot\src\sampler.cpp" -ldbghelp -o "$out\smt_sample.exe"
if ($LASTEXITCODE -ne 0) { throw 'Sampler build failed' }
$cCompiler = Join-Path $Toolchain 'bin\clang.exe'
$minhook = Join-Path $projectRoot 'third_party\minhook-1.3.4'
$objects = @()
foreach ($source in @('buffer.c','hook.c','trampoline.c','hde\hde64.c')) {
    $object = Join-Path $out ((Split-Path $source -Leaf) + '.o')
    & $cCompiler --target=x86_64-w64-mingw32 -O2 -c "$minhook\src\$source" -o $object
    if ($LASTEXITCODE -ne 0) { throw "MinHook build failed: $source" }
    $objects += $object
}
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\kernels_test.cpp" "$projectRoot\src\kernels.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\kernels_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Kernel test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -shared -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\src\extension.cpp" "$projectRoot\src\fleet_trace.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\define_tuning.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\weekly_jobs.cpp" "$projectRoot\src\research_cadence.cpp" "$projectRoot\src\save_writer.cpp" "$projectRoot\src\pop_jobs_single_pass.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\render_cap.cpp" "$projectRoot\src\fleet_power_cache.cpp" "$projectRoot\src\fleet_upgrade_cache.cpp" "$projectRoot\src\gui_cache.cpp" "$projectRoot\src\combat_skip_empty.cpp" "$projectRoot\src\mega_afford_cache.cpp" "$projectRoot\src\tick_batch.cpp" "$projectRoot\src\kernels.cpp" "$projectRoot\src\economic_batch.cpp" "$projectRoot\src\resource_scale.cpp" "$projectRoot\src\task_context.cpp" "$projectRoot\src\modifier_scratch.cpp" "$projectRoot\src\task_trace.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\stellaris_mt.dll"
if ($LASTEXITCODE -ne 0) { throw 'Extension build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -municode -I "$projectRoot\src" "$projectRoot\tests\guard_test.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\guard_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Guard test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\adapter_test.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\adapter_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Adapter test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -municode -I "$projectRoot\src" "$projectRoot\src\inject_main.cpp" "$projectRoot\src\inject.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\smt_inject.exe"
if ($LASTEXITCODE -ne 0) { throw 'Injector build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -Wall -Wextra -static -municode "$projectRoot\tests\injection_fixture.cpp" -o "$out\smt_injection_fixture.exe"
if ($LASTEXITCODE -ne 0) { throw 'Injection fixture build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -Wall -Wextra -static -shared "$projectRoot\tests\injection_payload.cpp" -o "$out\smt_injection_payload.dll"
if ($LASTEXITCODE -ne 0) { throw 'Injection payload build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -Wall -Wextra -static -municode -I "$projectRoot\src" "$projectRoot\tests\injection_test.cpp" "$projectRoot\src\inject.cpp" -o "$out\injection_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Injection test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\economic_batch_test.cpp" "$projectRoot\src\economic_batch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\economic_batch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Economic batch test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\resource_scale_test.cpp" "$projectRoot\src\resource_scale.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\resource_scale_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Resource scale test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\task_context_test.cpp" "$projectRoot\src\task_context.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\task_context_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Task-context test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\task_trace_test.cpp" "$projectRoot\src\task_trace.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\task_trace_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Task trace test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\modifier_scratch_test.cpp" "$projectRoot\src\modifier_scratch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\modifier_scratch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Modifier scratch test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\define_tuning_test.cpp" "$projectRoot\src\define_tuning.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\define_tuning_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Define tuning test build failed' }
# Weekly AI (Melchior): the planner gate against the engine's date helpers, and its ten-week behaviour.
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\weekly_ai_test.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\weekly_ai_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Weekly AI test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\weekly_jobs_test.cpp" "$projectRoot\src\weekly_jobs.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\weekly_jobs_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Weekly jobs test build failed' }
# Research cadence (Caspar): the research modifier hook over a model galaxy with the reviewed layout.
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\research_cadence_test.cpp" "$projectRoot\src\research_cadence.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\research_cadence_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Research cadence test build failed' }
# Parallel line (Caspar): multiplayer guard against the engine's own evaluator, and the guarded worker pool.
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\parallel_guard_test.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\parallel_guard_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Parallel guard test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\parallel_pool_test.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" -o "$out\parallel_pool_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Parallel pool test build failed' }
# Country split (Caspar): per-country random streams against the engine generator, and the split on model countries.
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\country_rng_test.cpp" "$projectRoot\src\country_rng.cpp" -o "$out\country_rng_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Country random-stream test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\country_split_test.cpp" "$projectRoot\src\country_split.cpp" "$projectRoot\src\country_rng.cpp" "$projectRoot\src\parallel_pool.cpp" "$projectRoot\src\parallel_guard.cpp" -o "$out\country_split_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Country split test build failed' }
# Fleet line (Balthazar): fleet and ship kernel observation (feature fleet_trace).
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\fleet_trace_test.cpp" "$projectRoot\src\fleet_trace.cpp" "$projectRoot\src\task_trace.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\fleet_trace_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Fleet trace test build failed' }
# Fleet line (Balthazar): reviewed in-place code patches (features fleet_parallel_grain and combat_no_copy).
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" "$projectRoot\tests\code_patch_test.cpp" "$projectRoot\src\code_patch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" -lbcrypt -o "$out\code_patch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Code patch test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\render_cap_test.cpp" "$projectRoot\src\render_cap.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\render_cap_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Render cap test build failed' }
# Combat skip-empty (Melchior): the engine's combat map insert, relocated, behind the production hook.
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\combat_skip_empty_test.cpp" "$projectRoot\src\combat_skip_empty.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\combat_skip_empty_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Combat skip-empty test build failed' }
# Megastructure affordability cache (Melchior): the engine's CanAfford, relocated, behind the production hooks.
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\mega_afford_cache_test.cpp" "$projectRoot\src\mega_afford_cache.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\mega_afford_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Megastructure affordability test build failed' }
# Tick batching (Melchior): the engine's CheckTick, relocated, behind the production hook.
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\tick_batch_test.cpp" "$projectRoot\src\tick_batch.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\tick_batch_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Tick batching test build failed' }
# Fleet line (Balthazar): the GUI's fleet power answers kept per fleet (feature fleet_power_cache).
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\fleet_power_cache_test.cpp" "$projectRoot\src\fleet_power_cache.cpp" "$projectRoot\src\gui_cache.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\fleet_power_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Fleet power cache test build failed' }
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\fleet_upgrade_cache_test.cpp" "$projectRoot\src\fleet_upgrade_cache.cpp" "$projectRoot\src\gui_cache.cpp" "$projectRoot\src\weekly_ai.cpp" "$projectRoot\src\parallel_guard.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\fleet_upgrade_cache_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Fleet upgrade cache test build failed' }
# Fast save writer (Caspar): the engine's writer routines, plain and behind the hooks (feature save_fast_writer).
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\save_writer_test.cpp" "$projectRoot\src\save_writer.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\save_writer_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Save writer test build failed' }
# Single pop-job pass (Caspar): the engine's daily caller around a stand-in job routine (feature pop_jobs_single_pass).
& $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\pop_jobs_single_pass_test.cpp" "$projectRoot\src\pop_jobs_single_pass.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o "$out\pop_jobs_single_pass_test.exe"
if ($LASTEXITCODE -ne 0) { throw 'Single pop-job pass test build failed' }
