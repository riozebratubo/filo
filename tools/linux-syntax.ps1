# Reads Filo's Linux-side sources through a compiler with Linux's own headers,
# on Windows, and says what does not parse: no Linux machine is needed to learn
# that a file written here has a typing mistake in it. Nothing is built -- the
# compiler stops after the checks (-fsyntax-only).
#
# The compiler and the headers are the Android NDK's (bionic is a Linux C
# library: the kernel's headers -- usbdevice_fs.h, netlink.h, inotify.h -- and
# libc++ are all there). It is not glibc: the few calls only glibc has are
# reported as errors that are not ones (known: posix_spawn_file_actions_addchdir_np
# in src\linux\bridge_linux.cpp). macOS's files (.mm, IOKit, Cocoa) cannot be
# read this way.
#
# The .dil files' generated headers are taken from the Windows build
# (..\dil\build\win64-filo\gen): build Filo for Windows first when a .dil changed.
#
#   pwsh tools\linux-syntax.ps1 [-Files src\linux\usb_linux.cpp,...] [-Ndk <folder>] [-Dil <DIL checkout>]
param([string[]]$Files, [string]$Ndk, [string]$Dil)
$ErrorActionPreference = 'Stop'
if ($Files) { $Files = $Files | ForEach-Object { $_ -split ',' } }   # (-File hands a list over as one text)
$Filo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if (-not $Dil) { $Dil = Join-Path $Filo '..\dil' }
$Dil = (Resolve-Path $Dil).Path
if (-not $Ndk) {
    $roots = @($env:ANDROID_NDK_HOME, $env:ANDROID_NDK_ROOT) + @('C:\Android\Sdk\ndk', "$env:LOCALAPPDATA\Android\Sdk\ndk" |
             Where-Object { Test-Path $_ } | ForEach-Object { Get-ChildItem $_ -Directory | Sort-Object Name -Descending | ForEach-Object FullName })
    $Ndk = $roots | Where-Object { $_ -and (Test-Path (Join-Path $_ 'toolchains\llvm\prebuilt\windows-x86_64\bin\clang++.exe')) } | Select-Object -First 1
}
if (-not $Ndk) { throw 'no Android NDK found (-Ndk <folder>)' }
$clang = Join-Path $Ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin\clang++.exe'
if (-not $Files) {
    $Files = @(Get-ChildItem (Join-Path $Filo 'src\posix'), (Join-Path $Filo 'src\linux') -Filter *.cpp | ForEach-Object FullName) +
             @(Get-ChildItem (Join-Path $Filo 'src') -Filter *.cpp | ForEach-Object FullName)
}
$gen = Join-Path $Dil 'build\win64-filo\gen'
$bad = 0
foreach ($f in $Files) {
    $path = if ([IO.Path]::IsPathRooted($f)) { $f } else { Join-Path $Filo $f }
    $said = & $clang --target=x86_64-linux-android30 -fsyntax-only -std=c++17 -fno-exceptions -fno-rtti -Wall -Wno-unused-function `
                     "-I$Filo" "-I$Dil" "-I$gen" $path 2>&1 | ForEach-Object { "$_" } | Where-Object { $_ -match '(error|warning):' }
    $errors = @($said | Where-Object { $_ -match 'error:' })
    '{0,-36} {1}' -f ($path.Substring($Filo.Length + 1)), $(if ($errors) { "$($errors.Count) error(s)" } elseif ($said) { "$(@($said).Count) warning(s)" } else { 'reads' })
    $said | Select-Object -First 6 | ForEach-Object { "    $_" }
    if ($errors) { $bad++ }
}
if ($bad) { "$bad file(s) with errors"; exit 1 }
