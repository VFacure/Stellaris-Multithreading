<#
The release folder (I4): the three files a player puts beside stellaris.exe, from one build folder, with
SHA256SUMS and the player's RELEASE_README.md. It does not zip and does not publish: a release is published separately.

    powershell -NoProfile -ExecutionPolicy Bypass -File tools\package_release.ps1 -BuildDirectory build-merged

It packages only a build whose DLL has a passing suite record (tools\test.ps1 writes
research\private\<BuildId>\validation_<build folder name>.json), so a release carries the bytes the suite tested: the
files are copied, never rebuilt or stripped, and each copy is checked against its source by hash.

A stable release (-Stable) is for every game build whose adapter has a stable set, read from src\adapters (the stable
start refuses any other build): one DLL serves them all and tells them apart by the game's SHA-256. It needs a passing
suite record of this DLL on each of those builds, and its readme names them all.

    powershell -NoProfile -ExecutionPolicy Bypass -File tools\package_release.ps1 -BuildDirectory build-merged -Stable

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
    # The game build of a normal release. A stable release is for every build with a stable set instead.
    [string]$BuildId = '4_6_0_6b23d65a',
    # The suite's record for this build folder; the default is where tools\test.ps1 writes it. Not with -Stable, which
    # needs one record for each build it is for.
    [string]$ValidationRecord,
    # Where tools\test.ps1 writes its records, each at <build id>\validation_<build folder name>.json; the default is
    # research\private at the project root.
    [string]$ValidationRoot,
    # The stable release: its winmm.dll is the stable loader the build made beside its own (winmm_stable.dll, which
    # every build makes and the suite's loader test runs), which reads no settings file and starts the build's fixed
    # set; the package holds no stellaris_mt.ini. Package a normal build: on a tools\build.ps1 -Stable build the
    # suite's loader test has no settings-file loader to test, so it has no passing record. Its records are read from
    # -ValidationRoot, one for each build with a stable set.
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

# The builds a stable release is for: each build in the adapters' registry (supported_builds) whose adapter has a
# stable set, the newest game version first, with the adapter's game label. tools\generate_build_adapters.py writes a
# build's stable set (its manifest's `stable` list) as the last two words of its BuildAdapter, and nothing for a build
# without one; the stable start refuses a build whose two words are zero.
function Get-StableBuilds {
    $adapters = Join-Path $projectRoot 'src\adapters'
    $registry = [IO.File]::ReadAllText((Join-Path $adapters 'build_adapters.generated.hpp'))
    $list = [regex]::Match($registry, 'supported_builds\[\]\s*=\s*\{([^}]*)\}')
    if (-not $list.Success) { throw 'src\adapters\build_adapters.generated.hpp has no supported_builds list.' }
    $builds = @()
    foreach ($entry in [regex]::Matches($list.Groups[1].Value, 'adapters::build_(\w+)')) {
        $id = $entry.Groups[1].Value
        $text = [IO.File]::ReadAllText((Join-Path $adapters "$id\adapter.generated.hpp"))
        $literal = [regex]::Match($text, "BuildAdapter build_$id\{\s*""$id"",""([^""]+)"",""[0-9a-f]{64}""[\s\S]*?\r?\n\};")
        if (-not $literal.Success) { throw "src\adapters\$id\adapter.generated.hpp has no BuildAdapter for $id." }
        $words = [regex]::Match($literal.Value, ',\s*(0x[0-9a-f]+|\d+)ull,\s*(0x[0-9a-f]+|\d+)ull\s*\r?\n\};\z')
        if (-not $words.Success -or ($words.Groups[1].Value -match '^(0x)?0+$' -and $words.Groups[2].Value -match '^(0x)?0+$')) { continue }
        $number = [regex]::Match($id, '^(\d+)_(\d+)_(\d+)_')
        $version = [version]'0.0.0'
        if ($number.Success) { $version = [version]"$($number.Groups[1].Value).$($number.Groups[2].Value).$($number.Groups[3].Value)" }
        $builds += [pscustomobject]@{ id = $id; label = $literal.Groups[1].Value; version = $version }
    }
    if (-not $builds.Count) { throw 'No build in src\adapters has a stable set, so a stable release would be for none.' }
    @($builds | Sort-Object version -Descending)
}

# A passing suite record of this build folder's DLL on one game build.
function Assert-Record([string]$Path, [string]$Id) {
    if (-not (Test-Path -LiteralPath $Path)) { throw "No suite record for this build on $Id ($Path). Run tools\test.ps1 on it first." }
    $record = [IO.File]::ReadAllText($Path) | ConvertFrom-Json
    if ($record.status -ne 'passed') { throw "The suite record $Path reads '$($record.status)', not passed." }
    if ($record.dll_sha256 -ne $dllSha) { throw "The suite record $Path tested DLL $($record.dll_sha256), not this build's $dllSha." }
    if ($record.build_id -ne $Id) { throw "The suite record $Path is for $($record.build_id), not $Id." }
    $record
}

# Each release file's source in the build folder: the stable release's winmm.dll is the build's stable loader.
$sources = @{}
foreach ($name in $playerFiles) { $sources[$name] = $name }
if ($Stable) { $sources['winmm.dll'] = 'winmm_stable.dll' }
foreach ($name in $playerFiles) {
    if (-not (Test-Path -LiteralPath (Join-Path $build $sources[$name]))) { throw "$build has no $($sources[$name]). Build it first: tools\build.ps1" }
}
if (-not $ValidationRoot) { $ValidationRoot = Join-Path $projectRoot 'research\private' }
$dllSha = Hash (Join-Path $build 'stellaris_mt.dll')
if ($Stable) {
    if ($ValidationRecord) {
        throw ('A stable release needs a suite record for each build it is for: give -ValidationRoot (the folder ' +
            'holding <build id>\validation_<build folder name>.json), not -ValidationRecord.')
    }
    $games = @(Get-StableBuilds)
    $recordPaths = @($games | ForEach-Object { Join-Path $ValidationRoot "$($_.id)\validation_$(Split-Path -Leaf $build).json" })
    for ($i = 0; $i -lt $games.Count; $i++) { $null = Assert-Record $recordPaths[$i] $games[$i].id }
    $gameLabels = @($games | ForEach-Object { $_.label })
} else {
    if (-not $ValidationRecord) { $ValidationRecord = Join-Path $ValidationRoot "$BuildId\validation_$(Split-Path -Leaf $build).json" }
    $record = Assert-Record $ValidationRecord $BuildId
    $recordPaths = @($ValidationRecord)
    $gameLabels = @($record.game_label)
}
# "A", "A and B", "A, B and C".
$forGames = $gameLabels[-1]
if ($gameLabels.Count -gt 1) { $forGames = ($gameLabels[0..($gameLabels.Count - 2)] -join ', ') + ' and ' + $gameLabels[-1] }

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
$facts = @('', '## This release', '', "Version $version, for $forGames. SHA-256 of each file:", '', '| File | SHA-256 |', '|---|---|')
if ($Stable) {
    $stableLine = "Version $version (stable), for $forGames. "
    if ($gameLabels.Count -gt 1) { $stableLine += 'The same files serve each of them: the extension tells them apart by the game''s SHA-256. ' }
    $stableLine += 'This build reads no stellaris_mt.ini: it starts its fixed set of features with their built-in settings. SHA-256 of each file:'
    $facts = @('', '## This release', '', $stableLine, '', '| File | SHA-256 |', '|---|---|')
}
$facts += @($playerFiles | ForEach-Object { "| ``$_`` | ``$($sums[$_])`` |" })
$readme = $readme.TrimEnd() + $newline + ($facts -join $newline) + $newline
$utf8 = New-Object System.Text.UTF8Encoding($false)
[IO.File]::WriteAllText((Join-Path $out 'RELEASE_README.md'), $readme, $utf8)
$sums['RELEASE_README.md'] = Hash (Join-Path $out 'RELEASE_README.md')

$lines = @($sums.Keys | Sort-Object { $_ } -CaseSensitive | ForEach-Object { "$($sums[$_])  $_" })
[IO.File]::WriteAllText((Join-Path $out 'SHA256SUMS'), (($lines -join "`n") + "`n"), $utf8)

[ordered]@{ release = $out; version = $version; build = $build; games = $gameLabels; validation_records = $recordPaths; files = $sums } |
    ConvertTo-Json -Depth 4
