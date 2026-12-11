<#
The release folder (I4): the three files a player puts beside stellaris.exe, from one build folder, with
SHA256SUMS and the player's RELEASE_README.md. It does not zip and does not publish: a release is published separately.

    powershell -NoProfile -ExecutionPolicy Bypass -File tools\package_release.ps1 -BuildDirectory build-merged

It packages only a build whose DLL has a passing suite record (tools\test.ps1 writes
research\private\<BuildId>\validation_<build folder name>.json), so a release carries the bytes the suite tested: the
files are copied, never rebuilt or stripped, and each copy is checked against its source by hash.

The output folder (release\ by default, ignored by git) holds this script's files only. Every run replaces them; a
folder that holds anything else is refused, so nothing else is overwritten. RELEASE_README.md is the project's
docs/RELEASE_README.md without its draft note, plus the version, the game build and the files' SHA-256. SHA256SUMS has one
`<sha256>  <name>` line per file, sorted by name, in the format `sha256sum -c` reads.

tests\test_package_release.py runs it against a stand-in build folder.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$BuildDirectory,
    # The release folder; the default is release\ at the project root.
    [string]$OutputDirectory,
    [string]$BuildId = '4_6_0_6b23d65a',
    # The suite's record for this build folder; the default is where tools\test.ps1 writes it.
    [string]$ValidationRecord,
    # The stable release: its winmm.dll is the stable loader the build made beside its own (winmm_stable.dll, which
    # every build makes and the suite's loader test runs), which reads no settings file and starts the build's fixed
    # set; the package holds no stellaris_mt.ini. Package a normal build: on a tools\build.ps1 -Stable build the
    # suite's loader test has no settings-file loader to test, so it has no passing record.
    [switch]$Stable
)
$ErrorActionPreference = 'Stop'
$projectRoot = (Resolve-Path -LiteralPath "$PSScriptRoot\..").Path
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$playerFiles = $(if ($Stable) { @('winmm.dll', 'stellaris_mt.dll') } else { @('winmm.dll', 'stellaris_mt.dll', 'stellaris_mt.ini') })
$releaseFiles = @($playerFiles + 'RELEASE_README.md' + 'SHA256SUMS')
# Every file either kind of release holds: a run replaces any of them, and refuses a folder holding anything else.
$anyReleaseFiles = @('winmm.dll', 'stellaris_mt.dll', 'stellaris_mt.ini', 'RELEASE_README.md', 'SHA256SUMS')

function Hash([string]$Path) {
    $stream = [IO.File]::OpenRead($Path)
    try { ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($stream)) -replace '-', '').ToLowerInvariant() }
    finally { $stream.Dispose() }
}

# Each release file's source in the build folder: the stable release's winmm.dll is the build's stable loader.
$sources = @{}
foreach ($name in $playerFiles) { $sources[$name] = $name }
if ($Stable) { $sources['winmm.dll'] = 'winmm_stable.dll' }
foreach ($name in $playerFiles) {
    if (-not (Test-Path -LiteralPath (Join-Path $build $sources[$name]))) { throw "$build has no $($sources[$name]). Build it first: tools\build.ps1" }
}
if (-not $ValidationRecord) {
    $ValidationRecord = Join-Path $projectRoot "research\private\$BuildId\validation_$(Split-Path -Leaf $build).json"
}
if (-not (Test-Path -LiteralPath $ValidationRecord)) { throw "No suite record for this build ($ValidationRecord). Run tools\test.ps1 on it first." }
$record = [IO.File]::ReadAllText($ValidationRecord) | ConvertFrom-Json
$dllSha = Hash (Join-Path $build 'stellaris_mt.dll')
if ($record.status -ne 'passed') { throw "The suite record $ValidationRecord reads '$($record.status)', not passed." }
if ($record.dll_sha256 -ne $dllSha) { throw "The suite record $ValidationRecord tested DLL $($record.dll_sha256), not this build's $dllSha." }
if ($record.build_id -ne $BuildId) { throw "The suite record $ValidationRecord is for $($record.build_id), not $BuildId." }

# Windows PowerShell leaves $PSScriptRoot empty in a parameter's default, so the default is resolved here.
if (-not $OutputDirectory) { $OutputDirectory = Join-Path $projectRoot 'release' }
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$out = (Resolve-Path -LiteralPath $OutputDirectory).Path
$foreign = @(Get-ChildItem -LiteralPath $out -Force | Where-Object { $_.PSIsContainer -or $anyReleaseFiles -notcontains $_.Name })
if ($foreign.Count) { throw "$out holds files this script did not make ($($foreign.Name -join ', ')). Nothing was changed." }
# Cleared first, so a run that fails part way never leaves the last SHA256SUMS beside files it does not describe (and a
# stable run leaves no settings file from an earlier release).
foreach ($name in $anyReleaseFiles) { Remove-Item -LiteralPath (Join-Path $out $name) -Force -ErrorAction SilentlyContinue }

$sums = [ordered]@{}
foreach ($name in $playerFiles) {
    $from = Join-Path $build $sources[$name]
    $to = Join-Path $out $name
    Copy-Item -LiteralPath $from -Destination $to
    $sha = Hash $to
    if ($sha -ne (Hash $from)) { throw "The copy of $name does not match $from." }
    $sums[$name] = $sha
}

# The player's readme: the draft note at its top goes, and the release's own facts come last.
$version = [IO.File]::ReadAllText((Join-Path $projectRoot 'VERSION')).Trim()
# Read as UTF-8 (the text is not ASCII); Windows PowerShell's Get-Content would read it as ANSI.
$readme = [IO.File]::ReadAllText((Join-Path $projectRoot 'docs\RELEASE_README.md'))
$readme = [regex]::Replace($readme, '\A\s*<!--.*?-->\s*', '', 'Singleline')
$newline = $(if ($readme.Contains("`r`n")) { "`r`n" } else { "`n" })
$facts = @('', '## This release', '', "Version $version, for $($record.game_label). SHA-256 of each file:", '', '| File | SHA-256 |', '|---|---|')
if ($Stable) {
    $stableLine = "Version $version (stable), for $($record.game_label). This build reads no stellaris_mt.ini: it starts " +
        'its fixed set of features with their built-in settings. SHA-256 of each file:'
    $facts = @('', '## This release', '', $stableLine, '', '| File | SHA-256 |', '|---|---|')
}
$facts += @($playerFiles | ForEach-Object { "| ``$_`` | ``$($sums[$_])`` |" })
$readme = $readme.TrimEnd() + $newline + ($facts -join $newline) + $newline
$utf8 = New-Object System.Text.UTF8Encoding($false)
[IO.File]::WriteAllText((Join-Path $out 'RELEASE_README.md'), $readme, $utf8)
$sums['RELEASE_README.md'] = Hash (Join-Path $out 'RELEASE_README.md')

$lines = @($sums.Keys | Sort-Object { $_ } -CaseSensitive | ForEach-Object { "$($sums[$_])  $_" })
[IO.File]::WriteAllText((Join-Path $out 'SHA256SUMS'), (($lines -join "`n") + "`n"), $utf8)

[ordered]@{ release = $out; version = $version; build = $build; validation_record = $ValidationRecord; files = $sums } | ConvertTo-Json -Depth 4
