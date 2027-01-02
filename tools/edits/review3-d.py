"""Review round 3 (2027-01-01), part d: the plain logic moved where a test can
reach it, cut by anchors and not retyped.

- src/cmdline.cpp: a command's parameters written out and quoted (from
  src/commands.cpp), and a line parted into its arguments (from
  src/posix/commands_posix.cpp).
- src/batchname.cpp: batch rename's tokens, counter and cases (from src/batch.cpp).
- src/zipnames.cpp: a zip entry's name made safe (from src/zip.cpp).
- src/journal_steps.h: how an undo that worked in part is dealt out, and which
  of the oldest steps are let go (from src/journal.cpp).
"""
import io
import os

from subst import ROOT, sub


def read(path):
    return io.open(os.path.join(ROOT, path), encoding='utf-8', newline='').read()


def write(path, text):
    text = text.replace('\r\n', '\n').replace('\n', '\r\n')
    io.open(os.path.join(ROOT, path), 'w', encoding='utf-8', newline='').write(text)
    print('made %s' % path)


def cut(text, start, end, path):
    """text without [start, end) -- `end` itself stays -- and what was cut."""
    a = text.index(start)
    assert text.count(start) == 1, (path, start)
    b = text.index(end, a)
    return text[:a] + text[b:], text[a:b]


# ---- src/cmdline.cpp -----------------------------------------------------------------

p = 'src/commands.cpp'
s = read(p)
s, quoting = cut(s, '// `text` as it stands between two double quotes', 'fx::PathStr leaf(const fx::PathStr& path)', p)
s, expanding = cut(s, '// `text` with its placeholders written out.', '// Whether the command takes this selection', p)
s = s.replace('#include "src/bridge.h"\r\n', '#include "src/bridge.h"\r\n#include "src/cmdline.h"\r\n', 1)
s = s.replace('// ---- running ---------------------------------------------------------------------\r\n',
              '// ---- running ---------------------------------------------------------------------\r\n'
              '\r\n// (The parameters written out and quoted: src/cmdline.h.)\r\nusing cmdline::expand;\r\n', 1)
io.open(os.path.join(ROOT, p), 'w', encoding='utf-8', newline='').write(s)

p = 'src/posix/commands_posix.cpp'
s = read(p)
s, parting = cut(s, '// A line of parameters as its arguments:', 'bool runs(const std::string& path)', p)
s = s.replace('#include "src/bridge_os.h"\r\n', '#include "src/bridge_os.h"\r\n#include "src/cmdline.h"\r\n', 1)
s = s.replace('std::vector<std::string> args = arguments(line);', 'std::vector<std::string> args = cmdline::arguments(line);', 1)
io.open(os.path.join(ROOT, p), 'w', encoding='utf-8', newline='').write(s)

write('src/cmdline.h', '''// A command's line (src/commands.h), as plain text work: its parameters
// written out with each placeholder's value, quoted where a program's reading
// of its command line would take a value apart, and a line parted into its
// arguments the same way back. Nothing of the app here: tests/cmdline_test.cpp.
#pragma once

#include "src/os.h"

#include <string>
#include <vector>

namespace fx {
namespace cmdline {

// `text` as it stands between two double quotes: a double quote in it escaped
// (\\"), the backslashes right before it doubled. `closing`: the closing quote
// comes right after, so the backslashes at its end are doubled too.
PathStr escaped(const PathStr& text, bool closing);

// `path` as one argument: as it is, or in quotes when it needs them.
PathStr quoted(const PathStr& path);

// `text` with its placeholders written out ({items} {item} {folder} {name}
// {stem} {ext}). `items`: the paths of this start; `folder`: the folder shown.
PathStr expand(PathStr text, const std::vector<PathStr>& items, const PathStr& folder);

// A line as its arguments: parted at blanks, what is between double quotes
// kept whole (the quotes go), \\" a quote, \\\\ before a quote a backslash.
// What quoted() and expand() write comes back as it was.
std::vector<std::string> arguments(const std::string& line);

} // namespace cmdline
} // namespace fx
''')

write('src/cmdline.cpp', '''// See src/cmdline.h. (Moved here as they were: from src/commands.cpp, and
// arguments() from src/posix/commands_posix.cpp.)
#include "src/cmdline.h"

namespace fx {
namespace cmdline {

namespace {

fx::PathStr leaf(const fx::PathStr& path)
{
    const size_t cut = path.find_last_of(fx::kSep);
    return cut == fx::PathStr::npos || cut + 1 >= path.size() ? path : path.substr(cut + 1);
}

} // namespace

''' + quoting + expanding + parting + '''} // namespace cmdline
} // namespace fx
''')

# ---- src/batchname.cpp ---------------------------------------------------------------

p = 'src/batch.cpp'
s = read(p)
s, item = cut(s, 'struct Item\r\n{\r\n    fx::PathStr  path, dir, stem, ext;', 'int                       g_pane = 0;', p)
s, naming = cut(s, 'fx::PathStr two(int n, int width)', '// (Names Windows keeps for devices', p)
s = s.replace('#include "src/batch.h"\r\n', '#include "src/batch.h"\r\n#include "src/batchname.h"\r\n', 1)
io.open(os.path.join(ROOT, p), 'w', encoding='utf-8', newline='').write(s)

sub('src/batch.cpp', [
    ('''    if (re) {
        if (!re->valid)
            return s;
        return widen(dil::regex_replace(narrow(s), *re, with8, true));
    }
    fx::PathStr out;
    for (size_t at = 0;;) {
        const size_t hit = s.find(find, at);
        if (hit == fx::PathStr::npos) {
            out += s.substr(at);
            break;
        }
        out += s.substr(at, hit - at) + with;
        at = hit + find.size();
    }
    return out;
}
''', '''    if (re) {
        if (!re->valid)
            return s;
        return widen(dil::regex_replace(narrow(s), *re, with8, true));
    }
    return replaced_plain(s, find, with);
}
'''),
    ('''    auto control = [](const fx::PathStr& s) {
        for (fx::Char ch : s)
            if ((unsigned)ch < 32)   // (as a number: a byte of a letter past ASCII is none)
                return true;   // a tab or a line break (pasted, or from an expression): never in a name
        return false;
    };
''', ''),
    ('''        std::string why;
        // (Where paths are one tree a name is refused only its separator, a
        // control character and the two names of dots: Windows' own rules --
        // no colon, no question mark, no "con" -- were asked of every system.)
        const bool unusable = name.empty() ? true : fx::kDrivePaths
                                  ? name.find_first_of(FX_T("\\\\/:*?\\"<>|")) != fx::PathStr::npos || name.back() == FX_T('.') ||
                                        name.back() == FX_T(' ')
                                  : name.find(fx::kSep) != fx::PathStr::npos || name == FX_T(".") || name == FX_T("..");
        if (name.empty() || unusable || control(name))
            why = os::worded("not a name {system} takes");
        else if (name.size() > 255)
            why = fx::kDrivePaths ? "longer than the 255 characters a name can have" : "longer than the 255 bytes a name can have";
        else if (fx::kDrivePaths && device_name(name))
            why = "a name Windows keeps for a device";
''', '''        std::string why = name_refused(name);   // (src/batchname.h)
'''),
])

write('src/batchname.h', '''// Batch rename's naming (src/batch.h), as plain text work: a pattern's tokens
// filled in for one item, the counter, find and replace as written, the
// cases, and why a name cannot be one. Nothing of the window here:
// tests/batchname_test.cpp.
#pragma once

#include "src/os.h"

#include <cstdint>
#include <string>

namespace fx {
namespace batch {

// One item to rename, as the window took it.
''' + item.rstrip('\r\n') + '''

// "7", 3 -> "007".
PathStr two(int n, int width);

// Whether a pattern has a date token ([YMD], [hms]).
bool has_date(const PathStr& pattern);

// The pattern with its tokens filled in for `it`: [N] its name without the
// extension, [E] the extension, [C] the counter (`n`, at least `digits`
// digits), [YMD] and [hms] of `st` (its local time), [P] its folder's name.
// Anything else in brackets stays as written.
PathStr fill(const PathStr& pattern, const Item& it, long long n, int digits, const os::DateTime& st);

// `s` in a case: 0 as it is, 1 lower, 2 UPPER, 3 Each Word, 4 First letter.
PathStr cased(const PathStr& s, int mode);

// A whole new name in `mode`'s case: Each Word and First letter go over the
// name only, its extension put in small letters (not for a folder).
PathStr cased_name(const PathStr& full, int mode, bool folder);

// Every `find` in `s` replaced by `with`, as written (no expression).
PathStr replaced_plain(const PathStr& s, const PathStr& find, const PathStr& with);

// Why `name` cannot be an item's new name on this system ("" when it can):
// empty, a letter the system refuses, too long, a device's name.
std::string name_refused(const PathStr& name);

} // namespace batch
} // namespace fx
''')

write('src/batchname.cpp', '''// See src/batchname.h. (Moved here as they were, from src/batch.cpp.)
#include "src/batchname.h"

#include "src/listing.h"

#include <cstdio>

namespace fx {
namespace batch {

namespace {

fx::PathStr upper(fx::PathStr s)
{
    os::upper(s);
    return s;
}

fx::PathStr lower(fx::PathStr s)
{
    os::lower(s);
    return s;
}

fx::PathStr leaf(const fx::PathStr& p)
{
    const size_t cut = p.find_last_of(fx::kSep);
    return cut == fx::PathStr::npos ? p : p.substr(cut + 1);
}

} // namespace

''' + naming + '''fx::PathStr replaced_plain(const fx::PathStr& s, const fx::PathStr& find, const fx::PathStr& with)
{
    if (find.empty())
        return s;
    fx::PathStr out;
    for (size_t at = 0;;) {
        const size_t hit = s.find(find, at);
        if (hit == fx::PathStr::npos) {
            out += s.substr(at);
            break;
        }
        out += s.substr(at, hit - at) + with;
        at = hit + find.size();
    }
    return out;
}

std::string name_refused(const fx::PathStr& name)
{
    auto control = [](const fx::PathStr& s) {
        for (fx::Char ch : s)
            if ((unsigned)ch < 32)   // (as a number: a byte of a letter past ASCII is none)
                return true;   // a tab or a line break (pasted, or from an expression): never in a name
        return false;
    };
    // (Where paths are one tree a name is refused only its separator, a
    // control character and the two names of dots: Windows' own rules --
    // no colon, no question mark, no "con" -- were asked of every system.)
    const bool unusable = name.empty() ? true : fx::kDrivePaths
                              ? name.find_first_of(FX_T("\\\\/:*?\\"<>|")) != fx::PathStr::npos || name.back() == FX_T('.') ||
                                    name.back() == FX_T(' ')
                              : name.find(fx::kSep) != fx::PathStr::npos || name == FX_T(".") || name == FX_T("..");
    if (name.empty() || unusable || control(name))
        return os::worded("not a name {system} takes");
    if (name.size() > 255)
        return fx::kDrivePaths ? "longer than the 255 characters a name can have" : "longer than the 255 bytes a name can have";
    if (fx::kDrivePaths && device_name(name))
        return "a name Windows keeps for a device";
    return std::string();
}

} // namespace batch
} // namespace fx
''')
