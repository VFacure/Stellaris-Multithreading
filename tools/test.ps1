param(
    [string]$BuildId = '4_4_6_bc451c72',
    [string]$FixtureDirectory = "$PSScriptRoot\..\research\private",
    [string]$ReportPath = "$PSScriptRoot\..\research\validation.json",
    # The folder tools\build.ps1 -OutputDirectory wrote; its DLL is the one the report names.
    [string]$BuildDirectory = "$PSScriptRoot\..\build",
    # The project's testing policy: skip the owned-process injection test while Defender quarantines its
    # test payload. The report records the test as skipped, not passed.
    [switch]$SkipInjectionTest
)
$ErrorActionPreference = 'Stop'
# The fixture tests name engine addresses as 4.6.0 has them; on a later build tests/relocated_routine.hpp finds each one's
# place through tests/ported_addresses.generated.hpp, keyed by this build id.
$env:SMT_TEST_BUILD = $BuildId
# The loader's warning when the extension stays off goes to this file in the suites, never to a window (winmm_proxy.cpp).
$env:SMT_WARNING_FILE = Join-Path ([IO.Path]::GetTempPath()) "smt_suite_warnings_$PID.txt"
$projectRoot = (Resolve-Path -LiteralPath "$PSScriptRoot\..").Path
$out = (Resolve-Path -LiteralPath $BuildDirectory).Path
# The reviewed manifest decides which feature tests apply to this build.
$manifest = Get-Content -LiteralPath "$projectRoot\research\builds\$BuildId\manifest.json" -Raw | ConvertFrom-Json
$qualifiedStates = @('contract reviewed','standalone passed','runtime passed','performance accepted')
$results = @()
$report = [ordered]@{
    timestamp_utc=[DateTime]::UtcNow.ToString('o')
    status='running'
    build_id=$BuildId
    game_label=$manifest.game_label
    game_launched=$false
    build_directory=$out.Substring($projectRoot.Length).TrimStart('\')
    dll_sha256=$null
    source_hashes_at_test_time=@()
    tests=@()
    error=$null
    limits='Standalone fixtures of the named build only. No Stellaris injection, actual game TLS, authoritative economic arithmetic, exception-path qualification, save validation, or late-game performance qualification. Source hashes identify files at test time, not build provenance.'
}
function Save-Report {
    $script:report.tests=$script:results
    $script:report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $ReportPath -Encoding utf8
}
function File-Evidence([string]$Path) {
    [ordered]@{file=[IO.Path]::GetFileName($Path); sha256=(Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()}
}
function Invoke-RecordedTest([string]$Name, [string]$Executable, [string[]]$Arguments, [string]$Feature = '') {
    $entry=[ordered]@{name=$Name; feature=$Feature; status='running'; exit_code=$null; executable=$null; inputs=@(); output=''}
    $script:results += $entry
    Save-Report
    if ($Feature) {
        $state = $script:manifest.features.$Feature.state
        if ($state -notin $script:qualifiedStates) {
            $entry.status='not applicable'
            $entry.output="Feature $Feature is '$state' for $($script:BuildId); its fixture is not extracted and nothing is tested."
            Write-Output $entry.output
            Save-Report
            return
        }
    }
    try {
        $entry.executable=File-Evidence $Executable
        # A folder argument (a build directory the test reads) is recorded by name; files by hash.
        $entry.inputs=@($Arguments | Where-Object { $_ -ne $script:BuildId } | ForEach-Object {
            if ($_ -like '--*') { [ordered]@{argument=$_} }
            elseif (Test-Path -LiteralPath $_ -PathType Container) { [ordered]@{folder=[IO.Path]::GetFileName($_.TrimEnd('\'))} } else { File-Evidence $_ }
        })
        $output = & $Executable @Arguments 2>&1 | Out-String
        $code = $LASTEXITCODE
        $entry.exit_code=$code
        $entry.output=$output.Trim()
        Write-Output $entry.output
        if ($code -ne 0) { throw "Test failed: $Name (exit $code)" }
        $entry.status='passed'
    } catch {
        $entry.status='failed'
        $entry.error=$_.Exception.Message
        throw
    } finally {
        Save-Report
    }
}
# Invalidate the previous report before invoking any executable. An interrupted
# run stays 'running'; a caught failure becomes 'failed', never stale 'passed'.
Save-Report
try {
    $report.dll_sha256=(File-Evidence "$out\stellaris_mt.dll").sha256
    $report.source_hashes_at_test_time=@(
        Get-ChildItem -LiteralPath "$projectRoot\src","$projectRoot\tests","$projectRoot\tools" -File |
            Where-Object { $_.Extension -in '.cpp','.hpp','.ps1','.py' } |
            Sort-Object FullName | ForEach-Object {
                [ordered]@{file=$_.FullName.Substring($projectRoot.Length+1).Replace('\','/'); sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
            }
    )
    Invoke-RecordedTest 'build adapter table' "$out\adapter_test.exe" @()
    # The subsystem clock's phase map: fixture from tools\phase_map.py --fixture.
    Invoke-RecordedTest 'phase map: every phase routine and call site matches this build' "$out\phase_map_test.exe" @($BuildId, "$FixtureDirectory\phase_map.bin")
    Invoke-RecordedTest 'phase clock install, through the real detour library on the phase routines of this build: every phase with a span place armed, also with every feature that writes inside a phase routine on, a byte not ours still leaves its phase out, game days close through tick, a changed tick declines and leaves nothing' "$out\phase_clock_install_test.exe" @($BuildId, "$FixtureDirectory\phase_map.bin") 'phase_clock'
    Invoke-RecordedTest 'isolated native byte/string kernels' "$out\kernels_test.exe" @($BuildId, "$FixtureDirectory\kernels.bin") 'string_equal'
    Invoke-RecordedTest 'DLL build guards' "$out\guard_test.exe" @("$out\stellaris_mt.dll")
# Stack audit: every frame, stack probe and thread stack of the built winmm.dll and stellaris_mt.dll against its limit
# (tools\stack_audit.py, tests\stack_audit_allowlist.json).
Invoke-RecordedTest 'stack audit: no frame over 64 KB on game-thread code (256 KB at start-up), no unbounded stack probe, no thread under 256 KB' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_stack_audit.py",$out)
    if ($SkipInjectionTest) {
        $script:results += [ordered]@{name='owned-process injection'; feature=''; status='skipped'; exit_code=$null; executable=$null; inputs=@();
                                      output="Skipped by the project\'s order (the project's testing policy): Defender quarantines the test payload."}
        Save-Report
    } else {
        Invoke-RecordedTest 'owned-process injection' "$out\injection_test.exe" @("$out\smt_injection_fixture.exe", "$out\smt_injection_payload.dll")
    }
    Invoke-RecordedTest 'economic outer-loop model' "$out\economic_batch_test.exe" @($BuildId, "$FixtureDirectory\economic_kernel.bin") 'economic_batch'
    Invoke-RecordedTest 'native resource fixed-point scaling' "$out\resource_scale_test.exe" @($BuildId, "$FixtureDirectory\resource_scale_kernel.bin") 'resource_scale'
    Invoke-RecordedTest 'task-context lookup and initializer model' "$out\task_context_test.exe" @($BuildId, "$FixtureDirectory\task_context_kernel.bin") 'task_context'
    Invoke-RecordedTest 'modifier scratch cache and original miss-path model' "$out\modifier_scratch_test.exe" @($BuildId, "$FixtureDirectory\modifier_scratch_kernel.bin") 'modifier_scratch'
    Invoke-RecordedTest 'native task observation' "$out\task_trace_test.exe" @($BuildId, "$FixtureDirectory\trace_entries.bin") 'task_trace'
    Invoke-RecordedTest 'define tuning: vanilla-only writes, reviewed thunks and readers, reader hooks' "$out\define_tuning_test.exe" @($BuildId, "$FixtureDirectory\define_tuning.bin") 'define_tuning'
    # Weekly AI: fixture from tools\extract_weekly_ai_fixtures.py.
    Invoke-RecordedTest 'weekly AI: engine date helpers and is_at_war, human and at-war daily, AI on its weekday, refusal paths' "$out\weekly_ai_test.exe" @($BuildId, "$FixtureDirectory\weekly_ai_dates.bin", "$FixtureDirectory\weekly_ai_at_war.bin") 'weekly_ai'
    Invoke-RecordedTest 'weekly jobs: engine job pass and host resolver, AI colonies on their weekday, refusal paths' "$out\weekly_jobs_test.exe" @($BuildId, "$FixtureDirectory\weekly_jobs.bin") 'weekly_jobs'
    # Research cadence: no fixture; the engine routine's contract is checked by tools\verify_research_cadence.py.
    Invoke-RecordedTest 'research cadence: human and at-war every time, AI on its weekday from kept values, refusal paths, nothing reused at the monthly research day' "$out\research_cadence_test.exe" @($BuildId) 'research_cadence'
    # Country write watch: no fixture; the engine's candidates are checked by tools\country_write_watch.py. The test
    # runs the write-only mode itself and the mode with reads in a child process, because a process binds the watch once.
    Invoke-RecordedTest 'country write watch: accesses to other countries and watched globals logged and let through, pages restored, with and without reads' "$out\country_write_watch_test.exe" @($BuildId) 'country_write_watch'
    # Safety net and research split (A6): model countries and a model galaxy; no fixture.
    Invoke-RecordedTest 'safety net: fenced runs kept or discarded and run serially, results equal the serial run, threads beside the pass wait' "$out\country_safety_net_test.exe" @() 'research_split'
    Invoke-RecordedTest 'research split: on the monthly research day only, every AI empire computed ahead on the net, lazy writers serial, humans and tooltips on the engine path, no pass in multiplayer' "$out\research_split_test.exe" @($BuildId) 'research_split'
    # The net's sub-page fence and the country pieces on the split enablers (A7 option 1): models; no fixture.
    Invoke-RecordedTest 'safety net owners: objects smaller than a page, each owned by one run, discarded own writes put back, results equal the serial run' "$out\safety_net_owner_test.exe" @() 'research_split'
    Invoke-RecordedTest 'country pieces: each AI empire piece runs ahead once a day with its own null messages, posts replayed in country order, streams, no pass in multiplayer' "$out\country_pieces_test.exe" @($BuildId) 'piece_diplomacy'
    Invoke-RecordedTest 'ships monthly: each fleet on the net as its run own range, cross-fleet writers serial, each call once a month, no pass in multiplayer' "$out\ships_monthly_test.exe" @($BuildId) 'ships_monthly'
    # Multiplayer guard: only a build whose manifest has the guard routine; its fixture comes from tools\extract_parallel_fixtures.py.
    if ($manifest.routines.PSObject.Properties.Name -contains 'multiplayer_flag') {
        Invoke-RecordedTest 'multiplayer guard against the engine is_multiplayer evaluator' "$out\parallel_guard_test.exe" @($BuildId, "$FixtureDirectory\multiplayer_flag.bin")
        # Country split: the engine's random entry, from the same extractor.
        Invoke-RecordedTest 'per-country random streams against the engine generator' "$out\country_rng_test.exe" @("$FixtureDirectory\country_random.bin")
    }
    # Fleet line: fixture from tools\fleet_kernels.py --fixture.
    Invoke-RecordedTest 'fleet and ship kernel observation' "$out\fleet_trace_test.exe" @($BuildId, "$FixtureDirectory\fleet_kernels.bin") 'fleet_trace'
    # Code patches: fixture from tools\code_patches.py --fixture; one test covers both patch features.
    Invoke-RecordedTest 'code patches: fleet chunk clamp and combat participants copy, on the engine routines' "$out\code_patch_test.exe" @($BuildId, "$FixtureDirectory\code_patches.bin") 'combat_no_copy'
    # AI code patches: fixture from tools\ai_code_patches.py --fixture.
    Invoke-RecordedTest 'AI code patches: war distance malus and monthly survey blacklist, on the engine windows' "$out\ai_code_patches_test.exe" @($BuildId, "$FixtureDirectory\ai_code_patches.bin") 'ai_war_distance'
    # Mid-routine hooks: no fixture; the framework runs on a routine of its own.
    Invoke-RecordedTest 'mid-routine hooks: registers, flags, xmm and rsp at the site, continuations, unwind, concurrent writes' "$out\mid_hook_test.exe" @()
    # AI planner counters and C6: fixture from tools\ai_cadence.py --fixture.
    Invoke-RecordedTest 'AI cadence: the engine planner counters keep their days under the weekly gate; unmet empires plan monthly' "$out\ai_cadence_test.exe" @($BuildId, "$FixtureDirectory\ai_cadence.bin") 'ai_unmet_monthly'
    # AI fixes on mid-routine hooks: fixture from tools\ai_mid_fixes.py --fixture.
    Invoke-RecordedTest 'AI mid-routine fixes: idle colony ships, idle construction ships, boss threat floor, on the engine routines' "$out\ai_mid_fixes_test.exe" @($BuildId, "$FixtureDirectory\ai_mid_fixes.bin") 'ai_colony_ships'
    # The AI build plan pair: fixture from tools\ai_build_plan.py --fixture.
    Invoke-RecordedTest 'AI build plan: keep the plan through the month, pass over items the walk cannot order, on the engine walk' "$out\ai_build_plan_test.exe" @($BuildId, "$FixtureDirectory\ai_build_plan.bin") 'ai_build_plan_keep'
    # The numeric fixes (second word): fixture from tools\numeric_fixes.py --fixture.
    Invoke-RecordedTest 'Numeric fixes: AddResource keeps whole units in 64 bits, on the engine windows' "$out\numeric_fixes_test.exe" @($BuildId, "$FixtureDirectory\numeric_fixes.bin") 'numeric_resource_amount'
    # The pulse spread (C7, second word): fixture from tools\pulse_spread.py --fixture.
    Invoke-RecordedTest 'Pulse spread: AI monthly and yearly country pulses on their own day, behind the engine call sites' "$out\pulse_spread_test.exe" @($BuildId, "$FixtureDirectory\pulse_spread.bin") 'pulse_spread'
    # The AI threat day cache (C8, second word): fixture from tools\threat_cache.py --fixture.
    Invoke-RecordedTest 'AI threat day cache: the threat sum kept per day for AI call sites, on the engine routine' "$out\threat_cache_test.exe" @($BuildId, "$FixtureDirectory\threat_cache.bin") 'ai_threat_day_cache'
    # AI decisions weekly (second word): fixture from tools\ai_decisions_weekly.py --fixture.
    Invoke-RecordedTest 'AI decisions weekly: an AI weighs its decisions on its planning days, at war too; the engine getter and planner bytes' "$out\ai_decisions_weekly_test.exe" @($BuildId, "$FixtureDirectory\ai_decisions_weekly.bin") 'ai_decisions_weekly'
    # Coalesced modifier recalculation (C4): the cascade gate's fixture, from tools\modifier_cascade_gate.py.
    Invoke-RecordedTest 'modifier coalesce: AI country nodes rebuilt once a day by the gate, children at most a day behind' "$out\modifier_coalesce_test.exe" @($BuildId, "$FixtureDirectory\modifier_cascade_gate.bin") 'modifier_coalesce'
    # Render cap: fixture from tools\render_cap.py --fixture.
    Invoke-RecordedTest 'render cap: the engine RenderFrame behind the cap, paused, running and resumed' "$out\render_cap_test.exe" @($BuildId, "$FixtureDirectory\render_cap.bin") 'render_cap'
    # Combat skip-empty: fixture from tools\combat_skip_empty.py --fixture.
    Invoke-RecordedTest 'combat skip-empty: the engine combat map insert, plain and hooked, over random ticks' "$out\combat_skip_empty_test.exe" @($BuildId, "$FixtureDirectory\combat_skip_empty.bin") 'combat_skip_empty'
    # Megastructure affordability cache: fixture from tools\mega_afford_cache.py --fixture.
    Invoke-RecordedTest 'megastructure affordability: the engine CanAfford behind the per-search cache, two threads' "$out\mega_afford_cache_test.exe" @($BuildId, "$FixtureDirectory\mega_afford_cache.bin") 'mega_afford_cache'
    # Tick batching: fixture from tools\tick_batch.py --fixture.
    Invoke-RecordedTest 'tick batching: the engine CheckTick, plain and hooked, at every speed' "$out\tick_batch_test.exe" @($BuildId, "$FixtureDirectory\tick_batch.bin") 'tick_batch'
    # Spam guard: fixture from tools\spam_guard.py --fixture (the engine ethics repair and its recount).
    Invoke-RecordedTest 'spam guard: heavy valid use never trips, spam is cut to its budget then lifted by an input change, a goal or a load; the engine ethics repair unchanged when it converges, cut after 64 passes when it spins' "$out\spam_guard_test.exe" @($BuildId, "$FixtureDirectory\spam_guard.bin") 'spam_guard'
    # Script watch: synthetic events, the report, the mod index and the overhead; the engine routines are proven by
    # tools\script_watch.py on each build (manifest check).
    Invoke-RecordedTest 'script watch: per-event runs and self time, the report every 30 game days by time and by runs with the mod of each event, a load restarting the window, the overhead, the mod index and the profiler fixture owners' "$out\script_watch_test.exe" @("$out", "$projectRoot\profiler\tests\fixtures\mods") 'script_watch'
    # The script watch's sampled section: marks, the 1 ms sampler thread and its shares, the cost of one mark.
    Invoke-RecordedTest 'script sampler: marks nest and restore, ticks land on the innermost object, the sampler thread gives the right shares and stops, one mark is cheap' "$out\script_sampler_test.exe" @() 'script_watch'
    # The sampled section against the Windows heap: 13 threads marking and freeing script objects, reports every day, the heap validated every 20 ms.
    Invoke-RecordedTest 'script sampler stress: marks, the 1 ms sampler and daily reports from 13 threads leave the Windows heap valid' "$out\script_sampler_stress_test.exe" @() 'script_watch'
    $env:SMT_STRESS_FREE = '1'
    Invoke-RecordedTest 'script sampler stress, objects freed after use: the report reads no freed name unguarded and the heap stays valid' "$out\script_sampler_stress_test.exe" @() 'script_watch'
    Remove-Item Env:SMT_STRESS_FREE
    # Map end guard: fixture from tools\map_end_guard.py --fixture (the engine's merge task).
    Invoke-RecordedTest 'map end guard: the engine merge task on healthy sets, a set with no end marker faulting unguarded (the new-game crash) and merging exactly its ids through the guard' "$out\map_end_guard_test.exe" @($BuildId, "$FixtureDirectory\map_end_guard.bin") 'map_end_guard'
    # Texture read-ahead: fixture from tools\asset_read_ahead.py --fixture (the texture load and the file calls).
    Invoke-RecordedTest 'texture read-ahead: the routines hold their bytes; the list parsed, deduplicated and capped; each file opened, measured through the PhysFS io, read whole and closed with the holder of the engine; missing, empty, too large and stopped cases' "$out\asset_read_ahead_test.exe" @($BuildId, "$FixtureDirectory\asset_read_ahead.bin") 'asset_read_ahead'
    # Exact square root: fixture from tools\isqrt_sites.py --fixture (every routine holding a square root loop).
    Invoke-RecordedTest 'exact square root: every square root loop of the build run at its own address against its thunk, every register and flag equal; the thunk exact below 2^24, on 10^8 random values and the edges; loop against thunk timed' "$out\isqrt_exact_test.exe" @($BuildId, "$FixtureDirectory\isqrt_exact.bin") 'isqrt_exact'
    # Combat capture: the diagnostic's trap, call emulation and write watch on generated code (all five site forms).
    Invoke-RecordedTest 'combat capture: five call site forms trap only inside the step, reach their targets and are logged; watched writes land and are logged' "$out\combat_capture_test.exe" @() 'combat_capture'
    # Modifier value lookups: both engine routines, plain and hooked, over random and mutated containers (modifier_scan.bin).
    Invoke-RecordedTest 'modifier scan: both engine modifier lookups, plain and hooked, equal over random, duplicate, absent, mapped and capped ids and mutated containers' "$out\modifier_scan_test.exe" @($BuildId, "$FixtureDirectory\modifier_scan.bin") 'modifier_scan'
    # Spam guard retry loops: fixture from tools\spam_loops.py --fixture (the engine's four control runs and their routines).
    Invoke-RecordedTest 'spam guard retry loops: ten calls that run out trip a call site, cut to 2 tries through the engine''s exhaustion branch, lifted by a goal or a load; cut = off only observes; the engine''s four runs hooked equal plain' "$out\spam_loops_test.exe" @($BuildId, "$FixtureDirectory\spam_loops.bin") 'spam_guard'
    # Fleet ceiling: fixture from tools\fleet_ceiling.py --fixture (the queue command's execute and the buildable type functions).
    Invoke-RecordedTest 'fleet ceiling: under 4,000 naval capacity every ship order reaches the queue of the engine; at 4,000 or more military ship orders are refused before they are queued or paid, civilian and other buildables pass, existing ships untouched' "$out\fleet_ceiling_test.exe" @($BuildId, "$FixtureDirectory\fleet_ceiling.bin") 'fleet_ceiling'
    # Resource table memo: fixture from tools\resource_table_memo.py --fixture.
    Invoke-RecordedTest 'resource table memo: the engine modifier steps behind the hooks, every repeat answered from memory equal to the engine, a script rule or another call site runs the engine' "$out\resource_table_memo_test.exe" @($BuildId, "$FixtureDirectory\resource_table_memo.bin") 'resource_table_memo'
    # mimalloc heap: fixture from tools\heap_swap.py --fixture.
    Invoke-RecordedTest 'mimalloc heap: the engine C runtime heap routines behind the hooks, old and new blocks, threads' "$out\heap_swap_test.exe" @($BuildId, "$FixtureDirectory\heap_swap.bin") 'mimalloc_heap'
    # The engine's shared scripted trigger instances under one lock: a model of the load race, both ways.
    Invoke-RecordedTest 'mimalloc heap: shared trigger instances built on several threads wait for each other' "$out\instance_lock_test.exe" @() 'mimalloc_heap'
    # Crash evidence: the dump is a complete minidump, and a held lock cannot freeze the process while it writes.
    Invoke-RecordedTest 'crash evidence: a complete minidump, written without freezing the process' "$out\crash_dump_test.exe" @()
    # Freed-block guard: the diagnostic for the modded load crash, through the production heap hooks.
    Invoke-RecordedTest 'freed-block guard: stores into freed blocks and past block ends caught and logged, threads' "$out\block_guard_test.exe" @() 'freed_block_guard'
    # The engine's deferred modifier links: the link pass stores into live objects without the fix, into none with it.
    Invoke-RecordedTest 'mimalloc heap: the link pass stores through no link of a destroyed value, threads' "$out\modifier_links_test.exe" @() 'mimalloc_heap'
    # Fleet power cache: fixture from tools\fleet_power_cache.py --fixture.
    Invoke-RecordedTest 'fleet power cache: the engine CalcMilitaryPower behind the GUI-site cache, differential' "$out\fleet_power_cache_test.exe" @($BuildId, "$FixtureDirectory\fleet_power_cache.bin") 'fleet_power_cache'
    Invoke-RecordedTest 'fleet upgrade cache: the upgrade button answer with the engine CString append, differential' "$out\fleet_upgrade_cache_test.exe" @($BuildId, "$FixtureDirectory\fleet_upgrade_cache.bin") 'fleet_upgrade_cache'
    Invoke-RecordedTest 'fleet reinforce throttle: the fleet manager expensive pass at most once a second' "$out\fleet_reinforce_throttle_test.exe" @($BuildId, "$FixtureDirectory\fleet_reinforce_throttle.bin") 'fleet_reinforce_throttle'
    Invoke-RecordedTest 'tooltip cache: the engine CString assign and reset behind the redirected provider calls, differential' "$out\tooltip_cache_test.exe" @($BuildId, "$FixtureDirectory\tooltip_cache.bin") 'tooltip_cache'
    Invoke-RecordedTest 'cursor path cache: the cursor and hover indicator CalcCanMoveTo answers, differential' "$out\cursor_path_cache_test.exe" @($BuildId, "$FixtureDirectory\cursor_path_cache.bin") 'cursor_path_cache'
    Invoke-RecordedTest 'ship daily: the engine per-ship update, experience and regen, plain and hooked, differential' "$out\ship_daily_test.exe" @($BuildId, "$FixtureDirectory\ship_daily.bin") 'ship_exp_idle'
    Invoke-RecordedTest 'fleet hibernation: idle AI ships skip their daily update and repair on off days, every wake condition, engine bytes and call site' "$out\fleet_hibernate_test.exe" @($BuildId, "$FixtureDirectory\fleet_hibernate.bin") 'fleet_hibernate'
    # War fronts: no fixture; the weekly gates' war test over a world of empires, fleets and systems.
    Invoke-RecordedTest 'war fronts: an AI empire at war stays daily while it fights or meets another empire at war, and for 30 days after; with no front it returns to its week, every weekly gate alike' "$out\war_front_test.exe" @($BuildId) 'war_front_cadence'
    # Fast save writer: fixture from tools\save_writer.py --fixture.
    Invoke-RecordedTest 'fast save writer: the engine writer routines, plain and hooked, over random save text' "$out\save_writer_test.exe" @($BuildId, "$FixtureDirectory\save_writer.bin") 'save_fast_writer'
    # Save sections: the save split and the save watch, over the same fixture (the engine's writer routines).
    Invoke-RecordedTest 'save split and save watch: splice, section hook path, split saves equal the serial save after a verifying save, refusals; each save section in its own window' "$out\save_sections_test.exe" @($BuildId, "$FixtureDirectory\save_writer.bin") 'save_split'
    # The world stop: no fixture; its cases run in a child process with a 60 s limit.
    Invoke-RecordedTest 'world stop: a read into a read-only page fails, and never while the world is stopped; heap and loader lock holders, the watchdog, threads started meanwhile, a thread inside a long read' "$out\world_stop_test.exe" @()
    # The game epoch: no fixture; tools\game_epoch.py checks its two routines against the executable.
    Invoke-RecordedTest 'game epoch: the load and new-game entries move it with every argument kept; a backwards day and another game state move it once' "$out\game_epoch_test.exe" @($BuildId)
    Invoke-RecordedTest 'save sections: the 71 section runs match the executable, wrong manifests caught, the save verdicts need a watched window' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_save_sections.py")
    Invoke-RecordedTest "I9 the go: step C's verdicts as sitting_go.json, only clean pieces with a window and clean save sections, untrustworthy runs switch nothing on" "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_sitting_go.py")
    # Fast save formats: fixture from tools\save_format.py --fixture.
    Invoke-RecordedTest 'fast save formats: the engine printf thunks, plain and hooked, against the C runtime' "$out\save_format_test.exe" @($BuildId, "$FixtureDirectory\save_format.bin") 'save_fast_format'
    # Modifier cascade gate: fixture from tools\modifier_cascade_gate.py --fixture.
    Invoke-RecordedTest 'modifier cascade gate: the engine rebuild and site routines, cascades only on changed content' "$out\modifier_cascade_gate_test.exe" @($BuildId, "$FixtureDirectory\modifier_cascade_gate.bin") 'modifier_cascade_gate'
    # Colony monthly batch: fixture from tools\colony_monthly_batch.py --fixture.
    Invoke-RecordedTest 'colony monthly batch: the engine rebuild, clear, invalidate and site routines, passes plain and hooked against a model' "$out\colony_batch_test.exe" @($BuildId, "$FixtureDirectory\colony_monthly_batch.bin") 'colony_monthly_batch'
    # Flag scan: fixture from tools\flag_scan.py --fixture.
    Invoke-RecordedTest 'flag scan: the engine has-flag evaluator, plain and hooked, differential' "$out\flag_scan_test.exe" @($BuildId, "$FixtureDirectory\flag_scan.bin") 'flag_simd'
    # Logistics class cache: fixture from tools\logistics_cache.py --fixture.
    Invoke-RecordedTest 'logistics class cache: the engine class routine at the pass site and elsewhere, per run, differential' "$out\logistics_cache_test.exe" @($BuildId, "$FixtureDirectory\logistics_cache.bin") 'logistics_class_cache'
    # Path cache: fixture from tools\path_cache.py --fixture.
    Invoke-RecordedTest 'path cache: the engine path request at every fleet and ETA site behind the day cache, the ETA throttle and paths kept across days (writers, live marker), differential' "$out\path_cache_test.exe" @($BuildId, "$FixtureDirectory\path_cache.bin") 'path_day_cache'
    # Galaxy map off-screen skip: fixture from tools\galaxy_offscreen.py --fixture.
    Invoke-RecordedTest 'galaxy off-screen skip: the engine system entry prepare and update over panning frames, off-screen work skipped, returns refreshed' "$out\galaxy_offscreen_test.exe" @($BuildId, "$FixtureDirectory\galaxy_offscreen.bin") 'galaxy_offscreen_skip'
    # Strike craft speed: fixture from tools\strike_craft_speed.py --fixture.
    # The same test runs strike_craft_skip, with the lookup and the distance from tools\strike_craft_skip.py --fixture.
    Invoke-RecordedTest 'strike craft speed and skip: the engine strike craft manager and update over a model world, passes behind the hooks equal the engine alone, serving after a hit, under the strict rule, engine-checked, too few craft and sabotaged; idle craft skipped at the loop head, decisions engine-checked, unproven code ending the pass' "$out\strike_craft_speed_test.exe" @($BuildId, "$FixtureDirectory\strike_craft_speed.bin", "$FixtureDirectory\strike_craft_skip.bin") 'strike_craft_speed'
    # Strike angle wrap: fixture from tools\strike_angle_wrap.py --fixture.
    Invoke-RecordedTest 'strike angle wrap: the engine angle-wrap loops and the closed form on every difference within four periods, every turn boundary, random turns and the 64-bit edges, every rax and r10 equal; the patch written and put back' "$out\strike_angle_wrap_test.exe" @($BuildId, "$FixtureDirectory\strike_angle_wrap.bin") 'strike_angle_wrap'
    # Fixed sine: fixture from tools\fixed_sine.py --fixture.
    Invoke-RecordedTest 'fixed sine: the engine sine series and the rewrite on every value within 2^21, every magnitude to 2^63 and its negative, the 64-bit edges and random values, every register, flag and result equal; the patch written, run and put back' "$out\fixed_sine_test.exe" @($BuildId, "$FixtureDirectory\fixed_sine.bin") 'fixed_sine'
    # Inline id scans: fixture from tools\inline_id_scan.py --fixture.
    Invoke-RecordedTest 'inline id scans: every inlined id search run at its own address against its thunk on arrays of 1 to 300 ids, the key first, last, repeated or absent and a start at or past the count; every register, xmm0, xmm1 and flag equal at both exits, no read at or past the count; the patches written, run and put back' "$out\inline_id_scan_test.exe" @($BuildId, "$FixtureDirectory\inline_id_scan.bin") 'inline_id_scan'
    # Hangar refill: fixture from tools\hangar_refill.py --fixture.
    Invoke-RecordedTest 'hangar refill: the engine micro update loop, per-ship step, hangar update and capacity over a model world, the passes behind the skip and the refill equal the engine alone: refilled, engine-checked, combat begun in the loop, too many hangars, a write no rule expects caught and the refill ended' "$out\hangar_refill_test.exe" @($BuildId, "$FixtureDirectory\hangar_refill.bin") 'hangar_refill'
    # Ship step skip: fixture from tools\ship_step_skip.py --fixture.
    Invoke-RecordedTest 'ship step skip: the engine micro update loop and per-ship step over a model world, passes behind the hooks equal the engine alone, skipping, engine-checked, combat beginning in the loop, too few ships and sabotaged' "$out\ship_step_skip_test.exe" @($BuildId, "$FixtureDirectory\ship_step_skip.bin") 'ship_step_skip'
    # Fleet prefetch: fixture from tools\fleet_prefetch.py --fixture.
    Invoke-RecordedTest 'fleet prefetch: the engine movement apply loop and micro update fleet loop over a model world, alone and through the relays: the same calls in the same order with the same registers and stack, the later fleets asked for, nothing read past the ends of the arrays the loops read' "$out\fleet_prefetch_test.exe" @($BuildId, "$FixtureDirectory\fleet_prefetch.bin") 'fleet_prefetch'
    # Strike target lists: fixture from tools\strike_target_lists.py --fixture.
    Invoke-RecordedTest 'strike target lists: the engine target search over a model world of fleets, their combat lists and candidates, with the engine builders and through the wrapper and filler: the same target, the same lists, every buffer the search frees one it was given; checked passes compare, a changed list turns the feature off, other callers and unbuilt fleets go to the engine builders, the sites put back' "$out\strike_target_lists_test.exe" @($BuildId, "$FixtureDirectory\strike_target_lists.bin") 'strike_target_lists'
    # Micro prefetch: fixture from tools\micro_prefetch.py --fixture.
    Invoke-RecordedTest 'micro prefetch: the engine engagement loop and alive ship list loop over a model world, alone and through the relays: the same calls in the same order with the same registers and stack, the later fleets and ships and their slots asked for, nothing read past the ends of the lists' "$out\micro_prefetch_test.exe" @($BuildId, "$FixtureDirectory\micro_prefetch.bin") 'micro_prefetch'
    # The start-up failure report (start_report.hpp).
    Invoke-RecordedTest 'start report: a failed start line names the status, the source line, what failed, its address in the image, the reason and the requested features whose reviewed code holds it' "$out\start_report_test.exe" @()
    # The whole start at once: every feature of the newest bench settings file (research\private\bench\ini) on this build's real
    # executable (its copy in the fixture folder's exe\), mapped into the test; then the same with one reviewed byte changed.
    $startExe = Get-ChildItem -LiteralPath "$FixtureDirectory\exe" -Filter *.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    $benchIni = Get-ChildItem -LiteralPath "$projectRoot\research\private\bench\ini" -Filter *.ini -ErrorAction SilentlyContinue | Sort-Object LastWriteTime | Select-Object -Last 1
    if (-not $startExe -or -not $benchIni) { throw "start all at once: no executable of $BuildId in $FixtureDirectory\exe, or no bench settings file" }
    Invoke-RecordedTest 'start all at once: every feature of the newest bench settings the build offers starts together on its real executable mapped into the test (save_fast_format aside), with no start-up failure in the log' "$out\start_all_test.exe" @($BuildId, $startExe.FullName, "$out\stellaris_mt.dll", $benchIni.FullName, $out)
    Invoke-RecordedTest 'start all at once, a clash: one changed byte in a reviewed routine fails the start, and the log names the feature, the address and the reason before the status line' "$out\start_all_test.exe" @($BuildId, $startExe.FullName, "$out\stellaris_mt.dll", $benchIni.FullName, $out, '--clash')
    # Combat map lean: fixture from tools\combat_map_lean.py --fixture.
    Invoke-RecordedTest 'combat map lean: the fifth fleet loop of the engine micro update and its map lookup over a model world of fleets in and out of combat, alone and through the two redirected calls: every missile update gets the same participants, every lookup answers as the engine, engine-checked lookups compared, a record that misses a key caught' "$out\combat_map_lean_test.exe" @($BuildId, "$FixtureDirectory\combat_map_lean.bin") 'combat_map_lean'
    # Daily ship prefetch: fixture from tools\daily_ship_prefetch.py --fixture.
    Invoke-RecordedTest 'daily ship prefetch: the engine daily update ship loop over a model world of ships, fleets, combat parts and countries, alone and through the relay: the same calls with the same registers and stack, only the named lines of later ships asked for, nothing read past the list or from a stale slot' "$out\daily_ship_prefetch_test.exe" @($BuildId, "$FixtureDirectory\daily_ship_prefetch.bin") 'daily_ship_prefetch'
    # Strike craft prefetch: fixture from tools\strike_craft_prefetch.py --fixture.
    Invoke-RecordedTest 'strike craft prefetch: the engine strike craft task body over a model of crafts and ships in their tables, alone and through the relay: the same item calls with the same registers and stack, only the named lines of later items of the claim asked for, nothing read past the claim or from a stale slot' "$out\strike_craft_prefetch_test.exe" @($BuildId, "$FixtureDirectory\strike_craft_prefetch.bin") 'strike_craft_prefetch'
    # Tech scan: fixture from tools\tech_scan.py --fixture.
    Invoke-RecordedTest 'tech scan: the engine research alternatives scan over a model world of countries, areas and techs, alone and behind the three runs: every alternative and draw the same, served, engine-checked, rerolls, other callers and the profiler left to the engine, a weight that changes a later check caught and the feature ended' "$out\tech_scan_test.exe" @($BuildId, "$FixtureDirectory\tech_scan.bin") 'tech_scan'
    # Aura apply skip: fixture from tools\aura_apply_skip.py --fixture.
    Invoke-RecordedTest 'aura apply skip: the engine aura dispatcher loop, apply and hash over a model world, passes behind the hooks equal the engine alone, skipping, engine-checked, too few fleets and sabotaged' "$out\aura_apply_skip_test.exe" @($BuildId, "$FixtureDirectory\aura_apply_skip.bin") 'aura_apply_skip'
    # Engine task threads: fixture from tools\engine_task_threads.py --fixture.
    Invoke-RecordedTest 'engine task threads: the engine job-system spawn, publish and resize over a model pool, the normal group grown to the hardware threads less one behind the hook, kept where nothing is spare and on every machine of four threads or fewer, capped, a launch option, a second start, an injected start' "$out\engine_task_threads_test.exe" @($BuildId, "$FixtureDirectory\engine_task_threads.bin") 'engine_task_threads'
    # Pass grain: fixture from tools\pass_grain.py --fixture.
    Invoke-RecordedTest 'pass grain: the engine range split and task wait behind their hooks in a fake image, finer claims only from proven sites in modes 0 to 2, the descriptor of the engine otherwise and on control days, every item claimed once by threads over the claim loop of the engine, waits timed on the main thread per pass' "$out\pass_grain_test.exe" @($BuildId, "$FixtureDirectory\pass_grain.bin") 'pass_grain'
    # Planet icon resources: fixture from tools\planet_icon_resources.py --fixture.
    Invoke-RecordedTest 'planet icon resources: the engine planet icon helper and resources routine over a model system, passes behind the hooks equal the engine alone, serving, engine-checked, a new planet, a changed country count and sabotaged' "$out\planet_icon_resources_test.exe" @($BuildId, "$FixtureDirectory\planet_icon_resources.bin") 'planet_icon_resources'
    # Component weights: fixture from tools\component_weights.py --fixture.
    Invoke-RecordedTest 'component weights: the engine best-component search and component weight over a model designer, searches behind the hooks equal the engine alone, serving, engine-checked, duplicates, a list below the minimum, another thread, inside an engine pass, inside an AI update, the profiler on, a scope written and a candidate changed inside the loop' "$out\component_weights_test.exe" @($BuildId, "$FixtureDirectory\component_weights.bin") 'component_weights'
    # Megastructure placement scores: fixture from tools\mega_scores.py --fixture.
    Invoke-RecordedTest 'megastructure placement scores: the engine placement search and its scoring routine over a model galaxy, searches behind the fork and the three calls equal the engine alone in every placement mode, serving, engine-checked, outside an AI update, the profiler on, below the minimum, sabotage, the scope written, on eight threads at once' "$out\mega_scores_test.exe" @($BuildId, "$FixtureDirectory\mega_scores.bin") 'mega_scores'
    # AI item order: fixture from tools\ai_item_order.py --fixture.
    Invoke-RecordedTest 'AI item order: the engine AI dispatcher on its three paths, behind its hook three weeks of days in the order of its predictions with the large items first from the second week, eight threads, the paths left to the engine, the window and its line' "$out\ai_item_order_test.exe" @($BuildId, "$FixtureDirectory\ai_item_order.bin") 'ai_item_order'
    # AI weight cache: fixture from tools\ai_weight_cache.py --fixture.
    Invoke-RecordedTest 'AI weight cache: the engine weight routine inside its country AI update, repeats remembered, differential' "$out\ai_weight_cache_test.exe" @($BuildId, "$FixtureDirectory\ai_weight_cache.bin") 'ai_weight_cache'
    # Rule cache: fixture from tools\ai_update_caches.py --fixture.
    Invoke-RecordedTest 'rule cache: game rules inside the engine country AI update, repeats remembered, differential' "$out\ai_update_caches_test.exe" @($BuildId, "$FixtureDirectory\ai_update_caches.bin") 'rule_cache'
    # Scripted trigger cache (C7, second word): fixture from tools\scripted_trigger_cache.py --fixture.
    Invoke-RecordedTest 'scripted trigger cache: the engine scripted trigger evaluation inside its country AI update, repeats remembered, differential' "$out\scripted_trigger_cache_test.exe" @($BuildId, "$FixtureDirectory\scripted_trigger_cache.bin") 'scripted_trigger_cache'
    Invoke-RecordedTest 'parallel worker pool: coverage, join, fallbacks, exceptions, live guard, wake tree' "$out\parallel_pool_test.exe" @()
    Invoke-RecordedTest 'offload framework: items in order, a task beside the caller, the check, the guard, stepping aside, the fallback, the lean passes (the workers apply, the lean join)' "$out\offload_test.exe" @()
    Invoke-RecordedTest 'country split: one pass per country, serial replay in order, streams, failure' "$out\country_split_test.exe" @()
    # Build-independent: protocol and analysis tests plus a capture from an owned test process.
    Invoke-RecordedTest 'phase clock core: the relay forwards arguments, results and exceptions; each day adds up exactly and matches the thread CPU; a late-game day of spans costs under 0.5 percent' "$out\phase_clock_test.exe" @("$out") 'phase_clock'
    Invoke-RecordedTest 'phase clock: spans add up to the wall time and CPU of each day, the relay forwards arguments and exceptions, a day of spans costs under 0.5 percent; the reader reads the files the clock writes' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_subsystem_clock.py", "$out\phase_clock_test.exe")
    Invoke-RecordedTest 'engine caller: a detour behind the clock relay sees the engine call site, through nested relays and on each thread apart' "$out\engine_caller_test.exe" @()
    Invoke-RecordedTest 'engine caller rule: every detour reads its caller through engine_caller, so the clock relay cannot blind it' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_engine_caller.py")
    Invoke-RecordedTest 'trace protocol, overlap analysis and owned-process capture' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_task_trace.py", "$out\task_trace_test.exe")
    # The one-sitting kit (I7): a dry run against a stand-in game and injector; never the real game.
    Invoke-RecordedTest 'owner sitting kit: dry sitting on a stand-in game, exact day windows, injections, the player install through the loader, restore verified by hash' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_owner_sitting.py", $out)
    # The release folder (I4): the three player files, SHA256SUMS and the readme from a tested build.
    Invoke-RecordedTest 'release folder: the build''s three player files, SHA256SUMS and the readme, only from a build with a passing suite record' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_package_release.py")
    Invoke-RecordedTest 'profiling report on a synthetic capture' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_profile_report.py")
    # an earlier change: the modded-against-vanilla main thread per game day, by function and call site (tools\hotspot_compare.py).
    Invoke-RecordedTest 'stutter recorder and markers: the hitch windows rank the routine that runs only in them first; the recorder runs 12 s hidden against a stand-in process with two markers' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_stutter_tools.py", $out)
    Invoke-RecordedTest 'A/B kit: settings profiles keep every other line and refuse another build, wars followed across saves with peace dated from the truce and runs compared' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_ab_kit.py")
    Invoke-RecordedTest 'hotspot comparison: main-thread cycles per game day, two synthetic sitting steps' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_hotspot_compare.py")
    Invoke-RecordedTest 'mod profiler (profiler\): its own unit tests, standard library only' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_profiler_tool.py")
    # The merged build (I2): the release defaults the loader and the injector start, and every feature together
    # on both reviewed builds with no double detour and no overlapping write (tools\hook_overlaps.py).
    Invoke-RecordedTest 'merged build: release defaults written and read, every feature together without a double detour or an overlapping write' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_merged_build.py", $out)
    # Profile-only mode: the measurement alone, no behaviour feature and no race guard (the bench baseline).
    Invoke-RecordedTest 'profile only: the measurement alone is installed, no behaviour feature and no race guard, and the loader starts it' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_profile_only.py")
    # The bench reader (tools\bench_report.py): a burst's per-subsystem table from two synthetic runs.
    Invoke-RecordedTest 'bench reader: ms per game day after the warm-up, subsystems and the time no span covers, deltas, budget, top 5, activity work, missing data' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_bench_report.py")
    # I8: the lifecycle audit of the DLL's sources (tools\lifecycle_audit.py): threads, unloading, the latch's undo, the detour queue.
    Invoke-RecordedTest 'I8 lifecycle audit: threads, no unloading, the latch undoes every change kind, detours queued and applied together' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_lifecycle_audit.py", $out)
    # I3: the shipped DLL and loader write no script, defines, localisation or mod file; only the script watch reads the
    # playset's event files, read-only (tools\i3_audit.py).
    Invoke-RecordedTest 'I3 audit: the shipped binaries read and write only their own files and name no script path' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_i3_audit.py", $out)
    Invoke-RecordedTest 'heap guards: the trigger instance lock and the modifier links install whatever the heap (mimalloc_heap off too)' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_heap_guards.py")
    # The long-run watcher: rows, autosave copies, the stop date, the exit code and the files collected, on a stand-in game.
    Invoke-RecordedTest 'run watcher: rows every interval, autosaves copied before rotation, stop date, exit code, logs and dumps collected' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_run_watch.py")
    Invoke-RecordedTest 'race guard report: one line at start, then one every 30 game days with the window counts' "$out\guard_report_test.exe" @()
    Invoke-RecordedTest 'feature activity: per-feature counters and a line per active feature every 30 game days' "$out\feature_activity_test.exe" @()
    # A8, first half: the AI, message and save facts research\Main Thread Offload.md rests on (tools\main_thread_offload.py).
    Invoke-RecordedTest 'A8 main-thread map: AI updates on the job system, AI messages discarded, the save sections listed' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_main_thread_offload.py")
    # Delivery (I4): the settings file, the multiplayer latch, the installer on fake game folders, the loader in a
    # stand-in game, and the installer's command line. Never the real game folder.
    Invoke-RecordedTest 'settings file: one name per feature bit, fail-closed reader, round trips, upgrades' "$out\settings_file_test.exe" @()
    Invoke-RecordedTest 'log rotation: the script log moves whole to one previous file at its limit and starts empty' "$out\log_rotation_test.exe" @()
    Invoke-RecordedTest 'multiplayer latch: single-player idle, multiplayer or unknown shuts every feature off once' "$out\multiplayer_latch_test.exe" @()
    Invoke-RecordedTest 'installer: refusals, install, upgrade, rollback, uninstall, foreign files, undone failures (fake game folder)' "$out\installer_test.exe" @()
    Invoke-RecordedTest 'loader: forwards every winmm export, starts the chosen features at WinMain after the C runtime (a stand-in that starts like the game), keeps the extension''s start-up log lines whole, refusals and unknown starts start nothing and warn the player (to a file here, never a window), a refused or partial start warns and leaves everything off, the stable loader starts the build''s fixed set without reading the settings file, refusals and unknown starts start nothing' "$out\loader_test.exe" @("$out\winmm.dll")
    Invoke-RecordedTest 'thread stacks: with the built loader and extension loaded, threads with 16, 64 and 128 KB stacks start and end (every DLL entry point runs on a new thread first)' "$out\thread_stack_test.exe" @("$out\winmm.dll", "$out\stellaris_mt.dll")
    # The loader's start (I10): the finder on the real game's start-up bytes, from tools\loader_start.py --fixture.
    if (Test-Path -LiteralPath "$FixtureDirectory\loader_start.bin") {
        Invoke-RecordedTest 'loader start: the finder answers the game''s WinMain from its entry point, and 0 for every broken rule' "$out\game_start_test.exe" @($BuildId, "$FixtureDirectory\loader_start.bin")
        Invoke-RecordedTest 'loader start: SMT_Initialize refuses before the game''s C runtime (runtime_not_started), on the proved heap global' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_loader_start.py", $FixtureDirectory)
        Invoke-RecordedTest 'all or nothing: every decline in SMT_Initialize is counted before its hooks are enabled, the check puts back everything the hook-error path puts back, the stable start reads no settings file' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_all_or_nothing.py")
    }
    Invoke-RecordedTest 'installer command line: carries the built loader and DLL, refusals change nothing' "$projectRoot\.venv\Scripts\python.exe" @("$projectRoot\tests\test_installer_cli.py", "$out\smt_install.exe")
    $report.status='passed'
} catch {
    $report.status='failed'
    $report.error=$_.Exception.Message
    throw
} finally {
    $report.finished_utc=[DateTime]::UtcNow.ToString('o')
    Save-Report
}
