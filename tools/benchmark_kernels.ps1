param(
    [string]$OutputPrefix = "$PSScriptRoot\..\research\private\byte_comparison_current",
    [string]$ReferenceSource = '',
    [string]$Toolchain = "$PSScriptRoot\..\.tools\llvm-mingw-20260826-ucrt-x86_64"
)
$ErrorActionPreference='Stop'
$projectRoot=(Resolve-Path -LiteralPath "$PSScriptRoot\..").Path
$compiler=Join-Path $Toolchain 'bin\clang++.exe'
$cCompiler=Join-Path $Toolchain 'bin\clang.exe'
$minhook=Join-Path $projectRoot 'third_party\minhook-1.3.4'
$benchBuild=Join-Path $projectRoot 'build\benchmark'
New-Item -ItemType Directory -Path $benchBuild -Force | Out-Null
$OutputPrefix=[IO.Path]::GetFullPath($OutputPrefix)
New-Item -ItemType Directory -Path ([IO.Path]::GetDirectoryName($OutputPrefix)) -Force | Out-Null
$report=[ordered]@{status='running';timestamp_utc=[DateTime]::UtcNow.ToString('o');game_launched=$false;inputs=@();executable_sha256=$null;csv_sha256=$null;error=$null}
$report | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$OutputPrefix.evidence.json" -Encoding utf8
try {
    $inputPaths=@("$projectRoot\tests\kernels_benchmark.cpp","$projectRoot\src\kernels.cpp","$projectRoot\src\kernels.hpp","$projectRoot\src\build_guard.cpp","$projectRoot\src\build_adapter.cpp","$projectRoot\research\private\kernels.bin","$projectRoot\tools\analyze_kernel_benchmark.py")
    if($ReferenceSource){$ReferenceSource=(Resolve-Path -LiteralPath $ReferenceSource).Path;$inputPaths+=$ReferenceSource}
    $report.inputs=@($inputPaths | ForEach-Object {[ordered]@{path=$_;sha256=(Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash.ToLowerInvariant()}})
    $objects=@()
    foreach($source in @('buffer.c','hook.c','trampoline.c','hde\hde64.c')) {
        $object=Join-Path $benchBuild ((Split-Path $source -Leaf)+'.o')
        & $cCompiler --target=x86_64-w64-mingw32 -O2 -c "$minhook\src\$source" -o $object
        if($LASTEXITCODE -ne 0){throw "Benchmark dependency build failed: $source"}
        $objects+=$object
    }
    $defines=@()
    if($ReferenceSource) {
        $referenceObject=Join-Path $benchBuild 'previous.o'
        & $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -Dsmt=smt_previous -I "$projectRoot\src" -c $ReferenceSource -o $referenceObject
        if($LASTEXITCODE -ne 0){throw 'Reference comparator build failed'}
        $objects+=$referenceObject;$defines+='-DSMT_BENCH_REFERENCE'
    }
    $executable=Join-Path $benchBuild 'kernels_benchmark.exe'
    & $compiler --target=x86_64-w64-mingw32 -std=c++20 -O2 -g -Wall -Wextra -static @defines -I "$projectRoot\src" -I "$minhook\include" "$projectRoot\tests\kernels_benchmark.cpp" "$projectRoot\src\kernels.cpp" "$projectRoot\src\build_guard.cpp" "$projectRoot\src\build_adapter.cpp" @objects -lbcrypt -o $executable
    if($LASTEXITCODE -ne 0){throw 'Comparator benchmark build failed'}
    $report.executable_sha256=(Get-FileHash -LiteralPath $executable -Algorithm SHA256).Hash.ToLowerInvariant()
    & $executable "$projectRoot\research\private\kernels.bin" "$OutputPrefix.csv"
    if($LASTEXITCODE -ne 0){throw 'Comparator benchmark failed'}
    & "$projectRoot\.venv\Scripts\python.exe" "$projectRoot\tools\analyze_kernel_benchmark.py" "$OutputPrefix.csv" --output "$OutputPrefix.json"
    if($LASTEXITCODE -ne 0){throw 'Comparator benchmark analysis failed'}
    foreach($benchmarkInput in $report.inputs) {
        if((Get-FileHash -LiteralPath $benchmarkInput.path -Algorithm SHA256).Hash.ToLowerInvariant() -ne $benchmarkInput.sha256){throw "Benchmark input changed: $($benchmarkInput.path)"}
    }
    $report.csv_sha256=(Get-FileHash -LiteralPath "$OutputPrefix.csv" -Algorithm SHA256).Hash.ToLowerInvariant()
    $report.status='completed'
} catch {
    $report.status='failed';$report.error=$_.Exception.Message;throw
} finally {
    $report.finished_utc=[DateTime]::UtcNow.ToString('o')
    $report | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$OutputPrefix.evidence.json" -Encoding utf8
}
