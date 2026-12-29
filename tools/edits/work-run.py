# The edit that put every `std::thread(...).detach()` of Filo's behind
# work::run() (src/work.h): named, counted, and a thread the system would not
# give no longer the end of Filo. Kept as the edit's record; run once, from
# the repository's top:
#
#     python tools/edits/work-run.py [--dry]
#
# Each `std::thread(X).detach();` becomes `work::run("<file>: <function>", X);`
# (`std::thread(f, a).detach();` -> `work::run("...", [a] { f(a); });`), and
# the file includes src/work.h. A start it cannot read is said and left. Run
# until it finds none: a start inside another's body is the next run's.
import glob
import io
import os
import re
import sys

DRY = '--dry' in sys.argv
FILES = sorted(set(glob.glob('src/*.cpp') + glob.glob('src/*/*.cpp') + glob.glob('src/*/*.mm')))
SKIP = {'src/work.cpp'}
# Work that writes one of Filo's own files: Filo's end waits for it.
KEPT = {('src/session.cpp', 'save_soon'), ('src/marks.cpp', 'save_soon')}

FUNC = re.compile(r'^(?: {0,4})(?:static |inline |virtual |explicit )*[A-Za-z_][\w:<>\*&, ]*?[ \*&]\**&?~?([A-Za-z_][\w:]*)\s*\([^;]*$')
NOT_FUNC = {'if', 'for', 'while', 'switch', 'return', 'else', 'catch', 'do', 'sizeof', 'defined'}


def match_paren(s, at):
    """s[at] == '(': the index of its closing paren, skipping strings, chars and comments."""
    depth = 0
    i = at
    n = len(s)
    while i < n:
        c = s[i]
        if c == '/' and s.startswith('//', i):
            i = s.index('\n', i)
            continue
        if c == '/' and s.startswith('/*', i):
            i = s.index('*/', i) + 2
            continue
        if c == '"' or c == "'":
            # (R"( raw strings: none in these files' thread bodies.)
            j = i + 1
            while s[j] != c:
                j += 2 if s[j] == '\\' else 1
            i = j + 1
            continue
        if c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def function_at(lines_before):
    for line in reversed(lines_before):
        m = FUNC.match(line)
        if m and m.group(1).split('::')[-1] not in NOT_FUNC and not line.rstrip().endswith(','):
            return m.group(1).split('::')[-1]
    return None


total = 0
left = 0
for path in FILES:
    path = path.replace('\\', '/')
    if path in SKIP:
        continue
    raw = io.open(path, encoding='utf-8', newline='').read()
    crlf = '\r\n' in raw
    s = raw.replace('\r\n', '\n')
    out = []
    pos = 0    # what is before it is in `out`
    look = 0   # where the next start is looked for: past one that was left
               # (looked for from `pos`, the text up to a start left as it
               # was never reached `out`: src/mtp.cpp lost 1,200 lines so)
    n = 0
    stem = os.path.splitext(os.path.basename(path))[0]
    while True:
        at = s.find('std::thread(', look)
        if at < 0:
            break
        open_at = at + len('std::thread')
        close = match_paren(s, open_at)
        if close < 0 or not s.startswith('.detach();', close + 1):
            look = open_at
            continue
        # (A declaration `std::thread t(...)` never matches: its paren follows a name.)
        args = s[open_at + 1:close]
        fn = function_at(s[:at].split('\n')[:-1])
        name = stem + (': ' + fn if fn else '')
        kind = ', work::Kept' if (path, fn) in KEPT or (path, None) in KEPT else ''
        a = args.strip()
        if a.startswith('['):
            call = 'work::run("%s", %s%s);' % (name, args, kind)
        else:
            m = re.fullmatch(r'&?([A-Za-z_][\w:]*)(?:\s*,\s*([A-Za-z_]\w*))?', a)
            if not m:
                print('LEFT (not read): %s: %s' % (path, a[:60]))
                left += 1
                look = open_at
                continue
            if m.group(2):
                call = 'work::run("%s", [%s] { %s(%s); }%s);' % (name, m.group(2), m.group(1), m.group(2), kind)
            else:
                call = 'work::run("%s", [] { %s(); }%s);' % (name, m.group(1), kind)
        out.append(s[pos:at])
        out.append(call)
        pos = close + 1 + len('.detach();')
        look = pos
        n += 1
    if not n:
        continue
    out.append(s[pos:])
    s = ''.join(out)
    if '#include "src/work.h"' not in s:
        # After the file's first include of Filo's own.
        m = re.search(r'^#include "src/[^"\n]+"\n', s, re.M)
        assert m, path
        s = s[:m.end()] + '#include "src/work.h"\n' + s[m.end():]
    print('%-34s %d' % (path, n))
    total += n
    if not DRY:
        io.open(path, 'w', encoding='utf-8', newline='').write(s.replace('\n', '\r\n') if crlf else s)
print('total', total, 'left', left)
