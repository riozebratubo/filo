"""The split of src/barorder.cpp (review round 6), as it was done: the record of the edit, not a
tool to run again. The bar's order as plain work on lists of keys -- the default, a saved order
brought up to the pieces there are, the edits -- goes to src/barkeys.cpp as it was written, so a
test can reach it (tests/barkeys_test.cpp); what needs the settings or a window stays.

    python tools/edits/barkeys-split.py      (from a tree where src/barorder.cpp is still whole)
"""
import io
import os
import sys

from subst import ROOT, sub

path = os.path.join(ROOT, 'src', 'barorder.cpp')
text = io.open(path, encoding='utf-8', newline='').read()
NL = '\r\n' if '\r\n' in text else '\n'


def at(mark):
    if text.count(mark) != 1:
        print('NOT WRITTEN: %r found %d times' % (mark, text.count(mark)))
        sys.exit(1)
    return text.index(mark)


a = at('// The built-in pieces in the default order')
f = at('bool is_div(const std::string& k)')
b = text.index("// ---- a window's bar ---", f)   # (the first of the two: the helpers' end)
c = at('// ---- the order ---')
s1 = at('void save(const std::vector<std::string>& keys')
s2 = at('std::vector<std::string> moved(const std::vector<std::string>& keys, int from, int to)')
d = at('// ---- what a window shows ---')

tables, helpers = text[a:f], text[f:b]
order_a, kept, order_b = text[c:s1], text[s1:s2], text[s2:d]

old_known = NL.join([
    '    std::vector<std::string> known;',
    '    for (const char* k : kDefault)',
    '        if (!is_div(k))',
    '            known.push_back(k);',
    '    for (const std::string& id : cmd_ids)',
    '        known.push_back("cmd:" + id);',
    ''])
if kept.count(old_known) != 1:
    print('NOT WRITTEN: save()\'s list of known pieces not found')
    sys.exit(1)
kept = kept.replace(old_known, '    const std::vector<std::string> known = known_of(cmd_ids);' + NL)

L = lambda *lines: NL.join(lines) + NL

new_cpp = (L('// See src/barkeys.h. (Moved here as they were, from src/barorder.cpp.)',
             '#include "src/barkeys.h"',
             '',
             '#include <algorithm>',
             '#include <unordered_set>',
             '',
             'namespace fx {',
             'namespace bar {',
             '',
             'namespace {',
             '')
           + tables
           + L('} // namespace', '')
           + helpers
           + order_a
           + L('std::vector<std::string> known_of(const std::vector<std::string>& cmd_ids)',
               '{',
               '    std::vector<std::string> known;',
               '    for (const char* k : kDefault)',
               '        if (!is_div(k))',
               '            known.push_back(k);',
               '    for (const std::string& id : cmd_ids)',
               '        known.push_back("cmd:" + id);',
               '    return known;',
               '}',
               '')
           + order_b.rstrip('\r\n') + NL
           + L('', '} // namespace bar', '} // namespace fx'))

new_bar = (text[:a] + text[b:c]
           + L('// ---- the order, saved ---------------------------------------------------------',
               '// (What the order is and how it is edited: src/barkeys.cpp.)',
               '')
           + kept + text[d:])

io.open(os.path.join(ROOT, 'src', 'barkeys.cpp'), 'w', encoding='utf-8', newline='').write(new_cpp)
io.open(path, 'w', encoding='utf-8', newline='').write(new_bar)
print('ok src/barkeys.cpp (%d lines), src/barorder.cpp (%d -> %d lines)'
      % (new_cpp.count('\n'), text.count('\n'), new_bar.count('\n')))

# The header: the Slot numbers and the order's declarations go to src/barkeys.h (written by
# hand, beside this); src/barorder.h keeps what needs the settings or a window.
sub('src/barorder.h', [
    ("""#include "globals.dil.h"

#include "dil/runtime/dil.h"
""",
     """#include "src/barkeys.h"

#include "globals.dil.h"

#include "dil/runtime/dil.h"
"""),
    ("""// The fixed buttons, in the order browser.dil registers them (attach) and the
// order BarPlan.pv lists them in.
enum Slot
{
    STree, SBack, SForward, SUp, SPath, SPin, SSearch, SView, SSort, SRefresh,
    SNewFolder, SNewFile, SRename, SDelete, SCut, SCopy, SPaste,
    SRestore, SRestoreWhole, SDeleteForever, SEmptyBin,
    SCount
};

// ---- the order ---------------------------------------------------------------

// The default bar: today's, with a "cmd:<id>" for each command at its end.
std::vector<std::string> defaults(const std::vector<std::string>& cmd_ids);
// What is saved, made the order to show: unknown keys and commands no longer
// on the toolbar dropped, new pieces put in. Empty saved: the default.
std::vector<std::string> merge(const std::string& order, const std::string& known,
                               const std::vector<std::string>& cmd_ids);
// Saved as the order""",
     """// (The fixed buttons' numbers, Slot, and the order as plain lists of keys --
// defaults(), merge(), moved(), removed(), inserted(), deleted(): src/barkeys.h.)

// ---- the order, saved ---------------------------------------------------------

// Saved as the order"""),
    ("""
// Edits of an order (the window's copy while it is edited).
std::vector<std::string> moved(const std::vector<std::string>& keys, int from, int to);
std::vector<std::string> removed(const std::vector<std::string>& keys, int at);
// `key` put right after `at` (-1 or past the end: at the end).
std::vector<std::string> inserted(const std::vector<std::string>& keys, int at, const std::string& key);
// The pieces that could be put back: every built-in one and command not in `keys`
// (path and search are never deleted), in the default order.
std::vector<std::string> deleted(const std::vector<std::string>& keys, const std::vector<std::string>& cmd_ids);
// Whether the user may delete it.
bool deletable(const std::string& key);
// How many dividers the order has; a "cmd:<id>" key's index in `cmd_ids` (-1: none).
int divs(const std::vector<std::string>& keys);
int cmd_index(const std::string& key, const std::vector<std::string>& cmd_ids);
""",
     ""),
])
sub('CMakeLists.txt', [
    ("""    src/barorder.cpp
""",
     """    src/barorder.cpp
    src/barkeys.cpp
"""),
])
