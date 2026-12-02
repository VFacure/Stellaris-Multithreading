<#
Records the game's main thread while you play, and marks each hitch you feel with a hotkey.

    Double-click tools\stutter_record.cmd (it runs this script), or:
    powershell -ExecutionPolicy Bypass -File tools\stutter_record.ps1 [-Minutes 20] [-IntervalMs 10]

- Waits for Stellaris to be running, then starts the project's sampler (build-merged\smt_sample.exe) hidden, in
  10-minute pieces, for -Minutes in all, sampling every -IntervalMs milliseconds (10 is the sampler's minimum).
- Ctrl+Alt+M: a hitch. Each press writes the moment to markers.txt. Ctrl+Alt+Q: stop early.
- At the end (time up, Ctrl+Alt+Q, or the game closed) everything goes to
  research\private\stutter_recordings\<date and time>\ and one line says where.
The only window is the one you opened. The sampler runs hidden and never changes the game: it reads the stack of each
thread for an instant at every sample. tools\stutter_markers.py analyses a recording.
#>
param(
    [ValidateRange(1, 240)][int]$Minutes = 20,
    [ValidateRange(10, 1000)][int]$IntervalMs = 10,
    # For tests: the process name to record, the sampler, and where recordings go.
    [string]$ProcessName = 'stellaris',
    [string]$Sampler = (Join-Path $PSScriptRoot '..\build-merged\smt_sample.exe'),
    [string]$OutputRoot = (Join-Path $PSScriptRoot '..\research\private\stutter_recordings'),
    [int]$WaitForGameSeconds = 600,
    # For tests: record this many seconds instead of -Minutes, and leave the keyboard alone.
    [int]$Seconds = 0,
    [switch]$NoHotkeys,
    # For tests: write a marker this many milliseconds after each piece starts (no keyboard needed).
    # (comma-separated, so it passes through powershell -File).
    [string]$TestMarkersMs = ''
)
$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class HitchKeys {
    [StructLayout(LayoutKind.Sequential)] struct MSG { public IntPtr hwnd; public uint message; public UIntPtr wParam; public IntPtr lParam; public uint time; public int x; public int y; }
    [DllImport("user32.dll", SetLastError = true)] static extern bool RegisterHotKey(IntPtr hWnd, int id, uint modifiers, uint vk);
    [DllImport("user32.dll")] static extern bool UnregisterHotKey(IntPtr hWnd, int id);
    [DllImport("user32.dll")] static extern bool PeekMessage(out MSG msg, IntPtr hWnd, uint min, uint max, uint remove);
    [DllImport("kernel32.dll")] public static extern ulong GetTickCount64();
    const uint MOD_ALT = 1, MOD_CONTROL = 2, MOD_NOREPEAT = 0x4000, WM_HOTKEY = 0x312;
    public static bool Register() {
        return RegisterHotKey(IntPtr.Zero, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 0x4D) &&   // Ctrl+Alt+M: a hitch
               RegisterHotKey(IntPtr.Zero, 2, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 0x51);      // Ctrl+Alt+Q: stop
    }
    public static void Unregister() { UnregisterHotKey(IntPtr.Zero, 1); UnregisterHotKey(IntPtr.Zero, 2); }
    // 1 for a hitch, 2 for stop, 0 when no key was pressed.
    public static int Poll() {
        MSG m;
        while (PeekMessage(out m, IntPtr.Zero, WM_HOTKEY, WM_HOTKEY, 1)) {
            int id = (int)m.wParam.ToUInt64();
            if (id == 1 || id == 2) return id;
        }
        return 0;
    }
}
'@

$Sampler = [IO.Path]::GetFullPath($Sampler)
if (-not (Test-Path -LiteralPath $Sampler)) { throw "The sampler is missing: $Sampler. Build the project first (tools\build.ps1)." }

$span = if ($Seconds -gt 0) { "$Seconds seconds" } else { "$Minutes minutes" }
Write-Host "Stutter recorder: $span, a sample every $IntervalMs ms."
Write-Host 'Press Ctrl+Alt+M right after each hitch you feel. Ctrl+Alt+Q stops early.'

$game = $null
$waited = 0
while (-not $game) {
    $game = Get-Process -Name $ProcessName -ErrorAction SilentlyContinue | Sort-Object StartTime -Descending | Select-Object -First 1
    if ($game) { break }
    if ($waited -eq 0) { Write-Host 'Waiting for Stellaris to start...' }
    if ($waited -ge $WaitForGameSeconds) { throw "No $ProcessName process after $WaitForGameSeconds s." }
    Start-Sleep -Seconds 2
    $waited += 2
}
if (-not $NoHotkeys -and -not [HitchKeys]::Register()) { throw 'Ctrl+Alt+M or Ctrl+Alt+Q is taken by another program. Close it and try again.' }

$stamp = Get-Date -Format 'yyyy-MM-dd_HHmmss'
$work = Join-Path ([IO.Path]::GetTempPath()) "stutter_recording_$stamp"
New-Item -ItemType Directory -Path $work -Force | Out-Null
$markers = Join-Path $work 'markers.txt'
Set-Content -LiteralPath $markers -Value "# tick_ms`tlocal_time" -Encoding ascii
$pieces = @()
$hitches = 0
$stop = $false
$length = if ($Seconds -gt 0) { [uint64]$Seconds * 1000 } else { [uint64]$Minutes * 60000 }
$deadline = [HitchKeys]::GetTickCount64() + $length
$piece = 0
try {
    while (-not $stop -and [HitchKeys]::GetTickCount64() -lt $deadline -and -not $game.HasExited) {
        $left = [math]::Ceiling(($deadline - [HitchKeys]::GetTickCount64()) / 1000)
        $seconds = [int][math]::Min(600, [math]::Max(1, $left))
        $file = Join-Path $work ("samples_{0:D2}.jsonl" -f $piece)
        $launched = [HitchKeys]::GetTickCount64()
        $proc = Start-Process -FilePath $Sampler -ArgumentList @("$($game.Id)", "$seconds", "$IntervalMs", "`"$file`"") `
                              -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $work ("sampler_{0:D2}.stderr.txt" -f $piece)) `
                              -RedirectStandardOutput (Join-Path $work ("sampler_{0:D2}.stdout.txt" -f $piece))
        $null = $proc.Handle
        $pending = @($TestMarkersMs -split ',' | Where-Object { $_.Trim() } | ForEach-Object { [int]$_ } | Sort-Object)
        while (-not $proc.HasExited) {
            $key = if ($NoHotkeys) { 0 } else { [HitchKeys]::Poll() }
            $now = [HitchKeys]::GetTickCount64()
            if ($pending.Count -and $now - $launched -ge $pending[0]) { $key = 1; $pending = @($pending | Select-Object -Skip 1) }
            if ($key -eq 1) {
                $hitches++
                Add-Content -LiteralPath $markers -Value ("{0}`t{1}" -f $now, (Get-Date -Format 'HH:mm:ss.fff')) -Encoding ascii
                if (-not $NoHotkeys) { [Console]::Beep(880, 60) }
                Write-Host ("  hitch {0} marked at {1}" -f $hitches, (Get-Date -Format 'HH:mm:ss'))
            } elseif ($key -eq 2) {
                $stop = $true
                Stop-Process -Id $proc.Id -ErrorAction SilentlyContinue
                break
            }
            Start-Sleep -Milliseconds 20
        }
        $proc.WaitForExit()
        $exited = [HitchKeys]::GetTickCount64()
        # The sampler's times count from its own start; its last line gives the elapsed time, so its start in the
        # system tick (the markers' clock) is its exit less that. A piece stopped early has no last line.
        $elapsed = $null
        if (Test-Path -LiteralPath $file) {
            $last = Get-Content -LiteralPath $file -Tail 1
            if ($last -match '"type":"end","elapsed_ms":(\d+)') { $elapsed = [uint64]$Matches[1] }
        }
        $pieces += [ordered]@{ file = [IO.Path]::GetFileName($file); launched_tick = $launched; exited_tick = $exited
                               start_tick = $(if ($null -ne $elapsed) { $exited - $elapsed } else { $null })
                               exit_code = $proc.ExitCode }
        $piece++
    }
} finally {
    if (-not $NoHotkeys) { [HitchKeys]::Unregister() }
}

$recording = [ordered]@{
    schema_version = 1; process = $ProcessName; pid = $game.Id; interval_ms = $IntervalMs; minutes = $Minutes
    stopped = $(if ($stop) { 'Ctrl+Alt+Q' } elseif ($game.HasExited) { 'game closed' } else { 'time up' })
    hitches = $hitches; pieces = $pieces
}
$recording | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $work 'recording.json') -Encoding utf8
$destination = Join-Path ([IO.Path]::GetFullPath($OutputRoot)) $stamp
New-Item -ItemType Directory -Path $destination -Force | Out-Null
Get-ChildItem -LiteralPath $work -File | Move-Item -Destination $destination
Remove-Item -LiteralPath $work -Recurse -Force
Write-Host "Done: $hitches hitches marked, recording saved to $destination"
