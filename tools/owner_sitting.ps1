<#
The owner's one test sitting (BACKLOG.md, "One test sitting"; task I7). OWNER_SITTING.md is the one-page checklist.

One run of this script walks the owner through every in-game test that is left, in three game sessions, in this order:

  C  A3 diagnostic      the copied save, DiagnosticDays days at normal speed, with the country write watch on all four
                        candidates and the save in one injection (research/A3 Diagnostic Run.md), plus Caspar's heap
                        fence (C-101, `heap`). At the end the owner saves once, so the save watch sees every section of a
                        save (M-65). -WithoutHeap reruns it without the heap fence, if the game shows a read or save error.
  (pause)               the kit analyses the diagnostic at once, then waits for the Star's go: star_go.json in the results
                        folder, {"enable": [feature names], "save_parallel": [save section keys]}. The Star writes it from
                        the verdicts. No go within StarGoSeconds: B runs on the release defaults alone.
  B  modded profile     the same save, a warm-up, then ProfileDays days at the fastest speed, timed day by day, with a
                        sampler capture: the release defaults plus the Star's features (`smt_inject.exe ...
                        defaults+name+...`), and the Star's save sections in stellaris_mt_save_parallel.ini beside the DLL
                        (removed again afterwards). So the profile measures the final configuration. This is also the
                        load check of the merged build.
  A  vanilla profile    the same save, warm-up, days and speed as B. No DLL.

The script never starts Stellaris: the owner does, when told. It injects from the build folder and writes nothing into
the game folder. Before the first step it hashes stellaris.exe, backs up the settings files and the save's whole folder
(autosaves land there) and keeps a pristine copy of the save; every step starts from that copy. Afterwards it restores
and verifies all of it, checks the game folder and the executable again, and leaves every log, capture and result in
research\private\<build>\owner_sitting_<date>\. Nothing has to be sent back.

The in-game date is read from the running game (read-only), so each profile covers exactly the same number of game
days: the result is seconds per game day, vanilla against modded. Each timed window also reads every game thread's
processor cycles and CPU time at each date change (read-only), so each step has the main thread's CPU time per game day
(`cpu`) and the comparison has it vanilla against modded (M-67): the simulation's cost, even where the wall clock would
be paced. The first sitting's captures had the main thread about 95% busy at the fastest speed in both A and B, so the
wall time per day was its work.

-SaveOnly makes step C watch the save alone (`save,heap`): the save watch's re-run, `-Steps C -SaveOnly
-DiagnosticDays 1`. Step C keeps the DLL's own line for the watched save (save_watch.jsonl: windows, world stops,
refusals, early resumes) beside the diagnostic's log.

Dry run (-DryRun): no prompts, a stand-in game (tests\owner_sitting_fake_game.cpp) started by the script and driven
through a control file, and a stand-in injector. tests\test_owner_sitting.py runs it. A dry run refuses the real
game executable.
#>
[CmdletBinding()]
param(
    # The save to test with: a late-game, non-Ironman, single-player 4.6.0 save. It is copied, never loaded itself.
    [Parameter(Mandatory = $true)][string]$Save,
    # The build under test: the merged build (I2) unless told otherwise.
    [string]$BuildDirectory = "$PSScriptRoot\..\build-merged",
    [string]$BuildId = '4_6_0_6b23d65a',
    [string]$GameExe = 'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe',
    [string]$Documents = (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'Paradox Interactive\Stellaris'),
    # The sessions to run, in order, comma-separated (one string, so `powershell -File` can pass it).
    [ValidatePattern('^[ABC](,[ABC])*$')][string]$Steps = 'C,B,A',
    [int]$WarmupDays = 5,
    [int]$ProfileDays = 60,
    [int]$DiagnosticDays = 31,
    [int]$SampleSeconds = 120,
    [int]$SampleIntervalMs = 20,
    # A game day slower than this ends the step (research/A3 Diagnostic Run.md, the one-minute rule).
    [int]$StallSeconds = 60,
    # How long the pause after step C waits for the Star's go (star_go.json) before B runs on the release defaults alone.
    [int]$StarGoSeconds = 3600,
    [string]$OutputDirectory,
    # Add per-file Windows Defender exclusions for the three files the sitting runs, and remove them afterwards.
    # Needs an elevated PowerShell. Not needed while the project folder itself is excluded.
    [switch]$ManageDefender,
    # Step C without the heap fence: the fallback when the game shows a read or save error in step C with it.
    [switch]$WithoutHeap,
    # Step C watches the save alone (`save,heap`, or `save` with -WithoutHeap), not the four country candidates: the
    # save watch's re-run (M-67), `-Steps C -SaveOnly -DiagnosticDays 1`: load, one day, save once, close.
    [switch]$SaveOnly,
    # Dry run only.
    [switch]$DryRun,
    [string]$ControlFile,
    [string]$Injector,
    [string]$ExpectedSha256,
    [string]$ClockRva,
    [string]$ClockOffset,
    [int]$FakeDayMs = 20,
    [int]$WaitSeconds = 900
)
$ErrorActionPreference = 'Stop'
# The cmdlets come from this PowerShell's own modules. Started from the other edition (Windows PowerShell from pwsh 7,
# or the reverse), PSModulePath can point at that edition's modules and autoload then finds no cmdlet.
foreach ($module in 'Microsoft.PowerShell.Utility', 'Microsoft.PowerShell.Management', 'Microsoft.PowerShell.Security') {
    if (-not (Get-Module -Name $module)) { Import-Module (Join-Path $PSHOME "Modules\$module") -ErrorAction SilentlyContinue }
}
$projectRoot = (Resolve-Path -LiteralPath "$PSScriptRoot\..").Path
$stepList = @($Steps -split ',')
$python = Join-Path $projectRoot '.venv\Scripts\python.exe'
$manifestPath = Join-Path $projectRoot "research\builds\$BuildId\manifest.json"
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$dll = Join-Path $build 'stellaris_mt.dll'
$sampler = Join-Path $build 'smt_sample.exe'
if (-not $Injector) { $Injector = Join-Path $build 'smt_inject.exe' }
if (-not $OutputDirectory) {
    $OutputDirectory = Join-Path $projectRoot "research\private\$BuildId\owner_sitting_$(Get-Date -Format yyyy-MM-dd_HHmm)"
}
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$out = (Resolve-Path -LiteralPath $OutputDirectory).Path
$logPath = Join-Path $out 'sitting_log.jsonl'
$summary = [ordered]@{ build_id = $BuildId; dry_run = [bool]$DryRun; started = (Get-Date).ToString('o'); finished = $null;
                       status = 'running'; before = $null; steps = [ordered]@{}; star_go = $null; after = $null; reports = [ordered]@{}; comparison = $null }
$listWritten = $null
$listBackup = $null

function Write-Log([string]$Event, $Data = $null) {
    $line = [ordered]@{ time = (Get-Date).ToString('o'); event = $Event; data = $Data } | ConvertTo-Json -Compress -Depth 8
    Add-Content -LiteralPath $script:logPath -Value $line -Encoding UTF8
}
function Save-Summary { $script:summary | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $script:out 'summary.json') -Encoding UTF8 }
# SHA-256 through .NET, which needs no PowerShell module.
function Hash([string]$Path) {
    $stream = [IO.File]::OpenRead($Path)
    try { ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($stream)) -replace '-', '').ToLowerInvariant() }
    finally { $stream.Dispose() }
}
# A program's output and exit code. Its error output is kept as text: Windows PowerShell would otherwise turn it into
# a terminating error under 'Stop'.
function Invoke-Native([string]$Program, [object[]]$Arguments) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $text = & $Program @Arguments 2>&1 | ForEach-Object { "$_" } | Out-String
        [pscustomobject]@{ code = $LASTEXITCODE; text = $text.Trim() }
    } finally { $ErrorActionPreference = $previous }
}
# Dry run: the stand-in game's state. The newline ends it, so the stand-in can tell a whole state from a half-written one.
function Set-Control([string]$State) { if ($script:DryRun) { [IO.File]::WriteAllText($script:ControlFile, "$State`n") } }
# What the owner sees. Real run: a framed instruction, and Enter when asked. Dry run: logged only.
function Tell-Owner([string]$Text, [switch]$Enter) {
    Write-Log 'owner' @{ text = $Text; enter = [bool]$Enter }
    if ($script:DryRun) { return }
    Write-Host ''
    Write-Host ('=' * 72) -ForegroundColor Yellow
    foreach ($line in $Text -split "`n") { Write-Host "  $line" -ForegroundColor Yellow }
    Write-Host ('=' * 72) -ForegroundColor Yellow
    if ($Enter) { [void](Read-Host '  Press Enter when done') }
}

# ---- The game clock: [[module + rva] + offset] is the date in hours; it moves by 24 once a game day ----
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class SittingClock {
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint access, bool inherit, uint pid);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool ReadProcessMemory(IntPtr process, IntPtr address, byte[] buffer, IntPtr size, out IntPtr read);
    // Read-only access: query and read memory. Nothing is written, suspended or called in the game.
    public static IntPtr Open(int pid) { return OpenProcess(0x1000 | 0x0010, false, (uint)pid); }
    public static void Close(IntPtr process) { CloseHandle(process); }
    static bool Read(IntPtr process, long address, byte[] buffer) {
        IntPtr read;
        return ReadProcessMemory(process, new IntPtr(address), buffer, new IntPtr(buffer.Length), out read) && read.ToInt64() == buffer.Length;
    }
    // The date in hours, or Int64.MinValue while the game state is not there (still loading, or not readable).
    public static long Date(IntPtr process, long module, long rva, long offset) {
        byte[] pointer = new byte[8], date = new byte[4];
        if (!Read(process, module + rva, pointer)) return long.MinValue;
        long state = BitConverter.ToInt64(pointer, 0);
        if (state == 0 || !Read(process, state + offset, date)) return long.MinValue;
        return BitConverter.ToInt32(date, 0);
    }
}
// The game's threads, read-only (M-67): per thread its processor cycles (QueryThreadCycleTime, exact) and its CPU time in
// 100 ns units (GetThreadTimes, kernel plus user, charged at the clock tick). Threads are listed once, when the timed
// window starts; a thread that ends keeps its last values.
public static class SittingThreads {
    [StructLayout(LayoutKind.Sequential)]
    struct ThreadEntry { public uint size, usage, thread, owner; public int base_priority, delta_priority; public uint flags; }
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr CreateToolhelp32Snapshot(uint flags, uint pid);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool Thread32First(IntPtr snapshot, ref ThreadEntry entry);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool Thread32Next(IntPtr snapshot, ref ThreadEntry entry);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenThread(uint access, bool inherit, uint id);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool QueryThreadCycleTime(IntPtr thread, out ulong cycles);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool GetThreadTimes(IntPtr thread, out long creation, out long exit, out long kernel, out long user);
    public sealed class Set { public uint[] Ids; public IntPtr[] Handles; }
    public sealed class Reading { public long[] Cycles; public long[] Times; }
    public static Set Open(int pid) {
        System.Collections.Generic.List<uint> ids = new System.Collections.Generic.List<uint>();
        System.Collections.Generic.List<IntPtr> handles = new System.Collections.Generic.List<IntPtr>();
        IntPtr snapshot = CreateToolhelp32Snapshot(0x4, 0);  // TH32CS_SNAPTHREAD
        if (snapshot != new IntPtr(-1)) {
            ThreadEntry entry = new ThreadEntry();
            entry.size = (uint)Marshal.SizeOf(typeof(ThreadEntry));
            for (bool more = Thread32First(snapshot, ref entry); more; more = Thread32Next(snapshot, ref entry)) {
                if (entry.owner != (uint)pid) continue;
                IntPtr handle = OpenThread(0x0800, false, entry.thread);  // THREAD_QUERY_LIMITED_INFORMATION
                if (handle == IntPtr.Zero) continue;
                ids.Add(entry.thread);
                handles.Add(handle);
            }
            CloseHandle(snapshot);
        }
        Set set = new Set();
        set.Ids = ids.ToArray();
        set.Handles = handles.ToArray();
        return set;
    }
    public static Reading Read(Set set) {
        Reading reading = new Reading();
        reading.Cycles = new long[set.Handles.Length];
        reading.Times = new long[set.Handles.Length];
        for (int i = 0; i < set.Handles.Length; ++i) {
            ulong cycles; long creation, exit, kernel, user;
            if (QueryThreadCycleTime(set.Handles[i], out cycles)) reading.Cycles[i] = (long)cycles;
            if (GetThreadTimes(set.Handles[i], out creation, out exit, out kernel, out user)) reading.Times[i] = kernel + user;
        }
        return reading;
    }
    public static void Close(Set set) { foreach (IntPtr handle in set.Handles) CloseHandle(handle); }
}
'@
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
if (-not $ClockRva) { $ClockRva = $manifest.weekly_ai.game_state_global_rva }
if (-not $ClockOffset) { $ClockOffset = $manifest.weekly_ai.date_offset }
$clockRvaValue = [Convert]::ToInt64($ClockRva, 16)
$clockOffsetValue = [Convert]::ToInt64($ClockOffset, 16)
if (-not $ExpectedSha256) { $ExpectedSha256 = $manifest.executable.sha256 }
$hoursPerDay = 24

# ---- Checks before anything is touched ----
if ($DryRun) {
    if (-not $ControlFile -or -not $PSBoundParameters.ContainsKey('Injector') -or -not $PSBoundParameters.ContainsKey('ClockRva')) {
        throw 'A dry run needs -ControlFile, -Injector and -ClockRva (a stand-in game and injector).'
    }
    if ((Hash $GameExe) -eq $manifest.executable.sha256) { throw 'A dry run never starts the real game: -GameExe is Stellaris itself.' }
} else {
    foreach ($file in @($dll, $Injector, $sampler)) { if (-not (Test-Path -LiteralPath $file)) { throw "Missing $file. Build first: tools\build.ps1" } }
}
if (-not (Test-Path -LiteralPath $sampler)) { throw "Missing $sampler" }
if (-not (Test-Path -LiteralPath $Save) -or [IO.Path]::GetExtension($Save) -ne '.sav') { throw "Not a save file: $Save" }
if (Get-Process -Name stellaris -ErrorAction SilentlyContinue) { throw 'Stellaris is running. Close it, then start this script again.' }
# Step B starts the release defaults: the injector's `defaults` resolves them inside the running build, with the same
# function the settings file uses (release_defaults.hpp). Step C is the combined A3 diagnostic as
# research/A3 Diagnostic Run.md gives it: nothing from the first word, the write watch (bit 1) of the second. The watch
# covers the four candidates, each section of the save the owner makes (`save`, M-65) and, unless -WithoutHeap, general
# heap memory too (`heap`, Caspar's fence, C-101).
$masks = [ordered]@{ release = 'defaults'; diagnostic = '0,1' }
$watchChoice = $(if ($SaveOnly) { 'save' } else { 'research,projects,diplomacy,detection,save' })
if (-not $WithoutHeap) { $watchChoice += ',heap' }
Write-Log 'start' @{ build = $build; save = $Save; steps = $stepList; masks = $masks; clock = @{ rva = $ClockRva; offset = $ClockOffset } }

# ---- Before: hashes and backups ----
$saveItem = Get-Item -LiteralPath $Save
$saveFolder = $saveItem.Directory.FullName
$playCopy = Join-Path $saveFolder 'smt_sitting.sav'
$backup = Join-Path $out 'backup'
$gameFolder = Split-Path -Parent $GameExe
$settingsNames = @('settings.txt', 'pdx_settings.txt', 'dlc_load.json', 'game_data.json', 'continue_game.json', 'alert_settings.txt', 'message_settings.txt')
$ourGameFiles = @('winmm.dll', 'stellaris_mt.dll', 'stellaris_mt.ini')
function Folder-State([string]$Folder) {
    $state = [ordered]@{}
    foreach ($file in Get-ChildItem -LiteralPath $Folder -File -Recurse -ErrorAction SilentlyContinue) {
        $state[$file.FullName.Substring($Folder.Length).TrimStart('\')] = Hash $file.FullName
    }
    $state
}
function Top-Level([string]$Folder) {
    $state = [ordered]@{}
    foreach ($file in Get-ChildItem -LiteralPath $Folder -File) { $state[$file.Name] = "$($file.Length) $($file.LastWriteTimeUtc.Ticks)" }
    $state
}
$before = [ordered]@{
    game_exe = $GameExe; game_sha256 = (Hash $GameExe); expected_sha256 = $ExpectedSha256
    dll_sha256 = $(if (Test-Path -LiteralPath $dll) { Hash $dll } else { $null })
    game_folder = (Top-Level $gameFolder); our_files_in_game_folder = @($ourGameFiles | Where-Object { Test-Path -LiteralPath (Join-Path $gameFolder $_) })
    settings = [ordered]@{}; save_folder = $saveFolder; save_folder_files = $null; save_sha256 = (Hash $Save); defender = 'not managed'
}
$summary.before = $before
if ($before.game_sha256 -ne $ExpectedSha256) {
    $summary.status = 'refused'; Save-Summary
    throw "stellaris.exe is not the build this kit was made for ($BuildId). Nothing was changed."
}
New-Item -ItemType Directory -Path (Join-Path $backup 'documents'), (Join-Path $backup 'save_folder') -Force | Out-Null
foreach ($name in $settingsNames) {
    $path = Join-Path $Documents $name
    if (Test-Path -LiteralPath $path) { Copy-Item -LiteralPath $path -Destination (Join-Path $backup "documents\$name"); $before.settings[$name] = Hash $path }
}
$before.save_folder_files = Folder-State $saveFolder
foreach ($entry in $before.save_folder_files.GetEnumerator()) {
    $copy = Join-Path $backup "save_folder\$($entry.Key)"
    New-Item -ItemType Directory -Path (Split-Path -Parent $copy) -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $saveFolder $entry.Key) -Destination $copy
    if ((Hash $copy) -ne $entry.Value) { throw "Backup of $($entry.Key) does not match. Nothing else was done." }
}
$pristine = Join-Path $backup 'sitting_save.sav'
Copy-Item -LiteralPath $Save -Destination $pristine
if ((Hash $pristine) -ne $before.save_sha256) { throw 'The copy of the save does not match the save.' }
$defenderPaths = @($dll, $Injector, $sampler)
if ($ManageDefender -and -not $DryRun) {
    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $admin) { throw '-ManageDefender needs an elevated PowerShell (Run as administrator).' }
    foreach ($path in $defenderPaths) { Add-MpPreference -ExclusionPath $path }
    $before.defender = @{ added = $defenderPaths }
}
Write-Log 'before' $before
Save-Summary

# ---- One game session ----
function Wait-Game {
    $deadline = (Get-Date).AddSeconds($script:WaitSeconds)
    while ((Get-Date) -lt $deadline) {
        # The previous session's game can still be listed while it exits, and a starting game has no path yet.
        $process = Get-Process -Name stellaris -ErrorAction SilentlyContinue |
                   Where-Object { -not $_.HasExited -and $_.Path } | Select-Object -First 1
        if ($process) { return $process }
        Start-Sleep -Milliseconds 250
    }
    throw 'Stellaris did not start in time.'
}
function Read-Date($Handle, [long]$Module) { [SittingClock]::Date($Handle, $Module, $script:clockRvaValue, $script:clockOffsetValue) }
# Waits until the game has run `Days` game days from now; returns the day times. Ends early on a stall or an exit.
# With `Threads` (SittingThreads), every date change also reads each thread's cycles and CPU time (`readings`).
function Run-Days($Process, $Handle, [long]$Module, [int]$Days, [int]$FirstWaitSeconds, $Threads = $null) {
    $start = Read-Date $Handle $Module
    $times = New-Object System.Collections.Generic.List[double]
    $dates = New-Object System.Collections.Generic.List[long]
    $readings = New-Object System.Collections.Generic.List[object]
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $last = $start; $lastChange = 0.0; $ended = 'done'
    while ($true) {
        if ($Process.HasExited) { $ended = 'game exited'; break }
        $now = Read-Date $Handle $Module
        if ($now -ne [long]::MinValue -and $now -ne $last) {
            $last = $now; $lastChange = $watch.Elapsed.TotalSeconds; $times.Add($lastChange); $dates.Add($now)
            if ($Threads) { $readings.Add([SittingThreads]::Read($Threads)) }
            if (($now - $start) / $script:hoursPerDay -ge $Days) { break }
        }
        $limit = $(if ($times.Count -eq 0) { $FirstWaitSeconds } else { $script:StallSeconds })
        if ($watch.Elapsed.TotalSeconds - $lastChange -gt $limit) { $ended = $(if ($times.Count -eq 0) { 'never unpaused' } else { 'stalled' }); break }
        Start-Sleep -Milliseconds 20
    }
    [ordered]@{ ended = $ended; start_hours = $start; end_hours = $last; days = [int](($last - $start) / $script:hoursPerDay);
                seconds = $(if ($times.Count) { $times[$times.Count - 1] } else { 0 }); day_times = $times.ToArray(); day_dates = $dates.ToArray()
                readings = $readings.ToArray() }
}
# The simulation's cost, whatever the wall clock does (M-67): the main thread's processor time per game day, over the same
# window as Day-Stats (first date change to last). The main thread is the one with the most cycles in the window (the one
# that runs the game loop; the sampler picks it the same way). Its cycles are exact; its CPU time is charged at the clock
# tick (about 16 ms), so the per-day median is taken from the cycles, scaled by the window's cycles per CPU second.
# busy_share is the main thread's CPU time over the wall time: near 1 means the wall time per day is the main thread's
# work, with no frame pacing or wait in between.
function Cpu-Stats($Run, $Threads) {
    $r = @($Run.readings); $d = @($Run.day_dates); $t = @($Run.day_times)
    if (-not $Threads -or $r.Count -lt 2 -or $r.Count -ne $d.Count) { return $null }
    $first = $r[0]; $last = $r[$r.Count - 1]
    $main = 0; $most = [long]-1
    for ($i = 0; $i -lt $Threads.Ids.Length; ++$i) {
        $delta = $last.Cycles[$i] - $first.Cycles[$i]
        if ($delta -gt $most) { $most = $delta; $main = $i }
    }
    $days = ($d[$d.Count - 1] - $d[0]) / $script:hoursPerDay
    $wall = $t[$t.Count - 1] - $t[0]
    $cpu = ($last.Times[$main] - $first.Times[$main]) / 1e7
    $perCpuSecond = $(if ($cpu -gt 0) { $most / $cpu } else { 0 })
    # The process total from the cycles: a thread that works in short bursts (a worker) can fall between clock ticks and
    # be charged no CPU time at all, but not no cycles.
    $processCycles = 0.0
    for ($i = 0; $i -lt $Threads.Ids.Length; ++$i) { $processCycles += $last.Cycles[$i] - $first.Cycles[$i] }
    $perDay = for ($k = 1; $k -lt $r.Count; ++$k) { ($r[$k].Cycles[$main] - $r[$k - 1].Cycles[$main]) / (($d[$k] - $d[$k - 1]) / $script:hoursPerDay) }
    $sorted = @($perDay | Sort-Object)
    $median = $sorted[[int][Math]::Floor($sorted.Count / 2)]
    [ordered]@{ main_thread_id = $Threads.Ids[$main]; threads = $Threads.Ids.Length; days = $days
                main_thread_cpu_seconds_per_day = $cpu / $days
                main_thread_median_cpu_seconds_per_day = $(if ($perCpuSecond -gt 0) { $median / $perCpuSecond } else { $null })
                main_thread_cycles_per_day = $most / $days; main_thread_median_cycles_per_day = $median
                main_thread_busy_share = $(if ($wall -gt 0) { $cpu / $wall } else { $null })
                process_cycles_per_day = $processCycles / $days
                process_cpu_seconds_per_day = $(if ($perCpuSecond -gt 0) { $processCycles / $perCpuSecond / $days } else { $null })
                cycles_per_cpu_second = $perCpuSecond }
}
# Seconds per game day, from the first date change of the window to its last. A read can find more than one day
# passed since the previous one (a fast game, a busy machine), so each gap is divided by the days it covers.
function Day-Stats($Run) {
    $t = @($Run.day_times); $d = @($Run.day_dates)
    if ($t.Count -lt 2) { return $null }
    $days = ($d[$d.Count - 1] - $d[0]) / $script:hoursPerDay
    $perDay = for ($i = 1; $i -lt $t.Count; ++$i) { ($t[$i] - $t[$i - 1]) / (($d[$i] - $d[$i - 1]) / $script:hoursPerDay) }
    $sorted = @($perDay | Sort-Object)
    [ordered]@{ days = $days; seconds = $t[$t.Count - 1] - $t[0]; mean_seconds_per_day = ($t[$t.Count - 1] - $t[0]) / $days;
                median_seconds_per_day = $sorted[[int][Math]::Floor($sorted.Count / 2)]; slowest_day_seconds = $sorted[$sorted.Count - 1] }
}
function Wait-Paused($Handle, [long]$Module) {
    for ($attempt = 0; $attempt -lt 5; ++$attempt) {
        $a = Read-Date $Handle $Module
        Start-Sleep -Milliseconds $(if ($script:DryRun) { 200 } else { 1500 })
        if ((Read-Date $Handle $Module) -eq $a) { return $true }
        Tell-Owner "The game is still running. Pause it (Space), then press Enter." -Enter
    }
    $false
}
function Collect-GameLogs([string]$Into) {
    $logs = Join-Path $script:Documents 'logs'
    if (Test-Path -LiteralPath $logs) {
        New-Item -ItemType Directory -Path (Join-Path $Into 'game_logs') -Force | Out-Null
        foreach ($name in @('error.log', 'game.log', 'system.log', 'exceptions.log')) {
            $path = Join-Path $logs $name
            if (Test-Path -LiteralPath $path) { Copy-Item -LiteralPath $path -Destination (Join-Path $Into "game_logs\$name") }
        }
    }
}

# A save file that was not in `Known`, once its size stands still; null when none appears in time.
function Wait-NewSave([string[]]$Known) {
    $deadline = (Get-Date).AddSeconds($script:WaitSeconds)
    $started = Get-Date
    while ((Get-Date) -lt $deadline) {
        $new = Get-ChildItem -LiteralPath $script:saveFolder -Filter '*.sav' -File -Recurse -ErrorAction SilentlyContinue |
               Where-Object { $Known -notcontains $_.FullName.Substring($script:saveFolder.Length).TrimStart('\') } | Select-Object -First 1
        if ($new) {
            $size = $new.Length
            Start-Sleep -Milliseconds $(if ($script:DryRun) { 200 } else { 1000 })
            $new.Refresh()
            if ($new.Length -eq $size -and $size -gt 0) {
                return [ordered]@{ file = $new.Name; bytes = $size; seconds = ((Get-Date) - $started).TotalSeconds }
            }
            continue
        }
        Start-Sleep -Milliseconds 250
    }
    $null
}

# The diagnostic's summary (the Star reads it, in the pause or afterwards; a report that fails is recorded, not fatal).
function Analyze-A3 {
    if ($script:summary.reports.Contains('a3')) { return }
    $a3Log = Join-Path $script:out 'step_C\a3_combined.jsonl'
    if (-not (Test-Path -LiteralPath $a3Log)) { return }
    $a3Arguments = @((Join-Path $script:projectRoot 'tools\analyze_write_watch.py'), $a3Log, '--manifest', $script:manifestPath, '--output', "$a3Log.summary.json")
    if (-not $script:DryRun) { $a3Arguments += @('--exe', $script:GameExe) }
    $made = Invoke-Native $script:python $a3Arguments
    $script:summary.reports['a3'] = [ordered]@{ exit_code = $made.code; output = $made.text }
    Save-Summary
}

# The pause after step C: the Star reads the diagnostic and writes star_go.json. Its features are added to B's release
# defaults, and its save sections go into the split's parallel list beside the DLL. Names are checked against the
# manifest; a go that names something unknown is refused, and B runs on the release defaults alone.
function Wait-StarGo {
    $go = [ordered]@{ status = 'waiting'; enable = @(); save_parallel = @(); seconds = 0 }
    $script:summary.star_go = $go
    Save-Summary
    Tell-Owner "Step C is done, thank you. Now wait for the Star's go, about 10 minutes: the Star reads the diagnostic and switches on what it shows clean.`nLeave this window open; it carries on by itself."
    $file = Join-Path $script:out 'star_go.json'
    $started = Get-Date
    $deadline = $started.AddSeconds($script:StarGoSeconds)
    while ((Get-Date) -lt $deadline) {
        # A real sitting takes only a go written after step C; a dry run's go is written before the kit starts.
        if ((Test-Path -LiteralPath $file) -and ($script:DryRun -or (Get-Item -LiteralPath $file).LastWriteTime -ge $started)) { break }
        Start-Sleep -Milliseconds 500
    }
    $go.seconds = ((Get-Date) - $started).TotalSeconds
    if (-not (Test-Path -LiteralPath $file)) { $go.status = 'timed out: the release defaults alone'; Write-Log 'star go' $go; return }
    try {
        $read = Get-Content -LiteralPath $file -Raw | ConvertFrom-Json
        $enable = @($read.enable | Where-Object { $_ })
        $sections = @($read.save_parallel | Where-Object { $_ })
        $known = @($script:manifest.features.PSObject.Properties.Name)
        $keys = @($script:manifest.save_sections.sections | ForEach-Object { $_.key })
        $unknown = @($enable | Where-Object { $known -notcontains $_ }) + @($sections | Where-Object { $keys -notcontains $_ })
        if ($unknown.Count) { throw "unknown names: $($unknown -join ', ')" }
        $go.enable = $enable
        $go.save_parallel = $sections
        $go.status = 'accepted'
        if ($enable.Count) { $script:masks.release = 'defaults+' + ($enable -join '+') }
        if ($sections.Count) {
            $list = Join-Path $script:build 'stellaris_mt_save_parallel.ini'
            if ((Test-Path -LiteralPath $list) -and -not $script:listBackup) {
                $script:listBackup = Join-Path $script:out 'stellaris_mt_save_parallel.before.ini'
                Copy-Item -LiteralPath $list -Destination $script:listBackup
            }
            [IO.File]::WriteAllText($list, "# The owner's sitting: the save sections the Star found clean (star_go.json).`n" + ($sections -join "`n") + "`n",
                                    (New-Object System.Text.UTF8Encoding($false)))
            $script:listWritten = $list
        }
    } catch {
        $go.status = "refused: $($_.Exception.Message); the release defaults alone"
    }
    Write-Log 'star go' $go
    Save-Summary
}

function Invoke-Step([string]$Id) {
    $step = [ordered]@{ status = 'running'; injection = $null; run = $null; stats = $null; cpu = $null; sampler = $null; a3_log = $null; save_watch = $null; save = $null }
    $script:summary.steps[$Id] = $step
    $folder = Join-Path $script:out "step_$Id"
    New-Item -ItemType Directory -Path $folder -Force | Out-Null
    switch ($Id) {
        'A' { $title = 'Step A of the sitting: the vanilla game'; $mask = $null; $watch = $null; $days = $script:ProfileDays; $speed = 'the fastest speed'; $sample = $true }
        'B' { $title = 'Step B of the sitting: the modded game'; $mask = $script:masks.release; $watch = $null; $days = $script:ProfileDays; $speed = 'the fastest speed'; $sample = $true }
        'C' { $title = 'Step C of the sitting: the A3 diagnostic'; $mask = $script:masks.diagnostic; $watch = $script:watchChoice; $days = $script:DiagnosticDays; $speed = 'NORMAL speed'; $sample = $false }
    }
    $process = $null; $handle = [IntPtr]::Zero; $threads = $null
    try {
        Copy-Item -LiteralPath $script:pristine -Destination $script:playCopy -Force
        if ((Hash $script:playCopy) -ne $script:before.save_sha256) { throw 'The save copy for this step does not match the save.' }
        Set-Control 'paused'
        Tell-Owner "$title`nStart Stellaris and load the save named smt_sitting (in the same list as your campaign).`nWhen it has loaded, leave it PAUSED, then press Enter here." -Enter
        if ($script:DryRun) { Start-Process -FilePath $script:GameExe -ArgumentList "`"$($script:ControlFile)`"" | Out-Null }
        $process = Wait-Game
        if ((Hash $process.Path) -ne $script:ExpectedSha256) { throw "The running stellaris.exe ($($process.Path)) is not the build this kit was made for." }
        $handle = [SittingClock]::Open($process.Id)
        if ($handle -eq [IntPtr]::Zero) { throw 'Cannot read the game process.' }
        $module = $process.MainModule.BaseAddress.ToInt64()
        $deadline = (Get-Date).AddSeconds(60)
        while ((Read-Date $handle $module) -eq [long]::MinValue) {
            if ((Get-Date) -gt $deadline) { throw 'The game date cannot be read: is the save loaded?' }
            Start-Sleep -Milliseconds 100
        }
        # Warm-up, in every step alike: the first days after a load do the load's own work, and the DLL is injected
        # into a game that has run (research/A3 Diagnostic Run.md, PROFILING.md).
        Tell-Owner "Unpause the game at $speed (top right). Do not touch it until told."
        Set-Control "run:$($script:FakeDayMs)"
        $warm = Run-Days $process $handle $module $script:WarmupDays $script:WaitSeconds
        Write-Log 'warmup' @{ step = $Id; ended = $warm.ended; days = $warm.days }
        if ($warm.ended -ne 'done') { throw "Warm-up ended: $($warm.ended)" }
        if ($mask) {
            Tell-Owner 'Pause the game now (Space), then press Enter here.' -Enter
            Set-Control 'paused'
            if (-not (Wait-Paused $handle $module)) { throw 'The game did not stay paused; nothing was injected.' }
            $a3 = Join-Path $script:build 'stellaris_mt_a3.jsonl'
            $a3Start = $(if (Test-Path -LiteralPath $a3) { (Get-Item -LiteralPath $a3).Length } else { 0 })
            # The save watch's own line (M-67): the DLL appends one per watched save, beside itself.
            $saveWatch = Join-Path $script:build 'stellaris_mt_save_watch.jsonl'
            if ($watch) { $step.save_watch = @{ path = $saveWatch; start_byte = $(if (Test-Path -LiteralPath $saveWatch) { (Get-Item -LiteralPath $saveWatch).Length } else { 0 }) } }
            $arguments = @("$($process.Id)", $script:dll, $mask, '0')
            if ($watch) { $arguments += $watch }
            $injected = Invoke-Native $script:Injector $arguments
            $output = $injected.text
            $code = $injected.code
            $output | Set-Content -LiteralPath (Join-Path $folder 'injector_output.txt') -Encoding UTF8
            $ok = $code -eq 0 -and $output -match '"completed":true' -and $output -match '"initialization_status":0'
            $step.injection = [ordered]@{ arguments = $arguments; exit_code = $code; output = $output.Trim(); loaded = $ok }
            Write-Log 'injection' $step.injection
            if (-not $ok) { throw "The injector did not load the DLL (exit $code)." }
            $step.a3_log = @{ path = $a3; start_byte = $a3Start }
            Tell-Owner "Unpause the game at $speed. Do not touch it until told."
            Set-Control "run:$($script:FakeDayMs)"
        } else {
            Write-Log 'no injection' @{ step = $Id }
        }
        $samplerProcess = $null
        $run = $null
        # The timed window starts on the first new day.
        $first = Run-Days $process $handle $module 1 $script:WaitSeconds
        if ($first.ended -ne 'done') { throw "The game did not run: $($first.ended)" }
        if ($sample) {
            $samples = Join-Path $folder "samples_$Id.jsonl"
            $samplerProcess = Start-Process -FilePath $script:sampler -ArgumentList @("$($process.Id)", "$($script:SampleSeconds)", "$($script:SampleIntervalMs)", "`"$samples`"") `
                                            -PassThru -NoNewWindow -RedirectStandardOutput (Join-Path $folder 'sampler_stdout.txt') -RedirectStandardError (Join-Path $folder 'sampler_stderr.txt')
            $null = $samplerProcess.Handle  # keeps the handle, so the exit code can be read once it ends
        }
        # The threads are listed after the injection, so the DLL's own workers count in the process total.
        $threads = [SittingThreads]::Open($process.Id)
        $run = Run-Days $process $handle $module $days $script:StallSeconds $threads
        if ($samplerProcess) {
            if (-not $samplerProcess.HasExited) { Tell-Owner 'Keep the game running: the capture is finishing.' }
            $samplerProcess.WaitForExit()
            $step.sampler = [ordered]@{ exit_code = $samplerProcess.ExitCode; file = "samples_$Id.jsonl" }
        }
        # Step C: one save, so the save watch sees every section once. The new .sav file in the save's folder is the sign it
        # is written; its size standing still for a second is the sign it is whole.
        if ($Id -eq 'C' -and $run.ended -eq 'done') {
            $known = @((Folder-State $script:saveFolder).Keys)
            Tell-Owner "Now save the game once: pause (Space), press Esc, click Save Game, keep the name it offers, click Save.`nWhen the game shows the save is done, press Enter here." -Enter
            Set-Control 'save'
            $step.save = Wait-NewSave $known
            Write-Log 'save' $step.save
            Set-Control 'paused'
        }
        $step.cpu = Cpu-Stats $run $threads
        $run.Remove('readings')
        $step.run = $run
        $step.stats = Day-Stats $run
        Write-Log 'run' @{ step = $Id; ended = $run.ended; days = $run.days; stats = $step.stats; cpu = $step.cpu }
        $step.status = $(if ($run.ended -eq 'done') { 'passed' } elseif ($Id -eq 'C' -and $run.ended -eq 'stalled') { 'stopped: a game day took over a minute (a finding)' } else { $run.ended })
    } catch {
        $step.status = "failed: $($_.Exception.Message)"
        Write-Log 'step failed' @{ step = $Id; error = $_.Exception.Message }
    } finally {
        if ($process -and -not $process.HasExited) {
            Tell-Owner 'Pause the game, then close it (Esc menu, Quit, Exit to desktop). Do not save.'
            Set-Control 'close'
            if (-not $process.WaitForExit($script:WaitSeconds * 1000)) { $step.status += '; the game was not closed in time' }
        }
        if ($handle -ne [IntPtr]::Zero) { [SittingClock]::Close($handle) }
        if ($threads) { [SittingThreads]::Close($threads) }
        if ($step.a3_log -and (Test-Path -LiteralPath $step.a3_log.path)) {
            $bytes = [IO.File]::ReadAllBytes($step.a3_log.path)
            $new = $bytes.Length - $step.a3_log.start_byte
            if ($new -gt 0) {
                $slice = New-Object byte[] $new
                [Array]::Copy($bytes, [long]$step.a3_log.start_byte, $slice, 0, $new)
                [IO.File]::WriteAllBytes((Join-Path $folder 'a3_combined.jsonl'), $slice)
            }
            $step.a3_log.new_bytes = $new
        }
        if ($step.save_watch -and (Test-Path -LiteralPath $step.save_watch.path)) {
            $bytes = [IO.File]::ReadAllBytes($step.save_watch.path)
            $new = $bytes.Length - $step.save_watch.start_byte
            if ($new -gt 0) {
                $slice = New-Object byte[] $new
                [Array]::Copy($bytes, [long]$step.save_watch.start_byte, $slice, 0, $new)
                [IO.File]::WriteAllBytes((Join-Path $folder 'save_watch.jsonl'), $slice)
            }
            $step.save_watch.new_bytes = $new
        }
        Collect-GameLogs $folder
        $step | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $folder 'result.json') -Encoding UTF8
        Save-Summary
    }
}

# ---- The steps, then the restore whatever happened ----
try {
    Tell-Owner "The test sitting has $($stepList.Count) game sessions. Each one: start the game, load smt_sitting, and do what this window says.`nIt asks you to save once, at the end of the diagnostic. Keep this window visible."
    for ($i = 0; $i -lt $stepList.Count; ++$i) {
        Invoke-Step $stepList[$i]
        # After the diagnostic, when the modded profile is still to come: analyse it now and wait for the Star's go.
        if ($stepList[$i] -eq 'C' -and @($stepList[($i + 1)..($stepList.Count)] | Where-Object { $_ -eq 'B' }).Count) {
            Analyze-A3
            Wait-StarGo
        }
    }
} finally {
    # The split's parallel list the go wrote beside the DLL goes, and one that was there before comes back.
    if ($listWritten) {
        Remove-Item -LiteralPath $listWritten -Force -ErrorAction SilentlyContinue
        if ($listBackup) { Copy-Item -LiteralPath $listBackup -Destination $listWritten -Force }
    }
    $after = [ordered]@{ settings_restored = $true; save_folder_restored = $true; removed = @(); restored = @(); game_sha256 = (Hash $GameExe);
                         game_folder_changes = @(); our_files_in_game_folder = @(); defender = 'not managed'; backup_deleted = $false }
    $summary.after = $after
    if (Get-Process -Name stellaris -ErrorAction SilentlyContinue) {
        Tell-Owner 'Close Stellaris now, please. The kit restores your files once it has closed.'
        Set-Control 'close'
        Wait-Process -Name stellaris -Timeout $WaitSeconds -ErrorAction SilentlyContinue
    }
    foreach ($entry in $before.settings.GetEnumerator()) {
        $path = Join-Path $Documents $entry.Key
        Copy-Item -LiteralPath (Join-Path $backup "documents\$($entry.Key)") -Destination $path -Force
        if ((Hash $path) -ne $entry.Value) { $after.settings_restored = $false }
    }
    $now = Folder-State $saveFolder
    foreach ($entry in $now.GetEnumerator()) {
        if (-not $before.save_folder_files.Contains($entry.Key)) { Remove-Item -LiteralPath (Join-Path $saveFolder $entry.Key) -Force; $after.removed += $entry.Key }
    }
    foreach ($entry in $before.save_folder_files.GetEnumerator()) {
        $path = Join-Path $saveFolder $entry.Key
        if (-not (Test-Path -LiteralPath $path) -or (Hash $path) -ne $entry.Value) {
            New-Item -ItemType Directory -Path (Split-Path -Parent $path) -Force | Out-Null
            Copy-Item -LiteralPath (Join-Path $backup "save_folder\$($entry.Key)") -Destination $path -Force
            $after.restored += $entry.Key
        }
        if ((Hash $path) -ne $entry.Value) { $after.save_folder_restored = $false }
    }
    $folderNow = Top-Level $gameFolder
    foreach ($entry in $folderNow.GetEnumerator()) {
        if (-not $before.game_folder.Contains($entry.Key) -or $before.game_folder[$entry.Key] -ne $entry.Value) { $after.game_folder_changes += $entry.Key }
    }
    foreach ($name in $before.game_folder.Keys) { if (-not $folderNow.Contains($name)) { $after.game_folder_changes += "$name (gone)" } }
    $after.our_files_in_game_folder = @($ourGameFiles | Where-Object { Test-Path -LiteralPath (Join-Path $gameFolder $_) })
    if ($before.defender -is [hashtable]) {
        foreach ($path in $defenderPaths) { Remove-MpPreference -ExclusionPath $path }
        $after.defender = @{ removed = $defenderPaths }
    }
    $verified = $after.settings_restored -and $after.save_folder_restored -and $after.game_sha256 -eq $before.game_sha256
    if ($verified) {
        $size = (Get-ChildItem -LiteralPath $backup -File -Recurse | Measure-Object -Sum Length).Sum
        Remove-Item -LiteralPath $backup -Recurse -Force
        $after.backup_deleted = $true
        Write-Log 'backup deleted' @{ bytes = $size; reason = 'every file restored and verified by hash' }
    }
    Write-Log 'after' $after

    # ---- Reports (the Star reads them; a report that fails is recorded, not fatal) ----
    foreach ($id in @('A', 'B')) {
        $samples = Join-Path $out "step_$id\samples_$id.jsonl"
        if (Test-Path -LiteralPath $samples) {
            $report = Join-Path $out "step_$id\report_$id.json"
            $made = Invoke-Native $python @((Join-Path $projectRoot 'tools\profile_report.py'), '--samples', $samples, '--manifest', $manifestPath, '--output', $report)
            $summary.reports["profile_$id"] = [ordered]@{ exit_code = $made.code; output = $made.text }
        }
    }
    Analyze-A3
    $a = $summary.steps['A']; $b = $summary.steps['B']
    if ($a -and $b -and $a.stats -and $b.stats) {
        $summary.comparison = [ordered]@{ vanilla_seconds_per_day = $a.stats.mean_seconds_per_day; modded_seconds_per_day = $b.stats.mean_seconds_per_day
                                          speedup = $a.stats.mean_seconds_per_day / $b.stats.mean_seconds_per_day
                                          vanilla_main_thread_cpu_seconds_per_day = $null; modded_main_thread_cpu_seconds_per_day = $null
                                          main_thread_cpu_speedup = $null; main_thread_cycles_speedup = $null }
        # The simulation's cost, B against A, whatever the wall clock does (M-67).
        if ($a.cpu -and $b.cpu -and $b.cpu.main_thread_cpu_seconds_per_day -gt 0 -and $b.cpu.main_thread_cycles_per_day -gt 0) {
            $summary.comparison.vanilla_main_thread_cpu_seconds_per_day = $a.cpu.main_thread_cpu_seconds_per_day
            $summary.comparison.modded_main_thread_cpu_seconds_per_day = $b.cpu.main_thread_cpu_seconds_per_day
            $summary.comparison.main_thread_cpu_speedup = $a.cpu.main_thread_cpu_seconds_per_day / $b.cpu.main_thread_cpu_seconds_per_day
            $summary.comparison.main_thread_cycles_speedup = $a.cpu.main_thread_cycles_per_day / $b.cpu.main_thread_cycles_per_day
        }
    }
    $summary.finished = (Get-Date).ToString('o')
    $failed = @($summary.steps.Values | Where-Object { $_.status -notmatch '^(passed|stopped)' })
    $summary.status = $(if (-not $verified) { 'restore NOT verified' } elseif ($failed.Count) { 'finished with failed steps' } else { 'passed' })
    Save-Summary
    Write-Log 'finished' @{ status = $summary.status }
    if ($verified) {
        Tell-Owner "Done, thank you! Your settings, saves and game are back as they were (checked by hash).`nNothing to send: the Star reads $out"
    } else {
        Tell-Owner "Done, but the restore could not be verified. Do not delete $out\backup: it holds your files.`nThe Star reads $out"
    }
}
