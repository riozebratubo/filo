# Builds fastops_test.exe (tools\fastops-test\main.cpp) with the compiler and
# the flags the app's build uses, from the sources the engine needs and no
# more: src\fastops.cpp and, when the tree has them, the files it was split
# into. Run from anywhere; the exe goes to -Out.
#
#   pwsh tools\fastops-test\build.ps1 [-Out <folder>] [-Dil <DIL checkout>]
param([string]$Out = (Join-Path $env:TEMP 'filo-fastops-test'), [string]$Dil)
$ErrorActionPreference = 'Stop'
$filo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $Dil) { $Dil = Join-Path $filo '..\dil' }
$Dil = (Resolve-Path $Dil).Path
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -property installationPath
$clang = Join-Path $vs 'VC\Tools\Llvm\x64\bin\clang-cl.exe'
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force -Path $Out | Out-Null

# The engine and what is under it: whichever of these the tree has.
$want = 'src\fastops.cpp', 'src\win\fastops_win.cpp', 'src\listing.cpp', 'src\win\listing_win.cpp', 'src\win\os_win.cpp',
        'src\win\sizes_win.cpp', 'src\win\disks.cpp', 'src\disks.cpp'
$src = @((Join-Path $PSScriptRoot 'main.cpp'), (Join-Path $PSScriptRoot 'stubs.cpp'))
foreach ($w in $want) { $p = Join-Path $filo $w; if (Test-Path $p) { $src += $p } }
$exe = Join-Path $Out 'fastops_test.exe'
$args = @('/nologo', '/DWIN32', '/D_WINDOWS', '/DNDEBUG', '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN', '/D_CRT_SECURE_NO_WARNINGS',
          '/D_HAS_EXCEPTIONS=0', '-std:c++17', '-MT', '/O2', '/GR-', '/EHs-c-', '/utf-8', '-Wno-format',
          "-I$filo", "-I$Dil", "/Fo$Out\", "/Fe$exe") + $src +
        @('/link', 'shell32.lib', 'ole32.lib', 'mpr.lib', 'advapi32.lib', 'user32.lib', 'psapi.lib')
$line = "call `"$vcvars`" >nul 2>&1 && `"$clang`" " + (($args | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join ' ')
$log = cmd.exe /c $line 2>&1
if ($LASTEXITCODE) { $log | Select-Object -Last 40 | Write-Host; throw 'fastops_test did not build' }
"built $exe"
