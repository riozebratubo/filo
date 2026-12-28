# Review round 2, item 16, second part (2026-12-28): each_ini() reads a
# program's own entry only now; the text kept for the lists of programs went
# with ini_value() (review2-mime-lists.py). Run from the filo folder.
import io, re

path = 'src/linux/apps_linux.cpp'
s = io.open(path, encoding='utf-8', newline='').read()
a = s.index('// A key file\'s text. The lists of programs')
b = s.index('// A key file\'s lines: fn(section, key, value).')
s = s[:a] + s[b:]
old = '''    // The file's text, kept for the file as it is (its date and size): a menu
    // opened on an item asks for the same few files a score of times -- every
    // mimeapps.list and mimeinfo.cache, for each kind the item is -- on the
    // frame thread, and each was read from the disk anew.
    std::string text;
    if (!ini_text(path, text))
        return;
'''.replace('\n', '\r\n')
new = '''    // (A program's own entry: entry() keeps what was read of it. The lists
    // of programs are ini_value()'s.)
    std::string text;
    if (!os::read_file(path, text, 16 << 20))
        return;
'''.replace('\n', '\r\n')
assert s.count(old) == 1
s = s.replace(old, new)
io.open(path, 'w', encoding='utf-8', newline='').write(s)
print('ok')
