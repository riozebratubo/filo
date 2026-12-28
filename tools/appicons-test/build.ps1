# Builds appicons_test.exe (tools\appicons-test\main.cpp) with the compiler and
# the flags the app's build uses, from the sources the icon reader needs and no
# more: src\appicons.cpp, miniz, zstd's decoder, and what is under them. Run
# from anywhere; the exe goes to -Out.
#
#   pwsh tools\appicons-test\build.ps1 [-Out <folder>] [-Dil <DIL checkout>]
#   <Out>\appicons_test.exe [want N] <file or folder>...
param([string]$Out = (Join-Path $env:TEMP 'filo-appicons-test'), [string]$Dil)
$ErrorActionPreference = 'Stop'
$filo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $Dil) { $Dil = Join-Path $filo '..\dil' }
$Dil = (Resolve-Path $Dil).Path
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -property installationPath
$clang = Join-Path $vs 'VC\Tools\Llvm\x64\bin\clang-cl.exe'
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force -Path $Out | Out-Null

$want = 'src\appicons.cpp', 'src\listing.cpp', 'src\win\listing_win.cpp', 'src\win\os_win.cpp',
        'src\win\sizes_win.cpp', 'src\win\disks.cpp', 'src\disks.cpp'
$src = @((Join-Path $PSScriptRoot 'main.cpp'), (Join-Path $PSScriptRoot '..\zip-test\stubs.cpp'))
foreach ($w in $want) { $p = Join-Path $filo $w; if (Test-Path $p) { $src += $p } }
$exe = Join-Path $Out 'appicons_test.exe'
$common = @('/nologo', '/DWIN32', '/D_WINDOWS', '/DNDEBUG', '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN', '/D_CRT_SECURE_NO_WARNINGS',
            '/D_HAS_EXCEPTIONS=0', '/DMINIZ_NO_STDIO', '/DMINIZ_NO_ZLIB_COMPATIBLE_NAMES', '-MT', '/O2', '/utf-8', '-Wno-format',
            "-I$filo", "-I$Dil", "/Fo$Out\")
function Invoke-Clang([string[]]$arguments) {
    $line = "call `"$vcvars`" >nul 2>&1 && `"$clang`" " + (($arguments | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join ' ')
    $log = cmd.exe /c $line 2>&1
    if ($LASTEXITCODE) { $log | Select-Object -Last 40 | Write-Host; throw 'appicons_test did not build' }
}
# miniz and zstd are C: compiled by themselves, then linked in.
Invoke-Clang ($common + @('/c', (Join-Path $filo 'third_party\miniz\miniz.c')))
Invoke-Clang ($common + @('/c', (Join-Path $filo 'third_party\zstd\zstddeclib.c')))
Invoke-Clang ($common + @('-std:c++17', '/GR-', '/EHs-c-', "/Fe$exe") + $src + @((Join-Path $Out 'miniz.obj'), (Join-Path $Out 'zstddeclib.obj')) +
              @('/link', 'shell32.lib', 'ole32.lib', 'mpr.lib', 'advapi32.lib', 'user32.lib', 'psapi.lib'))
"built $exe"
