# Builds jumplist_test.exe (tools\jumplist-test\main.cpp) with the compiler and
# the flags the app's build uses, from src\win\jumplist.cpp alone. Run from
# anywhere; the exe goes to -Out.
#
#   pwsh tools\jumplist-test\build.ps1 [-Out <folder>] [-Dil <DIL checkout>]
#   <Out>\jumplist_test.exe <folder>...
#
# The test writes a list for its own exe (the shell keeps one by the exe's
# path), never Filo's, and takes it away again.
param([string]$Out = (Join-Path $env:TEMP 'filo-jumplist-test'), [string]$Dil)
$ErrorActionPreference = 'Stop'
$filo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $Dil) { $Dil = Join-Path $filo '..\dil' }
$Dil = (Resolve-Path $Dil).Path
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -property installationPath
$clang = Join-Path $vs 'VC\Tools\Llvm\x64\bin\clang-cl.exe'
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force -Path $Out | Out-Null

$src = @((Join-Path $PSScriptRoot 'main.cpp'), (Join-Path $filo 'src\win\jumplist.cpp'))
$exe = Join-Path $Out 'jumplist_test.exe'
$arguments = @('/nologo', '/DWIN32', '/D_WINDOWS', '/DNDEBUG', '/DNOMINMAX', '/D_CRT_SECURE_NO_WARNINGS', '/DUNICODE', '/D_UNICODE',
               '/D_HAS_EXCEPTIONS=0', '-MT', '/O2', '/utf-8', '-Wno-format', "-I$filo", "-I$Dil", "/Fo$Out\",
               '-std:c++17', '/GR-', '/EHs-c-', "/Fe$exe") + $src +
             @('/link', 'shell32.lib', 'ole32.lib', 'user32.lib', 'propsys.lib')
$line = "call `"$vcvars`" >nul 2>&1 && `"$clang`" " + (($arguments | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join ' ')
$log = cmd.exe /c $line 2>&1
if ($LASTEXITCODE) { $log | Select-Object -Last 40 | Write-Host; throw 'jumplist_test did not build' }
"built $exe"
