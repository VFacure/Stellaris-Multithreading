# A stand-in for smt_inject.exe in the dry run of tools/owner_sitting.ps1 (tests/test_owner_sitting.py). It loads
# nothing. It records its arguments (one JSON line in $env:SMT_FAKE_INJECT_LOG), prints the injector's result line, and
# for a country write watch choice appends a start line and a totals line to stellaris_mt_a3.jsonl beside the DLL, as
# the real watch does (and a save_section line per section named in $env:SMT_FAKE_A3_SECTIONS). $env:SMT_FAKE_INJECT_FAIL=1 makes it fail the way a refused injection does (exit 8).
param([string]$ProcessId, [string]$Dll, [string]$Mask, [string]$Chunk, [string]$Watch)
$record = [ordered]@{ pid = $ProcessId; dll = $Dll; mask = $Mask; chunk = $Chunk; watch = $Watch } | ConvertTo-Json -Compress
Add-Content -LiteralPath $env:SMT_FAKE_INJECT_LOG -Value $record -Encoding UTF8
if ($env:SMT_FAKE_INJECT_FAIL -eq '1') {
    [Console]::Error.WriteLine('Feature bits 1,0 are not qualified for the stand-in. No DLL loaded.')
    exit 8
}
if ($Watch) {
    $log = Join-Path (Split-Path -Parent $Dll) 'stellaris_mt_a3.jsonl'
    $words = @($Watch -split ',')
    $candidates = ($words | Where-Object { $_ -notin 'reads', 'heap', 'save' } | ForEach-Object { "`"$_`"" }) -join ','
    $heap = if ($words -contains 'heap') { 'true' } else { 'false' }
    $save = if ($words -contains 'save') { 'true' } else { 'false' }
    # Each chosen candidate's windows, as the real watch's totals line counts them (I9): 256 split four ways.
    $chosen = @($words | Where-Object { $_ -notin 'reads', 'heap', 'save' })
    $windows = ($chosen | ForEach-Object { "`"$_`":$([int](256 / [Math]::Max(1, $chosen.Count)))" }) -join ','
    # Plain UTF-8 lines without a byte order mark, as the DLL writes them.
    $lines = "{`"type`":`"start`",`"reads`":false,`"heap`":$heap,`"save`":$save,`"country_size`":15432,`"candidates`":[$candidates],`"globals`":[`"random_state`",`"random_last`",`"scratch_message`"]}`n" +
             "{`"type`":`"totals`",`"calls`":256,`"windows`":256,`"unknown_callers`":0,`"nested`":0,`"trips`":0,`"bystander_trips`":0,`"neighbour_trips`":0,`"distinct`":0,`"dropped`":0,`"protect_failures`":0,`"unwatched_objects`":0,`"candidate_windows`":{$windows}}`n"
    # $env:SMT_FAKE_A3_SECTIONS (Caspar, C-103): save sections whose window ran, comma-separated, one save_section line each.
    foreach ($section in @($env:SMT_FAKE_A3_SECTIONS -split ',' | Where-Object { $_ })) {
        $lines += "{`"type`":`"save_section`",`"section`":`"$section`",`"site`":`"0x2e1000`"}`n"
    }
    [IO.File]::AppendAllText($log, $lines, (New-Object System.Text.UTF8Encoding($false)))
    # With `save` (M-67): the line the DLL appends to stellaris_mt_save_watch.jsonl after a watched save (here at once).
    if ($save -eq 'true') {
        $watchLine = "{`"type`":`"save_watch`",`"saves`":1,`"watched`":71,`"serial`":0,`"stops`":71,`"refused`":0,`"settle_retries`":0,`"heap_retries`":0,`"loader_retries`":0,`"resumed_early`":0,`"suspended`":2556,`"most_threads`":36}`n"
        [IO.File]::AppendAllText((Join-Path (Split-Path -Parent $Dll) 'stellaris_mt_save_watch.jsonl'), $watchLine, (New-Object System.Text.UTF8Encoding($false)))
    }
}
Write-Output '{"completed":true,"loader_error":0,"initialization_status":0,"pending_thread":0,"module_base":140737488355328}'
exit 0
