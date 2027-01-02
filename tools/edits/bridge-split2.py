"""The second split of src/bridge.cpp (review round 6), as it was done: the record of the edit,
not a tool to run again. Two runs of the windows' own functions go to files of their own, as
they were written:

    src/bridge_columns.cpp   a folder's columns and what it is sorted by
    src/bridge_items.cpp     new, rename, delete, cut and copy, restore, empty the bin

What they share with src/bridge.cpp is declared in src/bridge_impl.h (added by hand, beside this).

    python tools/edits/bridge-split2.py      (from a tree where src/bridge.cpp still holds them)
"""
import io
import os
import sys

from subst import ROOT, sub

path = os.path.join(ROOT, 'src', 'bridge.cpp')
text = io.open(path, encoding='utf-8', newline='').read()
NL = '\r\n' if '\r\n' in text else '\n'


def at(mark):
    mark = mark.replace('\n', NL)
    if text.count(mark) != 1:
        print('NOT WRITTEN: %r found %d times' % (mark, text.count(mark)))
        sys.exit(1)
    return text.index(mark)


a1 = at("// ---- the folder's columns ---")
a2 = at('namespace impl {\n\nbool is_link(const fx::PathStr& path)')
b1 = at('void new_item(int pane, bool folder)\n{')
b2 = at('// ---- drag and drop (src/dnd.h) ---')
if not (a1 < a2 < b1 < b2):
    print('NOT WRITTEN: the marks are not in order')
    sys.exit(1)


def part(what, body):
    return NL.join([
        '// See src/bridge.h. ' + what,
        '// (Cut out of src/bridge.cpp as it was; what it shares with that file is',
        '// src/bridge_impl.h.)',
        '',
        '#include "src/bridge_impl.h"',
        '',
        'namespace fx {',
        'namespace bridge {',
        '',
        '']) + body.rstrip('\r\n') + NL + NL.join(['', '} // namespace bridge', '} // namespace fx', ''])


columns, items = text[a1:a2], text[b1:b2]
io.open(os.path.join(ROOT, 'src', 'bridge_columns.cpp'), 'w', encoding='utf-8', newline='').write(
    part("A folder's columns and what it is sorted by, as the windows ask for them.", columns))
io.open(os.path.join(ROOT, 'src', 'bridge_items.cpp'), 'w', encoding='utf-8', newline='').write(
    part("What a window does to its items: a new one, a rename, a delete, cut and copy, and in the bin a restore.", items))
new = (text[:a1] + '// (The folder\'s columns and its sort: src/bridge_columns.cpp.)' + NL + NL + text[a2:b1]
       + '// (New, rename, delete, cut and copy, restore, empty the bin: src/bridge_items.cpp.)' + NL + NL + text[b2:])
io.open(path, 'w', encoding='utf-8', newline='').write(new)
print('ok src/bridge_columns.cpp (%d lines), src/bridge_items.cpp (%d lines), src/bridge.cpp (%d -> %d lines)'
      % (columns.count('\n') + 12, items.count('\n') + 12, text.count('\n'), new.count('\n')))

sub('CMakeLists.txt', [
    ("""    src/bridge_zip.cpp
""",
     """    src/bridge_zip.cpp
    src/bridge_columns.cpp
    src/bridge_items.cpp
"""),
])
