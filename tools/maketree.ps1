# Makes a tree to time a copy and a deep search on by hand: folders of folders,
# files of mixed sizes with content that does not compress to nothing.
#
#   pwsh tools\maketree.ps1 -Root D:\filo-tree [-Folders 200] [-FilesPerFolder 100] [-BigFiles 4] [-BigMB 256]
#
# The defaults give 20,000 small files (1 KB to 256 KB, about 1.3 GB) in 200
# folders three levels deep, and 4 files of 256 MB. Then, in Filo:
#   copy:         copy <Root>\tree into <Root>\dest (same disk), then onto a share;
#                 the time is on the progress window's last line and in History.
#   deep search:  on <Root>\tree, search "needle" in this folder and below: the
#                 tree has exactly -Folders files with that word in the name.
param(
    [Parameter(Mandatory)][string]$Root,
    [int]$Folders = 200,
    [int]$FilesPerFolder = 100,
    [int]$BigFiles = 4,
    [int]$BigMB = 256
)
$ErrorActionPreference = 'Stop'
$tree = Join-Path $Root 'tree'
New-Item -ItemType Directory -Force -Path $tree, (Join-Path $Root 'dest') | Out-Null
$rng = [Random]::new(12345)
$buf = [byte[]]::new(256KB)
$rng.NextBytes($buf)
$bytes = 0L
for ($d = 0; $d -lt $Folders; $d++) {
    $dir = Join-Path $tree ("a{0}\b{1}\c{2}" -f ($d % 5), ($d % 20), $d)
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    for ($f = 0; $f -lt $FilesPerFolder; $f++) {
        $size = 1KB * [math]::Pow(2, $rng.Next(0, 9))
        $name = if ($f -eq 0) { "needle $d.txt" } else { "file $f of $d.bin" }
        $s = [IO.File]::Create((Join-Path $dir $name))
        $s.Write($buf, $rng.Next(0, $buf.Length - [int]$size), [int]$size)
        $s.Dispose()
        $bytes += $size
    }
}
for ($b = 0; $b -lt $BigFiles; $b++) {
    $s = [IO.File]::Create((Join-Path $tree "big $b.dat"))
    for ($k = 0; $k -lt $BigMB * 4; $k++) { $s.Write($buf, 0, $buf.Length) }
    $s.Dispose()
    $bytes += $BigMB * 1MB
}
"{0:N0} files, {1:N1} GB in {2}" -f ($Folders * $FilesPerFolder + $BigFiles), ($bytes / 1GB), $tree
