# zstd's decoder as Filo builds it (for size: the definitions CMakeLists.txt
# gives third_party\zstd\zstddeclib.c) against data a full zstd packed: text,
# noise, runs, a picture's kind of bytes, at several levels and sizes (a
# SquashFS block is up to 1 MB). Needs Python 3.14 (its own zstd) or the
# "zstandard" module. Prints a line a sample; fails when one comes out wrong.
#
#   pwsh tools\zstd-test\run.ps1 [-Out <folder>]
param([string]$Out = (Join-Path $env:TEMP 'filo-zstd-test'))
$ErrorActionPreference = 'Stop'
$filo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
New-Item -ItemType Directory -Force -Path $Out | Out-Null

# The definitions, read from CMakeLists.txt itself: what is tried is what is built.
$cmake = [IO.File]::ReadAllText((Join-Path $filo 'CMakeLists.txt'))
if ($cmake -notmatch 'zstddeclib\.c PROPERTIES\s+COMPILE_DEFINITIONS "([^"]+)"') { throw 'CMakeLists.txt gives zstddeclib.c no definitions' }
$defs = $Matches[1].Split(';') | ForEach-Object { "/D$_" }

$py = @'
import os, random, sys
try:
    from compression import zstd
    pack = lambda b, level: zstd.compress(b, level=level)
except ImportError:
    import zstandard
    pack = lambda b, level: zstandard.ZstdCompressor(level=level).compress(b)
out = sys.argv[1]
rnd = random.Random(7)
words = [bytes(rnd.choice(b"abcdefghijklmnopqrstuvwxyz") for _ in range(rnd.randint(2, 9))) for _ in range(400)]
def text(n):
    b = bytearray()
    while len(b) < n:
        b += rnd.choice(words) + b" "
    return bytes(b[:n])
def picture(n):   # bytes that move a little from one to the next
    b, v = bytearray(), 128
    for _ in range(n):
        v = (v + rnd.randint(-3, 3)) & 255
        b.append(v)
    return bytes(b)
kinds = {
    "text": text, "noise": lambda n: rnd.randbytes(n), "runs": lambda n: (b"\0" * 5000 + b"abc" * 700)[:n] * 1 if n < 7100 else ((b"\0" * 5000 + b"abc" * 700) * (n // 7100 + 1))[:n],
    "picture": picture, "mixed": lambda n: (text(n // 3) + rnd.randbytes(n // 3) + picture(n - 2 * (n // 3))),
}
for kind, make in kinds.items():
    for size in (1, 300, 8192, 131072, 1048576):
        raw = make(size)
        for level in (1, 3, 19):
            name = os.path.join(out, f"{kind}-{size}-{level}")
            open(name + ".raw", "wb").write(raw)
            open(name + ".zst", "wb").write(pack(raw, level))
'@
$script = Join-Path $Out 'make.py'
[IO.File]::WriteAllText($script, $py)
python $script $Out
if ($LASTEXITCODE) { throw 'the samples were not made' }

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -property installationPath
$clang = Join-Path $vs 'VC\Tools\Llvm\x64\bin\clang-cl.exe'
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$exe = Join-Path $Out 'zstd_test.exe'
$arguments = @('/nologo', '/DNDEBUG', '/D_CRT_SECURE_NO_WARNINGS', '-MT', '/O2', "/Fo$Out\", "/Fe$exe") + $defs +
             @((Join-Path $PSScriptRoot 'main.c'), (Join-Path $filo 'third_party\zstd\zstddeclib.c'))
$line = "call `"$vcvars`" >nul 2>&1 && `"$clang`" " + (($arguments | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join ' ')
$log = cmd.exe /c $line 2>&1
if ($LASTEXITCODE) { $log | Select-Object -Last 30 | Write-Host; throw 'zstd_test did not build' }

$samples = Get-ChildItem $Out -Filter *.zst | Sort-Object Name | ForEach-Object { $_.FullName }
$said = & $exe @samples
$wrong = $LASTEXITCODE
$said | ForEach-Object { $_.Replace($Out + '\', '') }
"{0} samples, {1} wrong" -f $samples.Count, $wrong
if ($wrong) { exit 1 }
