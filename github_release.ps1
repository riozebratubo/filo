<#
.SYNOPSIS
    Builds Filo's Windows release (filo.exe), tags the current commit with the
    version and drafts the GitHub release "Filo <version>" with the exe in it.
    (Winzee's github_release.ps1, for Filo.)

.DESCRIPTION
    1. Asks for the version; Enter takes Manifest.json's. The build takes its
       version from Manifest.json, so for another version it offers to set it
       and commit that.
    2. DIL's build.ps1 builds Filo -> <DIL>\out\filo-win64\filo.exe.
    3. After a confirmation: tags the commit <version>, pushes the tag to origin
       (the tag only, not the branch), and drafts the release from it. The
       description is the list of commits since the previous version's tag,
       kept in <DIL>\out\filo-<version>-notes.md.

    It refuses to start when the version already has a tag (here or on origin) or
    a GitHub release or draft. Nothing is tagged or pushed before the build has
    succeeded. If it stops after tagging, delete the tag before running it again:
        git tag -d <version>
        git push origin --delete <version>      (if it was pushed)
    The release stays a draft until it is published on GitHub. The Linux
    AppImage and the Mac's disk image (package.sh) are built on those systems
    and added to the draft there:  gh release upload <version> <file>

    The DIL checkout: -DilRoot, else DIL_ROOT, else dil-root.txt's first line,
    else ..\dil. Needs git, the GitHub CLI (gh, logged in), and what DIL's
    Windows build needs.

.EXAMPLE
    .\github_release.bat
    .\github_release.bat -Version 1.0.3 -Clean
#>
param(
    # The version to release (1.0.3). Asked for when not given.
    [string] $Version = '',

    # Where the DIL checkout is.
    [string] $DilRoot = '',

    # Clean rebuild.
    [switch] $Clean,

    # Go on with uncommitted changes, which the exe would then contain and the
    # tag would not. Untracked files are not asked about either.
    [switch] $AllowDirty
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$manifests = @('Manifest.json')

# Runs a program and throws when it fails; its output is the function's.
function Invoke-Checked([string] $exe, [string[]] $arguments) {
    & $exe @arguments
    if ($LASTEXITCODE) { throw "$exe $($arguments -join ' ') failed ($LASTEXITCODE)" }
}

function Get-ManifestVersion([string] $file) {
    (Get-Content -Raw -LiteralPath (Join-Path $root $file) | ConvertFrom-Json).version
}

# Only the version's text changes: the rest of the file stays as it is.
function Set-ManifestVersion([string] $file, [string] $value) {
    $path = Join-Path $root $file
    $text = [IO.File]::ReadAllText($path)
    $new = ([regex] '("version"\s*:\s*")[^"]*(")').Replace($text, ('${1}' + $value + '${2}'), 1)
    [IO.File]::WriteAllText($path, $new, (New-Object Text.UTF8Encoding $false))
}

function Confirm-Step([string] $question) {
    return (Read-Host "$question [y/N]") -match '^\s*y(es)?\s*$'
}

# Changes to tracked files stop the release. Untracked files are warned about
# and asked about, each only once (this runs again after the build).
$script:untrackedAccepted = @()
function Assert-CleanTree {
    if ($AllowDirty) { return }
    $status = @(Invoke-Checked git @('status', '--porcelain'))
    $changes = @($status | Where-Object { -not $_.StartsWith('??') })
    $untracked = @($status | Where-Object { $_.StartsWith('??') -and $script:untrackedAccepted -notcontains $_ })
    if ($untracked.Count) {
        Write-Host 'WARNING: untracked files, which the tag will not contain (the build may use them):' -ForegroundColor Yellow
        $untracked | ForEach-Object { Write-Host "  $_" }
    }
    if ($changes.Count) {
        Write-Host 'Uncommitted changes:'
        $changes | ForEach-Object { Write-Host "  $_" }
        throw 'uncommitted changes: the exe would contain them, the tag would not. Commit or stash them (or pass -AllowDirty).'
    }
    if ($untracked.Count) {
        if (-not (Confirm-Step 'Proceed with these untracked files?')) { throw 'stopped: untracked files' }
        $script:untrackedAccepted += $untracked
    }
}

# -DilRoot, DIL_ROOT, dil-root.txt's first line that is neither empty nor a comment, ..\dil.
function Find-Dil {
    $named = $DilRoot
    if (-not $named) { $named = $env:DIL_ROOT }
    if (-not $named) {
        $file = Join-Path $root 'dil-root.txt'
        if (Test-Path -LiteralPath $file) {
            $named = Get-Content -LiteralPath $file | ForEach-Object { $_.Trim() } |
                Where-Object { $_ -and -not $_.StartsWith('#') } | Select-Object -First 1
        }
    }
    if (-not $named) { $named = '..\dil' }
    if (-not [IO.Path]::IsPathRooted($named)) { $named = Join-Path $root $named }
    if (-not (Test-Path -LiteralPath (Join-Path $named 'build.ps1'))) { throw "no DIL checkout at $named (-DilRoot, DIL_ROOT or dil-root.txt)" }
    return (Resolve-Path -LiteralPath $named).Path
}

$savedEncoding = [Console]::OutputEncoding
Push-Location -LiteralPath $root
try {
    # git writes UTF-8; Windows PowerShell would read it in the console's code page.
    [Console]::OutputEncoding = New-Object Text.UTF8Encoding $false

    foreach ($tool in 'git', 'gh') {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool is not on the path" }
    }
    $dil = Find-Dil

    # --- The version ---
    if (-not $Version) {
        $default = Get-ManifestVersion $manifests[0]
        $Version = Read-Host "Version to release [$default]"
        if (-not $Version.Trim()) { $Version = $default }
    }
    $Version = $Version.Trim()
    if ($Version -notmatch '^\d+\.\d+\.\d+$') { throw "'$Version' is not a version like 1.0.3" }

    # --- Checks, all before the build ---
    # A version is released once: no tag (here or on origin) and no release or draft.
    Invoke-Checked git @('fetch', '--tags', 'origin')
    $tagged = & git rev-parse -q --verify "refs/tags/$Version^{commit}"
    $releases = (Invoke-Checked gh @('release', 'list', '--limit', '1000', '--json', 'tagName')) | Out-String | ConvertFrom-Json
    $released = @($releases | ForEach-Object { $_.tagName }) -contains $Version
    if ($tagged -or $released) {
        $found = @()
        if ($tagged) { $found += "a tag (on $tagged)" }
        if ($released) { $found += 'a GitHub release or draft' }
        throw "$Version already has $($found -join ' and '): not started. Pick another version, or delete what is there first."
    }
    Assert-CleanTree

    $toSet = @($manifests | Where-Object { (Get-ManifestVersion $_) -ne $Version })
    if ($toSet.Count) {
        Write-Host "Not $Version yet: $($toSet -join ', ')"
        if (-not (Confirm-Step "Set the version to $Version there and commit it?")) {
            throw 'stopped: the build takes its version from the manifest'
        }
        foreach ($file in $toSet) { Set-ManifestVersion $file $Version }
        Invoke-Checked git (@('commit', '-m', "chore: version $Version", '--') + $toSet)
    }
    $commit = Invoke-Checked git @('rev-parse', 'HEAD')

    # --- Build ---
    $buildArgs = @{ Platform = 'windows'; LocalDil = $true }
    if ($Clean) { $buildArgs.Clean = $true }
    & (Join-Path $dil 'build.ps1') $root @buildArgs
    if ($LASTEXITCODE) { throw "the build failed ($LASTEXITCODE): nothing was tagged" }
    $exe = Join-Path $dil 'out\filo-win64\filo.exe'
    if (-not (Test-Path -LiteralPath $exe)) { throw "the build left no $exe" }
    $built = (Get-Item -LiteralPath $exe).VersionInfo.ProductVersion
    if ($built -and -not "$built".StartsWith($Version)) { throw "$exe says version $built, not ${Version}: nothing was tagged" }

    # The build takes a while: still the same source?
    if ((Invoke-Checked git @('rev-parse', 'HEAD')) -ne $commit) {
        throw 'HEAD moved during the build: nothing was tagged. Run this again.'
    }
    Assert-CleanTree

    # --- The description: the commits since the previous version's tag ---
    $previous = Invoke-Checked git @('tag', '--merged', $commit) |
        Where-Object { $_ -match '^\d+\.\d+\.\d+$' -and [version] $_ -lt [version] $Version } |
        Sort-Object { [version] $_ } -Descending | Select-Object -First 1
    $range = if ($previous) { "$previous..$commit" } else { $commit }
    $commits = @(Invoke-Checked git @('log', '--no-decorate', '--format=- %s (%h)', $range))
    $notes = Join-Path $dil "out\filo-$Version-notes.md"
    [IO.File]::WriteAllText($notes, (($commits -join "`n") + "`n"), (New-Object Text.UTF8Encoding $false))

    # --- Tag, push, draft ---
    Write-Host ''
    Write-Host "=== Filo $Version ==="
    Write-Host "commit      $commit"
    Write-Host "exe         $exe ($((Get-Item -LiteralPath $exe).Length) bytes)"
    Write-Host "commits     $(if ($previous) { "since $previous" } else { 'all: no earlier version tag' })"
    $commits | ForEach-Object { Write-Host "  $_" }
    Write-Host ''
    if (-not (Confirm-Step "Tag this commit $Version, push the tag to origin and draft the release?")) {
        Write-Host 'Stopped: nothing was tagged or pushed. The exe is built.'
        exit 1
    }

    Invoke-Checked git @('tag', $Version, $commit)
    Invoke-Checked git @('push', 'origin', "refs/tags/$Version")
    Invoke-Checked gh @('release', 'create', $Version, $exe, '--draft', '--verify-tag',
                        '--title', "Filo $Version", '--notes-file', $notes)

    Write-Host ''
    Write-Host "Filo $Version is drafted: review it on GitHub and publish it there."
    Write-Host "(The AppImage and the Mac's disk image, built on those systems: gh release upload $Version <file>)"
    if (-not @(Invoke-Checked git @('branch', '-r', '--contains', $commit)).Count) {
        Write-Host 'Only the tag was pushed: the branch still has commits to push.'
    }
} catch {
    Write-Host ''
    Write-Host "ERROR: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
} finally {
    [Console]::OutputEncoding = $savedEncoding
    Pop-Location
}
