# Builds mtp_test.exe (tools\mtp-test\main.cpp) with the compiler and the flags
# the app's build uses, from the sources the phone and camera engine needs and
# no more: src\mtp.cpp and what is under it. Run from anywhere; the exe goes to
# -Out. -Filo: another tree's sources (an older commit checked out elsewhere),
# with this folder's main.cpp.
#
#   pwsh tools\mtp-test\build.ps1 [-Out <folder>] [-Dil <DIL checkout>] [-Filo <tree>]
param([string]$Out = (Join-Path $env:TEMP 'filo-mtp-test'), [string]$Dil, [string]$Filo)
$ErrorActionPreference = 'Stop'
$here = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $Filo) { $Filo = $here }
$Filo = (Resolve-Path $Filo).Path
if (-not $Dil) { $Dil = Join-Path $here '..\dil' }
$Dil = (Resolve-Path $Dil).Path
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -property installationPath
$clang = Join-Path $vs 'VC\Tools\Llvm\x64\bin\clang-cl.exe'
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force -Path $Out | Out-Null

# The engine and what is under it: whichever of these the tree has.
$want = 'src\mtp.cpp', 'src\win\mtp_wpd.cpp', 'src\listing.cpp', 'src\win\listing_win.cpp', 'src\win\os_win.cpp',
        'src\win\sizes_win.cpp', 'src\win\disks.cpp', 'src\disks.cpp', 'src\work.cpp'
$src = @((Join-Path $PSScriptRoot 'main.cpp'), (Join-Path $PSScriptRoot 'stubs.cpp'))
foreach ($w in $want) { $p = Join-Path $Filo $w; if (Test-Path $p) { $src += $p } }
$exe = Join-Path $Out 'mtp_test.exe'
$common = @('/nologo', '/DWIN32', '/D_WINDOWS', '/DNDEBUG', '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN', '/D_CRT_SECURE_NO_WARNINGS',
            '/D_HAS_EXCEPTIONS=0', '-MT', '/O2', '/utf-8', '-Wno-format', "-I$Filo", "-I$Dil", "/Fo$Out\")
$line = "call `"$vcvars`" >nul 2>&1 && `"$clang`" " +
        ((($common + @('-std:c++17', '/GR-', '/EHs-c-', "/Fe$exe") + $src +
           @('/link', 'shell32.lib', 'ole32.lib', 'oleaut32.lib', 'mpr.lib', 'advapi32.lib', 'user32.lib', 'psapi.lib',
             'PortableDeviceGuids.lib', 'propsys.lib')) |
          ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join ' ')
$log = cmd.exe /c $line 2>&1
if ($LASTEXITCODE) { $log | Select-Object -Last 40 | Write-Host; throw 'mtp_test did not build' }
"built $exe"
