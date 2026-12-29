# The edit that put Filo's matching and scoring of a typed needle
# (src/listing.cpp match, match_score) on DIL's shared engine (dil/search):
# the pattern matcher, the held-as-written and letters-in-order passes that
# were here are the engine's now, with Filo's rules as its Options::files().
# What a name's letters fold to, where its words start and where its
# extension is stay here. tests/search_golden_test.cpp holds every result to
# what it was. Kept as the edit's record; run once, from the repository's top.
import io

p = 'src/listing.cpp'
raw = io.open(p, encoding='utf-8', newline='').read()
crlf = '\r\n' in raw
s = raw.replace('\r\n', '\n')


def cut(start, end, new):
    """From the line that starts with `start` up to (not with) the line that starts with `end`."""
    global s
    a = s.index('\n' + start) + 1
    assert s.count('\n' + start) == 1, start
    b = s.index('\n' + end, a) + 1
    s = s[:a] + new + s[b:]


cut('// A pattern with * (any run of letters, none too) or ? (one letter), over the',
    'inline bool alnum(fx::Unit c)',
    '''// (What follows to match_score() reads a name in units: os.h. The matching
// itself -- a pattern with * and ?, the needle held as written, its letters
// in order, and how each is scored -- is DIL's dil/search, with a file
// name's rules: kSearch.)
namespace {

''')
cut('int score_units(const fx::Unit* name, int len, const fx::Unit* needle, int n, bool partial, std::vector<int>* hits)',
    '} // namespace\n\nint match(const fx::Char* name',
    '''// A name as the engine reads it: each unit folded as a search folds it
// (g_order: without case, without accents), its word starts and its stem.
struct SearchName
{
    const fx::Unit* p;
    int             n;

    int      size() const { return n; }
    fx::Unit at(int i) const { return g_order[(uint16_t)p[i]]; }
    bool     word_start(int i) const { return fx::word_start(p, i); }
    int      stem() const { return stem_len(p, n); }
    uint64_t letters() const { return ~0ull; }   // (no mask kept: Options::letter_mask is off)
};

// A file name's rules: patterns, the extension, the best of every placing.
const dil::search::Options kSearch = dil::search::Options::files();

''')
old = '''    const fx::Units in(name, len), with(needle, n);
    const int       kind = match_units(in.p, in.n, with.p, with.n, partial, at, hits);
'''
assert s.count(old) == 1
s = s.replace(old, '''    const fx::Units in(name, len), with(needle, n);
    const int       kind = dil::search::find(SearchName{ in.p, in.n }, with.p, with.n, partial, kSearch, at, hits);
''')
old = '''    const int       score = score_units(in.p, in.n, with.p, with.n, partial, hits);
'''
assert s.count(old) == 1
s = s.replace(old, '''    const int       score = dil::search::score(SearchName{ in.p, in.n }, with.p, with.n, partial, kSearch, hits);
''')
old = '#include "src/marks.h"\n'
assert s.count(old) == 1
s = s.replace(old, old + '\n#include "dil/search/dil_search.h"\n')
io.open(p, 'w', encoding='utf-8', newline='').write(s.replace('\n', '\r\n') if crlf else s)
print('done')
