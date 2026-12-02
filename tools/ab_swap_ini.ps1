<#
Puts one settings profile from tools\ab_profiles.py in the game folder, for an A/B test of the game's difficulty.

    tools\ab_swap_ini.ps1 -Profile off_piece_diplomacy -ProfileDirectory <folder ab_profiles.py wrote> [-GameDirectory <game>]
    tools\ab_swap_ini.ps1 -Restore -ProfileDirectory <folder> [-GameDirectory <game>]

- The game must be closed: the game reads stellaris_mt.ini when it starts.
- The first swap copies the installed stellaris_mt.ini to stellaris_mt.ini.ab_original, once, and checks it is the file
  the profiles were made from (profiles.json). If it is not, the profiles belong to another install: make them again.
- The profile is copied over stellaris_mt.ini and its SHA-256 checked against profiles.json.
- -Restore puts the original back and checks it. The backup is kept.
Only these two files in the game folder are written. No window opens, and nothing is started.
#>
param(
    [string]$Profile,
    [Parameter(Mandatory = $true)][string]$ProfileDirectory,
    [string]$GameDirectory = 'D:\SteamLibrary\steamapps\common\Stellaris',
    [switch]$Restore
)
$ErrorActionPreference = 'Stop'
function Get-Sha([string]$Path) { (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }

$ini = Join-Path $GameDirectory 'stellaris_mt.ini'
$backup = Join-Path $GameDirectory 'stellaris_mt.ini.ab_original'
$listing = Join-Path $ProfileDirectory 'profiles.json'
if (-not (Test-Path -LiteralPath $listing)) { throw "No profiles.json in $ProfileDirectory; run tools\ab_profiles.py first." }
$profiles = Get-Content -LiteralPath $listing -Raw | ConvertFrom-Json
if (-not (Test-Path -LiteralPath $ini)) { throw "No stellaris_mt.ini in $GameDirectory." }

$game = (Resolve-Path -LiteralPath (Join-Path $GameDirectory 'stellaris.exe') -ErrorAction SilentlyContinue)
$running = Get-Process -Name 'stellaris' -ErrorAction SilentlyContinue | Where-Object { $game -and $_.Path -eq $game.Path }
if ($running) { throw 'The game is running. Close it first: it reads stellaris_mt.ini only when it starts.' }

if (-not (Test-Path -LiteralPath $backup)) {
    if ((Get-Sha $ini) -ne $profiles.source.sha256) {
        throw 'The installed stellaris_mt.ini is not the file the profiles were made from. Make them again with tools\ab_profiles.py.'
    }
    Copy-Item -LiteralPath $ini -Destination $backup
    Write-Output "Backed up the installed settings to $backup"
} elseif ((Get-Sha $backup) -ne $profiles.source.sha256) {
    throw "The backup $backup is not the file the profiles were made from. Restore it by hand or make the profiles again from it."
}

if ($Restore) {
    Copy-Item -LiteralPath $backup -Destination $ini -Force
    if ((Get-Sha $ini) -ne $profiles.source.sha256) { throw 'The restored file does not match the backup.' }
    Write-Output 'Restored the installed settings (the backup is kept).'
    exit 0
}

if (-not $Profile) { throw 'Name a profile, or use -Restore.' }
$entry = $profiles.profiles.$Profile
if (-not $entry) { throw "No profile '$Profile'. Profiles: $(($profiles.profiles.PSObject.Properties.Name) -join ', ')" }
$source = Join-Path $ProfileDirectory $entry.file
if ((Get-Sha $source) -ne $entry.sha256) { throw "$source was changed after it was made." }
Copy-Item -LiteralPath $source -Destination $ini -Force
if ((Get-Sha $ini) -ne $entry.sha256) { throw 'The copied file does not match the profile.' }
$off = if ($entry.turns_off.Count) { "$($entry.turns_off.Count) feature(s) off" } else { 'as installed' }
Write-Output "Profile $Profile is in place ($off). Start the game; stellaris_mt.log shows the active features."
