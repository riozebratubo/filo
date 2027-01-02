"""Review round 3 (2027-01-01), part g: src/bridge.cpp made three files shorter,
cut by anchors and not retyped.

  python review3-g.py name     bridge.cpp's unnamed namespace is named `impl`
                               (what the other files call has to have a name)
  python review3-g.py split    the pane's record to src/bridge_impl.h; the
                               command line's windows to src/bridge_open.cpp,
                               the marks to src/bridge_marks.cpp, the zips to
                               src/bridge_zip.cpp

What the new files still ask of bridge.cpp is then declared in
src/bridge_impl.h by hand (the compiler names each one).
"""
import io
import os
import sys

from subst import ROOT

P = 'src/bridge.cpp'


def read(path):
    return io.open(os.path.join(ROOT, path), encoding='utf-8', newline='').read()


def put(path, text):
    io.open(os.path.join(ROOT, path), 'w', encoding='utf-8', newline='').write(text)


def make(path, text):
    put(path, text.replace('\r\n', '\n').replace('\n', '\r\n'))
    print('made %s (%d lines)' % (path, text.count('\n')))


def cut(text, start, end):
    assert text.count(start) == 1, start
    a = text.index(start)
    b = text.index(end, a)
    return text[:a] + text[b:], text[a:b]


def name():
    s = read(P)
    opens = s.count('\r\nnamespace {\r\n')
    closes = s.count('\r\n} // namespace\r\n')
    assert opens == closes and opens > 0, (opens, closes)
    s = s.replace('\r\nnamespace {\r\n', '\r\nnamespace impl {\r\n')
    s = s.replace('\r\n} // namespace\r\n', '\r\n} // namespace impl\r\n')
    first = 'namespace fx {\r\nnamespace bridge {\r\n'
    assert s.count(first) == 1
    s = s.replace(first, first + '''\r
// What is only this file's and its parts' (src/bridge_impl.h): named, not\r
// unnamed, so src/bridge_open.cpp, bridge_marks.cpp and bridge_zip.cpp can\r
// call it; used here as if it were not in a namespace of its own.\r
namespace impl {\r
}\r
using namespace impl;\r
''')
    put(P, s)
    print('named %d namespaces' % opens)


HEAD = '''// See src/bridge.h. {what}
// (Cut out of src/bridge.cpp as it was; what it shares with that file is
// src/bridge_impl.h.)

#include "src/bridge_impl.h"

namespace fx {{
namespace bridge {{

'''
TAIL = '''}} // namespace bridge
}} // namespace fx
'''


def split():
    s = read(P)
    includes_end = s.index('namespace fx {\r\nnamespace bridge {\r\n')
    includes = s[s.index('#include "src/bridge.h"'):includes_end]

    s, pane = cut(s, '// How long a new window waits to be shown for its folder\'s first rows',
                  'std::unordered_map<int, std::unique_ptr<Pane>> g_panes;')
    s, asked = cut(s, '// Between two windows\' folders, where one text carries several',
                   '// Filo ends. It stops being the Filo a new one hands its window to at once,')
    s, opened = cut(s, 'void open_paths(const std::vector<std::string>& paths, int into)', 'void request_window_from(')
    s, marks = cut(s, '// ---- marks (src/marks.h)', 'namespace impl {\r\n\r\nbool is_link(')
    s, zips = cut(s, '// ---- zip ---', '// ---- batch rename, the properties editor')
    s = s.replace('#include "src/bridge.h"\r\n', '#include "src/bridge.h"\r\n#include "src/bridge_impl.h"\r\n', 1)
    put(P, s)

    make('src/bridge_impl.h', '''// What src/bridge.cpp and its parts share (src/bridge_open.cpp: the windows
// the command line asks for; src/bridge_marks.cpp: the marks;
// src/bridge_zip.cpp: the zips): a window's record, and the functions of
// src/bridge.cpp the parts call. Included by those files only.
#pragma once

''' + includes + '''namespace fx {
namespace bridge {
namespace impl {

''' + pane + '''// ---- src/bridge.cpp's own, as its parts use them ---------------------------------------

extern std::unordered_map<int, std::unique_ptr<Pane>> g_panes;
extern int                                            g_front;
extern bool                                           g_background;

// @@PROTOS@@

} // namespace impl
using namespace impl;
} // namespace bridge
} // namespace fx
''')

    make('src/bridge_open.cpp', HEAD.format(what='The windows asked for from outside: the command line\'s folders and files,\n// a second Filo\'s, many at once asked about first.')
         + 'namespace impl {\n\n' + asked + '} // namespace impl\n\n' + opened + TAIL.format())
    make('src/bridge_marks.cpp', HEAD.format(what='The marks (src/marks.h), as the windows ask for them.') + marks + TAIL.format())
    make('src/bridge_zip.cpp', HEAD.format(what='Zips, as the windows ask for them: compress, extract here, to a folder, to.') + zips + TAIL.format())
    print('bridge.cpp: %d lines' % s.count('\n'))


if __name__ == '__main__':
    {'name': name, 'split': split}[sys.argv[1]]()
