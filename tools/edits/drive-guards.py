# The edit that put `fx::kDrivePaths &&` before the drive-letter tests left in
# the shared sources ("is the second letter a colon?"). On Windows the constant
# is true and the code is what it was (tools\exediff.ps1 says so: only the
# time stamp differs). Off Windows such a test could take a typed "a:b", or a
# folder named ":x" at the tree's top, for a drive.
# Kept as the edit's record; run once, from the repository's top.
import io
import re

FILES = ['src/bridge.cpp', 'src/fastops.cpp', 'src/jobs.cpp', 'src/journal.cpp', 'src/marks.cpp', 'src/palette.cpp']
PAT = re.compile(r"((?:\w+\.)?\w+)\[1\] == FX_T\(':'\)")
total = 0
for f in FILES:
    s = io.open(f, encoding='utf-8', newline='').read()
    out = []
    n = 0
    for line in s.split('\n'):
        if 'kDrivePaths' not in line and PAT.search(line):
            line, k = PAT.subn(r"(fx::kDrivePaths && \1[1] == FX_T(':'))", line)
            n += k
        out.append(line)
    io.open(f, 'w', encoding='utf-8', newline='').write('\n'.join(out))
    print(f, n)
    total += n
print('total', total)
