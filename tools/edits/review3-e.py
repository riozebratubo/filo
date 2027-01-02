"""Review round 3 (2027-01-01), part e: a zip entry's safe name (src/zipnames.cpp,
cut from src/zip.cpp) and the journal's dealing of steps (src/journal_steps.h,
used by src/journal.cpp), each where a test can reach it."""
import io
import os

from subst import ROOT, sub


def read(path):
    return io.open(os.path.join(ROOT, path), encoding='utf-8', newline='').read()


def write(path, text):
    text = text.replace('\r\n', '\n').replace('\n', '\r\n')
    io.open(os.path.join(ROOT, path), 'w', encoding='utf-8', newline='').write(text)
    print('made %s' % path)


# ---- src/zipnames.cpp ----------------------------------------------------------------

p = 'src/zip.cpp'
s = read(p)
start = '    std::vector<fx::PathStr>  out;\r\n    fx::PathStr               part;\r\n    auto flush = [&] {'
end = '// The top folder every entry is under'
assert s.count(start) == 1
a = s.index(start)
b = s.index(end, a)
body = s[a:b]
origin = '''    // An archive not made on a system where "\\" is a letter of a name (Unix,
    // 3; macOS, 19) and written with it between the folders, as some Windows
    // programs do against the format's word: its parts all the same. Taken as
    // a letter where "\\" is one, "dir\\a.txt" came out one file of that name.
    const mz_uint made_on = st.m_version_made_by >> 8;
    const bool    back    = !fx::kDrivePaths && made_on != 3 && made_on != 19;
'''.replace('\n', '\r\n')
assert body.count(origin) == 1, 'the lines that say where the archive was made'
body = body.replace(origin, '')
s = s[:a] + origin + '    return safe_parts(name, back);\r\n}\r\n\r\n' + s[b:]
s = s.replace('#include "src/listing.h"\r\n', '#include "src/listing.h"\r\n#include "src/zipnames.h"\r\n', 1)
io.open(os.path.join(ROOT, p), 'w', encoding='utf-8', newline='').write(s)
print('ok %s' % p)

write('src/zipnames.h', '''// A zip entry's name made safe to write under a folder (src/zip.h), as plain
// text work: tests/zipnames_test.cpp.
#pragma once

#include "src/os.h"

#include <vector>

namespace fx {
namespace zip {

// `name`'s parts, none of them "..", a drive or a character the system
// refuses; on Windows a device's name gets a "_" in front ("_CON.txt").
// Empty when nothing is left, or when a part is ".." (the entry would leave
// the folder: refused whole). `back`: a "\\" parts the name too, where it is
// otherwise a letter of one (an archive written so on another system).
std::vector<PathStr> safe_parts(const PathStr& name, bool back);

} // namespace zip
} // namespace fx
''')

write('src/zipnames.cpp', '''// See src/zipnames.h. (Moved here as it was, from src/zip.cpp's parts_of().)
#include "src/zipnames.h"

#include "src/listing.h"

namespace fx {
namespace zip {

std::vector<fx::PathStr> safe_parts(const fx::PathStr& name, bool back)
{
''' + body.rstrip('\r\n') + '''

} // namespace zip
} // namespace fx
''')

# ---- src/journal_steps.h ---------------------------------------------------------------

write('src/journal_steps.h', '''// The undo journal's dealing of steps (src/journal.h), as plain work on lists:
// what an undo that worked in part leaves where, what a redo that did not
// finish still owes, and which of the oldest steps are let go.
// tests/journal_steps_test.cpp.
#pragma once

#include "src/journal.h"

#include <unordered_set>
#include <vector>

namespace fx {
namespace journal {

inline PathStr step_key(PathStr s)
{
    os::name_key(s);
    return s;
}

// A pair, as a redo's and the step's are matched: by its source (a copy's
// may be made under another name the second time), a new item by itself.
inline PathStr pair_key(const Pair& p) { return step_key(p.from.empty() ? p.to : p.from); }

// An undone step's pairs dealt out by what its job said: those it undid
// (`done`) go to the redo list, those no longer there (`gone`) are dropped,
// the rest stay to be tried again. Each is named by the path the undo acted
// on: the pair's `from` with `by_src` (a delete, a properties change), else
// its `to`. Names are told apart as the system tells them.
struct Dealt
{
    std::vector<Pair> redone, left;
    size_t            dropped = 0;
};
inline Dealt deal(std::vector<Pair> all, bool by_src, const std::vector<PathStr>& done, const std::vector<PathStr>& gone)
{
    std::unordered_set<PathStr> did, lost;
    for (const PathStr& d : done)
        did.insert(step_key(d));
    for (const PathStr& g : gone)
        lost.insert(step_key(g));
    Dealt out;
    for (Pair& p : all) {
        const PathStr k = step_key(by_src ? p.from : p.to);
        if (did.count(k))
            out.redone.push_back(std::move(p));
        else if (lost.count(k))
            ++out.dropped;
        else
            out.left.push_back(std::move(p));
    }
    return out;
}

// What a redo that did not finish still owes: the pairs whose pair_key() is
// not among `did`.
inline std::vector<Pair> not_done(std::vector<Pair> all, const std::unordered_set<PathStr>& did)
{
    std::vector<Pair> left;
    for (Pair& p : all)
        if (!did.count(pair_key(p)))
            left.push_back(std::move(p));
    return left;
}

// How many of the oldest steps go, given each step's count of pairs (oldest
// first): past `most_steps` steps, or past `most_pairs` pairs in all. The
// newest always stays.
inline size_t oldest_to_drop(const std::vector<size_t>& pair_counts, size_t most_steps, size_t most_pairs)
{
    size_t pairs = 0;
    for (const size_t n : pair_counts)
        pairs += n;
    size_t drop = 0;
    while (pair_counts.size() - drop > 1 && (pair_counts.size() - drop > most_steps || pairs > most_pairs))
        pairs -= pair_counts[drop++];
    return drop;
}

} // namespace journal
} // namespace fx
''')

sub('src/journal.h', [
    ('''// and Ctrl+Y do it again. One for every Filo
// window, for this session, with no limit. A step is undone by the opposite''',
     '''// and Ctrl+Y do it again. One for every Filo
// window, for this session: the last 200 steps, fewer when they are huge (a
// million items in all). A step is undone by the opposite'''),
])

sub('src/journal.cpp', [
    ('#include "src/journal.h"\n', '#include "src/journal.h"\n#include "src/journal_steps.h"\n'),
    ('''fx::PathStr upper(fx::PathStr s)
{
    os::name_key(s);
    return s;
}

// A pair, as a redo's and the step's are matched: by its source (a copy's
// may be made under another name the second time), a new item by itself.
fx::PathStr pair_key(const Pair& p) { return upper(p.from.empty() ? p.to : p.from); }
''', '''// (pair_key(), deal(), not_done(), oldest_to_drop(): src/journal_steps.h.)
'''),
    ('''            std::vector<Pair> all = std::move(out.step.pairs);
            Step              left = std::move(out.step);
            left.pairs.clear();
            for (Pair& p : all)
                if (!out.did.count(pair_key(p)))
                    left.pairs.push_back(std::move(p));
''', '''            std::vector<Pair> all = std::move(out.step.pairs);
            Step              left = std::move(out.step);
            left.pairs = not_done(std::move(all), out.did);
'''),
    ('''        const size_t kMostSteps = 200, kMostPairs = 1000000;
        size_t       pairs      = 0;
        for (const Step& k : g_undo)
            pairs += k.pairs.size();
        size_t drop = 0;
        while (g_undo.size() - drop > 1 && (g_undo.size() - drop > kMostSteps || pairs > kMostPairs))
            pairs -= g_undo[drop++].pairs.size();
''', '''        const size_t        kMostSteps = 200, kMostPairs = 1000000;
        std::vector<size_t> counts;
        counts.reserve(g_undo.size());
        for (const Step& k : g_undo)
            counts.push_back(k.pairs.size());
        const size_t drop = oldest_to_drop(counts, kMostSteps, kMostPairs);
'''),
    ('''        auto up = [](fx::PathStr s) {
            os::name_key(s);
            return s;
        };
        std::unordered_set<fx::PathStr> did, lost;
        for (const fx::PathStr& d : done)
            did.insert(up(d));
        for (const fx::PathStr& g : gone)
            lost.insert(up(g));
        Step&      s      = it->second;
        const bool by_src = s.what == What::Recycle || s.what == What::Props;
        // The pairs moved out and dealt into the two (the step was copied
        // twice whole -- an undo of 100,000 items, every path twice -- and
        // both copies emptied); the step's own come back when neither is wanted.
        std::vector<Pair> all = std::move(s.pairs);
        s.pairs.clear();   // (a moved-from vector is only "valid": said empty, for the two copies)
        Step              redone = s, left = s;   // (no pairs in them now)
        size_t            dropped = 0;
        for (Pair& p : all) {
            const fx::PathStr k = up(by_src ? p.from : p.to);
            if (did.count(k))
                redone.pairs.push_back(std::move(p));
            else if (lost.count(k))
                ++dropped;
            else
                left.pairs.push_back(std::move(p));
        }
''', '''        Step&      s      = it->second;
        const bool by_src = s.what == What::Recycle || s.what == What::Props;
        // The pairs moved out and dealt into the two (the step was copied
        // twice whole -- an undo of 100,000 items, every path twice -- and
        // both copies emptied); the step's own come back when neither is wanted.
        const size_t all_n = s.pairs.size();   // (the step's count, before they are dealt out)
        Dealt        dealt = deal(std::move(s.pairs), by_src, done, gone);
        s.pairs.clear();   // (a moved-from vector is only "valid": said empty, for the two copies)
        Step         redone = s, left = s;   // (no pairs in them now)
        redone.pairs         = std::move(dealt.redone);
        left.pairs           = std::move(dealt.left);
        const size_t dropped = dealt.dropped;
'''),
    ('''            const size_t all_n = all.size();   // (the step's count, before they were dealt out)
''', ''),
])
