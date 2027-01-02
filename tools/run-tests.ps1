# Builds and runs Filo's tests (tests\README.md) with Visual Studio's own CMake, which need not
# be on the path:
#
#   pwsh tools\run-tests.ps1 [-Out <build folder>] [-Only <name pattern>]
#
# The DIL checkout is found as the app's is (DIL_ROOT, dil-root.txt, ..\dil).
param(
    [string] $Out = '',
    [string] $Only = ''
)
$ErrorActionPreference = 'Stop'
$filo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if (-not $Out) { $Out = Join-Path $filo 'build\tests' }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -prerelease -property installationPath
$bin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
$cmake = Join-Path $bin 'cmake.exe'
$ctest = Join-Path $bin 'ctest.exe'
if (-not (Test-Path $cmake)) { throw "no cmake under $vs" }
& $cmake -S (Join-Path $filo 'tests') -B $Out -A x64 | Select-Object -Last 3
if ($LASTEXITCODE) { throw 'configure failed' }
& $cmake --build $Out --config Release 2>&1 | Select-String -Pattern 'error|FAILED|\.exe$' | Select-Object -Last 40
if ($LASTEXITCODE) { throw 'build failed' }
$more = @()
if ($Only) { $more = @('-R', $Only) }
& $ctest --test-dir $Out -C Release -L dil --output-on-failure @more
exit $LASTEXITCODE
