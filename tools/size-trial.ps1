# Builds Filo whole into a build folder of its own with more compiler words, to
# see what an option does to the exe's size: nothing of the sources or of the
# usual build folder (<dil>\build\win64-filo) is touched.
#
#     tools\size-trial.ps1 -Out <folder> [-Cxx '/D_HAS_STATIC_RTTI=0'] [-C '...'] [-Link '...']
#
# -Cxx / -C: added to every C++ / C compile of the app and of DIL's runtime.
# -Link: added to the link. The same folder given again with other words is
# built again whole (the flags changed). Prints the exe's size and its sections.
param(
    [Parameter(Mandatory)][string]$Out,
    [string]$Cxx = '',
    [string]$C = '',
    [string]$Link = '',
    [string]$Dil = (Join-Path $PSScriptRoot '..\..\dil')
)
$ErrorActionPreference = 'Stop'
$Dil = (Resolve-Path $Dil).Path
$src = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path

# The usual build's own command lines, with the folder and the flags changed.
$bat = Get-Content (Join-Path $Dil 'build\win64-filo\build-windows.bat')
$vcvars = ($bat | Where-Object { $_ -match 'vcvars64' }) -replace '^call\s+', '' -replace '\s*>nul.*$', ''
$conf = [string]($bat | Where-Object { $_ -match ' -S ' } | Select-Object -First 1)
$usual = Join-Path $Dil 'build\win64-filo'
$conf = $conf.Replace("-B `"$usual`"", "-B `"$Out`"")
if ($conf -notmatch [regex]::Escape($Out)) { throw 'could not point the configure line at the new folder' }
$conf += " `"-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc $Cxx`" `"-DCMAKE_C_FLAGS=/DWIN32 /D_WINDOWS $C`""
if ($Link) { $conf += " `"-DCMAKE_EXE_LINKER_FLAGS=/machine:x64 $Link`"" }
$cmake = [regex]::Match($conf, '^"[^"]+"').Value
if (-not $cmake) { throw 'no cmake path at the start of the configure line' }

$script = Join-Path $Out 'trial.bat'
[IO.File]::WriteAllLines($script, [string[]]@(
    '@echo off',
    "call $vcvars >nul 2>&1",
    'if errorlevel 1 exit /b 1',
    (([string]$conf).Trim() + ' >configure.log 2>&1'),
    'if errorlevel 1 exit /b 2',
    ("$cmake --build `"$Out`" >build.log 2>&1"),
    'if errorlevel 1 exit /b 3'))
$t = [Diagnostics.Stopwatch]::StartNew()
Push-Location $Out
try { cmd.exe /c $script } finally { Pop-Location }
if ($LASTEXITCODE -ne 0) {
    Get-Content (Join-Path $Out 'build.log') -Tail 25 -ErrorAction SilentlyContinue
    throw "trial build failed at step $LASTEXITCODE (configure.log, build.log in $Out)"
}
$exe = Join-Path $Out 'filo.exe'
"{0:N0} bytes  ({1:N0} s)  {2}" -f (Get-Item $exe).Length, $t.Elapsed.TotalSeconds, $exe
