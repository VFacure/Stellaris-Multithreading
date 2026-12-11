$ErrorActionPreference = 'Stop'
$projectRoot = (Resolve-Path -LiteralPath "$PSScriptRoot\..").Path
New-Item -ItemType Directory -Path "$projectRoot\.tools" -Force | Out-Null
if (-not (Test-Path -LiteralPath "$projectRoot\.venv\Scripts\python.exe")) {
    python -m venv "$projectRoot\.venv"
    if ($LASTEXITCODE -ne 0) { throw 'Python environment creation failed' }
}
& "$projectRoot\.venv\Scripts\python.exe" -m pip install -r "$projectRoot\tools\requirements.txt"
if ($LASTEXITCODE -ne 0) { throw 'Python dependency installation failed' }
$toolchain = "$projectRoot\.tools\llvm-mingw-20260826-ucrt-x86_64"
if (-not (Test-Path -LiteralPath "$toolchain\bin\clang++.exe")) {
    $archive = "$projectRoot\.tools\llvm-mingw.zip"
    Invoke-WebRequest -Uri 'https://github.com/mstorsjo/llvm-mingw/releases/download/20260826/llvm-mingw-20260826-ucrt-x86_64.zip' -OutFile $archive
    $digest = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($digest -ne 'ae601f4e0f72bbdf441ad2df8bb16f037e2e9251559ea6b37b4057aef39c06c3') { throw 'Toolchain archive digest mismatch' }
    Expand-Archive -LiteralPath $archive -DestinationPath "$projectRoot\.tools"
}
Write-Output 'Project-local tools ready. No game was launched.'
