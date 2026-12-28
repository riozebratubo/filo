# Says which of the files git calls changed have a line that ends in a bare LF
# among CRLF lines (an edit that lost the file's line ends). Run from the filo
# folder: python tools/crlf-check.py
import subprocess

names = subprocess.run(['git', 'status', '--short'], capture_output=True, text=True).stdout.splitlines()
bad = 0
for line in names:
    path = line[3:].strip()
    try:
        data = open(path, 'rb').read()
    except OSError:
        continue
    crlf = data.count(b'\r\n')
    lone = data.count(b'\n') - crlf
    if crlf and lone:
        bad += 1
        print('%s: %d CRLF lines, %d bare LF' % (path, crlf, lone))
print('mixed line ends in %d file(s)' % bad)
