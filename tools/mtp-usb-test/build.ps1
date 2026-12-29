# Builds mtp_usb_test.exe: the phone and camera engine (src\mtp.cpp) over Filo's
# own MTP-over-USB layer (src\posix\mtp_usb.cpp, what Linux and macOS use) and a
# phone made of code behind it (tools\mtp-usb-test\sim.cpp), with the test
# program of tools\mtp-test (main.cpp, stubs.cpp). On Windows, where the layer
# is not part of the app: it is plain C++ and builds anywhere, which is what
# lets it be run here at all. Run from anywhere; the exe goes to -Out.
#
#   pwsh tools\mtp-usb-test\build.ps1 [-Out <folder>] [-Dil <DIL checkout>]
param([string]$Out = (Join-Path $env:TEMP 'filo-mtp-usb-test'), [string]$Dil)
$ErrorActionPreference = 'Stop'
$Filo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $Dil) { $Dil = Join-Path $Filo '..\dil' }
$Dil = (Resolve-Path $Dil).Path
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -property installationPath
$clang = Join-Path $vs 'VC\Tools\Llvm\x64\bin\clang-cl.exe'
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force -Path $Out | Out-Null

$src = @((Join-Path $PSScriptRoot '..\mtp-test\main.cpp'), (Join-Path $PSScriptRoot '..\mtp-test\stubs.cpp'),
         (Join-Path $PSScriptRoot 'sim.cpp'))
foreach ($w in 'src\mtp.cpp', 'src\posix\mtp_usb.cpp', 'src\listing.cpp', 'src\win\listing_win.cpp', 'src\win\os_win.cpp',
               'src\win\sizes_win.cpp', 'src\win\disks.cpp') { $src += (Join-Path $Filo $w) }
# (How the engine starts its threads, src\work.h: not in a tree from before it.)
if (Test-Path (Join-Path $Filo 'src\work.cpp')) { $src += (Join-Path $Filo 'src\work.cpp') }
$exe = Join-Path $Out 'mtp_usb_test.exe'
$common = @('/nologo', '/DWIN32', '/D_WINDOWS', '/DNDEBUG', '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN', '/D_CRT_SECURE_NO_WARNINGS',
            '/D_HAS_EXCEPTIONS=0', '-MT', '/O2', '/utf-8', '-Wno-format', "-I$Filo", "-I$Dil", "/Fo$Out\")
$line = "call `"$vcvars`" >nul 2>&1 && `"$clang`" " +
        ((($common + @('-std:c++17', '/GR-', '/EHs-c-', "/Fe$exe") + $src +
           @('/link', 'shell32.lib', 'ole32.lib', 'oleaut32.lib', 'mpr.lib', 'advapi32.lib', 'user32.lib', 'psapi.lib',
             'propsys.lib')) |
          ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join ' ')
$log = cmd.exe /c $line 2>&1
if ($LASTEXITCODE) { $log | Select-Object -Last 60 | Write-Host; throw 'mtp_usb_test did not build' }
$log | Where-Object { $_ -match 'warning' } | Select-Object -First 20 | Write-Host
"built $exe"
