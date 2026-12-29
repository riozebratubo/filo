@echo off
:: Makes a release: asks for the version (default: Manifest.json's), builds
:: filo.exe with DIL's build.ps1, tags the current commit with the version and
:: drafts the GitHub release "Filo <version>" from the tag, described by the
:: commits since the previous one. Needs the GitHub CLI (gh), logged in.
:: Options are github_release.ps1's:  -Version <x.y.z>  -DilRoot <dir>  -Clean  -AllowDirty
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0github_release.ps1" %*
exit /b %ERRORLEVEL%
