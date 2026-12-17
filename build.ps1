param(
    [switch]$Test,
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$build = Join-Path $root 'build'

$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) {
    throw "vcvars64.bat not found: $vcvars"
}

if ($Clean -and (Test-Path $build)) {
    Remove-Item $build -Recurse -Force
}

$steps = @(
    "call `"$vcvars`" >nul",
    "cmake -S `"$root`" -B `"$build`" -G Ninja -DCMAKE_BUILD_TYPE=Release",
    "cmake --build `"$build`""
)

if ($Test) {
    $steps += "ctest --test-dir `"$build`" --output-on-failure"
}

$command = $steps -join ' && '
cmd /c $command
exit $LASTEXITCODE
