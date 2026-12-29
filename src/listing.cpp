// Reading a folder -- see listing.h.

#include "src/listing.h"
#include "src/listing_os.h"

#include "src/marks.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cwchar>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {

// ---- ordering ------------------------------------------------------------------

namespace {

// Upper case for every UTF-16 unit: what the system's own case-insensitive
// names use, at a table lookup a character. Filled by listing_init(), before
// any worker runs -- not a function's static, whose first use would be two
// workers at once.
fx::Unit g_upper[65536];

// What names are ordered by (and only ordered: two names are the same name by
// g_upper alone): upper case, and a letter with an accent as the letter under
// it, so a-cedilla-a-tilde-o stands beside "acao" rather than after "zebra". Punctuation
// and symbols keep their code order. Filled with g_upper.
fx::Unit g_order[65536];

inline const fx::Unit* upper_table() { return g_upper; }

inline bool digit(fx::Char c) { return c >= FX_T('0') && c <= FX_T('9'); }

} // namespace

void listing_init()
{
    listing_tables(g_upper, g_order);
}

void fold(fx::PathStr& s)
{
    if (!fx::kNamesFold) {
        // A name is told from another by its case too -- but for a path on a
        // volume that finds one whatever its case (a FAT stick, the usual Mac
        // volume): the helper knows the volumes.
        fx::os::name_key(s);
        return;
    }
    for (fx::Char& c : s)
        c = (fx::Char)g_upper[(uint16_t)c];
}

bool device_name(const fx::PathStr& name)
{
    fx::PathStr base = name.substr(0, name.find(FX_T('.')));
    while (!base.empty() && base.back() == FX_T(' '))
        base.pop_back();
    for (fx::Char& ch : base)
        if (ch >= FX_T('a') && ch <= FX_T('z'))
            ch = (fx::Char)(ch - FX_T('a') + FX_T('A'));
    if (base == FX_T("CON") || base == FX_T("PRN") || base == FX_T("AUX") || base == FX_T("NUL") || base == FX_T("CONIN$") || base == FX_T("CONOUT$"))
        return true;
    if (base.size() == 4 && (base.compare(0, 3, FX_T("COM")) == 0 || base.compare(0, 3, FX_T("LPT")) == 0)) {
        const fx::Char d = base[3];
        return (d >= FX_T('1') && d <= FX_T('9')) || d == 0x00B9 || d == 0x00B2 || d == 0x00B3;
    }
    return false;
}

std::string bad_name_why(const fx::PathStr& name, bool disk)
{
    // Where paths are one tree, a name is refused only its separator (and a
    // control character: the system would take one, and nothing shows it).
    if (!fx::kDrivePaths) {
        for (const fx::Char c : name)
            if ((unsigned)c < 32 || c == fx::kSep)
                return "a name cannot have a / nor a control character";
        if (name.size() > 255)
            return "a name can have 255 bytes at most";
        return std::string();
    }
    for (const fx::Char c : name)
        if ((unsigned)c < 32 || fx::tchr(FX_T("\\/:*?\"<>|"), c))
            return "a name cannot have any of  \\ / : * ? \" < > |  nor a control character";
    if (name.size() > 255)
        return "a name can have 255 characters at most";
    if (disk && device_name(name))
        return "\"" + narrow(name) + "\" is a name Windows keeps for a device";
    return std::string();
}

// Searching goes by g_order, not g_upper: without case and without accents,
// so "acao" finds "Ação" (and "ação" finds "Acao") -- the way names are sorted.
void fold_search(fx::PathStr& s)
{
    fx::map_units(s, g_order);
}

bool is_pattern(const fx::Char* needle, int n)
{
    for (int k = 0; k < n; ++k)
        if (needle[k] == FX_T('*') || needle[k] == FX_T('?'))
            return true;
    return false;
}

// A pattern with * (any run of letters, none too) or ? (one letter), over the
// whole name, as Windows' own "*.mp3": the letters written are the hits.
// Classic one-star backtracking: on a miss after a star, the star takes one
// more letter and the hits from there are dropped.
// (This and what follows it to match_score() read a name in units: os.h.)
bool glob(const fx::Unit* name, int len, const fx::Unit* needle, int n, std::vector<int>* hits)
{
    int    i = 0, j = 0, star = -1, mark = 0;
    size_t hmark = 0;
    while (i < len) {
        if (j < n && needle[j] != FX_T('*') && (needle[j] == FX_T('?') || g_order[(uint16_t)name[i]] == needle[j])) {
            if (hits && needle[j] != FX_T('?'))
                hits->push_back(i);
            ++i;
            ++j;
        } else if (j < n && needle[j] == FX_T('*')) {
            star  = j++;
            mark  = i;
            hmark = hits ? hits->size() : 0;
        } else if (star >= 0) {
            j = star + 1;
            i = ++mark;
            if (hits)
                hits->resize(hmark);
        } else {
            return false;
        }
    }
    while (j < n && needle[j] == FX_T('*'))
        ++j;
    return j == n;
}

namespace {

inline bool has_wild(const fx::Unit* needle, int n)
{
    for (int k = 0; k < n; ++k)
        if (needle[k] == FX_T('*') || needle[k] == FX_T('?'))
            return true;
    return false;
}

int match_units(const fx::Unit* name, int len, const fx::Unit* needle, int n, bool partial, int* at, std::vector<int>* hits)
{
    if (n <= 0)
        return 2;
    for (int k = 0; k < n; ++k) {
        if (needle[k] != FX_T('*') && needle[k] != FX_T('?'))
            continue;
        // Wildcards: the whole name against the pattern, full match or none.
        if (glob(name, len, needle, n, hits)) {
            if (at)
                *at = hits && !hits->empty() ? (*hits)[0] : 0;
            return 2;
        }
        if (hits)
            hits->clear();
        return 0;
    }
    const fx::Unit first = needle[0];
    for (int s = 0; s + n <= len; ++s) {
        if (g_order[(uint16_t)name[s]] != first)
            continue;
        int k = 1;
        while (k < n && g_order[(uint16_t)name[s + k]] == needle[k])
            ++k;
        if (k == n) {
            if (at)
                *at = s;
            if (hits)
                for (int i = 0; i < n; ++i)
                    hits->push_back(s + i);
            return 2;
        }
    }
    if (!partial)
        return 0;
    int k = 0;
    for (int i = 0; i < len && k < n; ++i)
        if (g_order[(uint16_t)name[i]] == needle[k]) {
            if (hits)
                hits->push_back(i);
            ++k;
        }
    if (k == n)
        return 1;
    if (hits)
        hits->clear();
    return 0;
}

inline bool alnum(fx::Unit c)
{
    // Letters and digits of any script: what is not punctuation, a space or a symbol.
    if (c >= FX_T('0') && c <= FX_T('9'))
        return true;
    // (0x2000-0x2FFF: general punctuation, arrows, symbols, boxes.)
    return g_upper[(uint16_t)c] != c || (c >= FX_T('A') && c <= FX_T('Z')) ||
           (c >= 0x00C0 && c != 0x00D7 && c != 0x00F7 && !(c >= 0x2000 && c < 0x3000));
}

inline bool lower(fx::Unit c) { return g_upper[(uint16_t)c] != c; }

// Where a word starts: the name's start, after a space or punctuation
// ("my_report", "a-b", "x.y", "(1)"), a capital after a small letter
// ("myReport"), digits after letters and letters after digits ("img2024").
bool word_start(const fx::Unit* name, int i)
{
    if (i == 0)
        return true;
    const fx::Unit a = name[i - 1], b = name[i];
    if (!alnum(a))
        return alnum(b);
    if (lower(a) && alnum(b) && !digit(b) && !lower(b))
        return true;
    return digit(a) != digit(b);
}

// The stem's length: up to the last dot (a leading dot is part of the name).
int stem_len(const fx::Unit* name, int len)
{
    for (int i = len - 1; i > 0; --i)
        if (name[i] == FX_T('.'))
            return i;
    return len;
}

int score_units(const fx::Unit* name, int len, const fx::Unit* needle, int n, bool partial, std::vector<int>* hits)
{
    if (hits)
        hits->clear();
    if (n <= 0)
        return 0;
    if (has_wild(needle, n)) {
        if (!glob(name, len, needle, n, hits))
            return 0;
        return 1000 - std::min(len, 500);   // the shorter name first
    }
    // Held as written: the best of every place it is held at.
    int best = -1, best_at = -1;
    const int stem = stem_len(name, len);
    for (int s = 0; s + n <= len; ++s) {
        int k = 0;
        while (k < n && g_order[(uint16_t)name[s + k]] == needle[k])
            ++k;
        if (k < n)
            continue;
        int sc = 10000;
        if (s == 0 && (n == len || n == stem))
            sc += 3000;   // the whole name, or the whole name but its extension
        if (s == 0)
            sc += 1500;
        else if (word_start(name, s))
            sc += 900;
        if (s + n == len || s + n == stem || (s + n < len && word_start(name, s + n)))
            sc += 200;   // ends where a word does
        sc -= std::min(s, 200) * 3;
        sc -= std::min(len - n, 300);
        if (sc > best) {
            best    = sc;
            best_at = s;
        }
    }
    if (best >= 0) {
        if (hits)
            for (int i = 0; i < n; ++i)
                hits->push_back(best_at + i);
        return best;
    }
    if (!partial)
        return 0;
    // Its letters in order: the best way to pick them, letters side by side
    // and at word starts counting most, each letter skipped a little against.
    // score[k][i]: needle[0..k] taken, needle[k] at name[i]. Over a long
    // name, the first way found (greedy) is enough.
    const int kMostDp = 512;
    if (len > kMostDp) {
        std::vector<int> greedy;
        if (match_units(name, len, needle, n, true, nullptr, &greedy) != 1)
            return 0;
        int sc = 0;
        for (size_t q = 0; q < greedy.size(); ++q)
            sc += 10 + (word_start(name, greedy[q]) ? 15 : 0) + (q > 0 && greedy[q] == greedy[q - 1] + 1 ? 20 : 0);
        if (hits)
            *hits = greedy;
        return sc;
    }
    const int kNo = -1000000000;
    // One buffer for each thread, kept between names (a sort of 100,000 partial
    // matches allocated two tables a name); the way back (`from`) only when the
    // letters are wanted -- a ranking needs the score alone.
    static thread_local std::vector<int> score_buf, from_buf;
    const size_t cells = (size_t)n * (size_t)len;
    score_buf.assign(cells, kNo);
    if (hits)
        from_buf.assign(cells, -1);
    std::vector<int>& score = score_buf;
    int* const        from  = hits ? from_buf.data() : nullptr;
    for (int k = 0; k < n; ++k) {
        // The best of score[k-1][j] + j for j < i - 1: a gap of i - j - 1 letters
        // costs one point a letter.
        int run = kNo, run_at = -1;
        for (int i = 0; i < len; ++i) {
            if (k > 0 && i >= 2) {
                const int j = i - 2;
                const int v = score[(size_t)(k - 1) * len + j];
                if (v > kNo && v + j > run) {
                    run    = v + j;
                    run_at = j;
                }
            }
            if (g_order[(uint16_t)name[i]] != needle[k])
                continue;
            const int bonus = 10 + (word_start(name, i) ? 15 : 0) + (i == 0 ? 10 : 0);
            int       v = kNo, at = -1;
            if (k == 0) {
                v = bonus - std::min(i, 30);
            } else {
                if (i >= 1) {
                    const int adj = score[(size_t)(k - 1) * len + (i - 1)];
                    if (adj > kNo) {
                        v  = adj + bonus + 20;
                        at = i - 1;
                    }
                }
                if (run > kNo && run - i + 1 + bonus > v) {
                    v  = run - i + 1 + bonus;
                    at = run_at;
                }
            }
            score[(size_t)k * len + i] = v;
            if (from)
                from[(size_t)k * len + i] = at;
        }
    }
    int end = -1, top = kNo;
    for (int i = 0; i < len; ++i)
        if (score[(size_t)(n - 1) * len + i] > top) {
            top = score[(size_t)(n - 1) * len + i];
            end = i;
        }
    if (end < 0 || top <= kNo)
        return 0;
    if (hits && from) {
        hits->assign((size_t)n, 0);
        int i = end;
        for (int k = n - 1; k >= 0 && i >= 0; --k) {
            (*hits)[(size_t)k] = i;
            i                  = from[(size_t)k * len + i];
        }
    }
    return top - std::min(len - n, 100) / 4;
}

} // namespace

int match(const fx::Char* name, int len, const fx::Char* needle, int n, bool partial, int* at, std::vector<int>* hits)
{
    const fx::Units in(name, len), with(needle, n);
    const int       kind = match_units(in.p, in.n, with.p, with.n, partial, at, hits);
    in.back(at, hits);
    return kind;
}

int match_score(const fx::Char* name, int len, const fx::Char* needle, int n, bool partial, std::vector<int>* hits)
{
    const fx::Units in(name, len), with(needle, n);
    const int       score = score_units(in.p, in.n, with.p, with.n, partial, hits);
    in.back(nullptr, hits);
    return score;
}

int compare_natural(const fx::Char* a, int na, const fx::Char* b, int nb)
{
    const fx::Unit* up  = g_order;
    int            tie = 0;   // the first place they differ only by an accent: what decides when nothing else does
    int i = 0, j = 0;
    while (i < na && j < nb) {
        const fx::Char ca = a[i], cb = b[j];
        if (digit(ca) && digit(cb)) {
            // Two runs of digits: the longer number (leading zeros aside) is the larger.
            int si = i, sj = j;
            while (si < na && a[si] == FX_T('0')) ++si;
            while (sj < nb && b[sj] == FX_T('0')) ++sj;
            int ei = si, ej = sj;
            while (ei < na && digit(a[ei])) ++ei;
            while (ej < nb && digit(b[ej])) ++ej;
            if (ei - si != ej - sj)
                return (ei - si) < (ej - sj) ? -1 : 1;
            for (int k = 0; k < ei - si; ++k)
                if (a[si + k] != b[sj + k])
                    return a[si + k] < b[sj + k] ? -1 : 1;
            // The same value: fewer leading zeros first, decided at the end.
            i = ei;
            j = ej;
            continue;
        }
        // (Past the digits a letter is read as a unit: more than one of the
        // name's own characters where it is not held in units.)
        int            ni = i, nj = j;
        const fx::Unit la = fx::unit_at(a, na, ni), lb = fx::unit_at(b, nb, nj);
        const fx::Unit ua = up[(uint16_t)la], ub = up[(uint16_t)lb];
        if (ua != ub)
            return ua < ub ? -1 : 1;
        if (tie == 0) {
            const fx::Unit xa = g_upper[(uint16_t)la], xb = g_upper[(uint16_t)lb];
            if (xa != xb)
                tie = xa < xb ? -1 : 1;
        }
        i = ni;
        j = nj;
    }
    if (i < na) return 1;
    if (j < nb) return -1;
    if (tie != 0)
        return tie;
    if (na != nb)
        return na < nb ? -1 : 1;
    // The same but for case, where case tells two names apart: by their own text.
    const int own = fx::kNamesFold ? 0 : fx::tmemcmp(a, b, (size_t)na);
    return own < 0 ? -1 : own > 0 ? 1 : 0;
}

uint64_t name_hash(const fx::Char* name, int len)
{
    uint64_t h = 1469598103934665603ull;   // FNV-1a over the upper-cased units
    for (int i = 0; i < len; ++i) {
        h ^= fx::kNamesFold ? (uint64_t)g_upper[(uint16_t)name[i]] : (uint64_t)(uint16_t)name[i];
        h *= 1099511628211ull;
    }
    return h;
}

bool same_name(const fx::Char* a, int na, const fx::Char* b, int nb)
{
    if (na != nb)
        return false;
    for (int i = 0; i < na; ++i)
        if (fx::kNamesFold ? g_upper[(uint16_t)a[i]] != g_upper[(uint16_t)b[i]] : a[i] != b[i])
            return false;
    return true;
}

namespace {

std::atomic<TypeNameFn> g_type_names{ nullptr };

// Entries ia and ib in `spec`'s order. `tx`, `ty`: their type names, for a
// sort by Type (null: by extension). `marked`: for a sort by Mark, each
// entry's mark looked up once (null: asked of marks::has at each compare).
bool entry_less(const Listing& l, const SortSpec& spec, uint32_t ia, uint32_t ib, const fx::PathStr* tx,
                const fx::PathStr* ty, const uint8_t* marked = nullptr)
{
    const Entry*   es    = l.entries.data();
    const fx::Char* names = l.names.data();
    const Entry&   x     = es[ia];
    const Entry&   y     = es[ib];
    if (spec.folders_first) {
        const bool dx = Listing::is_dir(x), dy = Listing::is_dir(y);
        if (dx != dy)
            return dx;   // folders stay on top either way round
    }
    int c = 0;
    switch (spec.key) {
    case SortKey::Modified:
        c = x.mtime < y.mtime ? -1 : x.mtime > y.mtime ? 1 : 0;
        break;
    case SortKey::Size:
        c = x.size < y.size ? -1 : x.size > y.size ? 1 : 0;
        break;
    case SortKey::Created:
        c = x.ctime < y.ctime ? -1 : x.ctime > y.ctime ? 1 : 0;
        break;
    case SortKey::Attributes:
        c = x.attrs < y.attrs ? -1 : x.attrs > y.attrs ? 1 : 0;
        break;
    case SortKey::Mark: {
        // Marked first (ascending); ties by name, as every field's.
        const bool mx = marked ? marked[ia] != 0 : marks::has(l, ia);
        const bool my = marked ? marked[ib] != 0 : marks::has(l, ib);
        c             = mx == my ? 0 : mx ? -1 : 1;
        break;
    }
    case SortKey::Crc32:
    case SortKey::Md5:
    case SortKey::Sha1:
    case SortKey::Sha256: {
        // Those with a hash first, whichever way round (the rest are still
        // being worked out, or have none); equal ones side by side.
        static const std::string none;
        const std::string& hx = ia < l.hashes.size() ? l.hashes[ia] : none;
        const std::string& hy = ib < l.hashes.size() ? l.hashes[ib] : none;
        const bool         kx = hx.size() > 1, ky = hy.size() > 1;
        if (kx != ky)
            return kx;
        if (kx)
            c = hx.compare(hy);
        break;
    }
    case SortKey::Type:
        // By the name the Type column shows ("JPEG image" for .jpg and .jpeg alike).
        if (tx && ty) {
            if (tx != ty)
                c = compare_natural(tx->data(), (int)tx->size(), ty->data(), (int)ty->size());
            break;
        }
        [[fallthrough]];   // no names known: by extension
    case SortKey::Extension:
        c = compare_natural(names + x.name + x.ext, x.len - x.ext, names + y.name + y.ext, y.len - y.ext);
        break;
    default:
        break;
    }
    if (c == 0) {
        c = compare_natural(names + x.name, x.len, names + y.name, y.len);
        if (spec.key != SortKey::Name)
            return c != 0 ? c < 0 : ia < ib;   // ties by name, always ascending
    }
    if (c == 0)
        return ia < ib;
    return spec.descending ? c > 0 : c < 0;
}

} // namespace

void set_type_names(TypeNameFn fn) { g_type_names.store(fn); }

const fx::PathStr* type_of(const Listing& l, uint32_t index)
{
    if (index < l.kinds.size() && !l.kinds[index].empty())
        return &l.kinds[index];
    const TypeNameFn fn = g_type_names.load();
    if (!fn)
        return nullptr;
    const Entry& e  = l.entries[index];
    const int    at = l.kind_at(e);
    return &fn(l.name(e) + at, e.len - at, Listing::is_dir(e));
}

bool sort_less(const Listing& l, const SortSpec& spec, uint32_t ia, uint32_t ib)
{
    if (spec.key == SortKey::Type)
        return entry_less(l, spec, ia, ib, type_of(l, ia), type_of(l, ib));
    return entry_less(l, spec, ia, ib, nullptr, nullptr);
}

namespace {

// `v` sorted by `less` (which never calls two entries equal: ties go by
// index, so the result is the one std::sort gives). A big one on several
// threads: each sorts a slice, then the slices are merged pairwise, the pairs
// of a round side by side. A folder of a million entries was one thread's
// sort with a natural compare at every step (and every header click there).
template <class Less>
void sort_parallel(std::vector<uint32_t>& v, const Less& less)
{
    const size_t   n  = v.size();
    const unsigned hw = std::thread::hardware_concurrency();
    const size_t   parts = std::min<size_t>(hw ? hw : 1, 8);
    if (n < 50000 || parts < 2) {
        std::sort(v.begin(), v.end(), less);
        return;
    }
    std::vector<size_t> at(parts + 1);
    for (size_t i = 0; i <= parts; ++i)
        at[i] = n * i / parts;
    {
        std::vector<std::thread> ts;
        for (size_t i = 1; i < parts; ++i)
            ts.emplace_back([&, i] { std::sort(v.begin() + (ptrdiff_t)at[i], v.begin() + (ptrdiff_t)at[i + 1], less); });
        std::sort(v.begin(), v.begin() + (ptrdiff_t)at[1], less);
        for (std::thread& t : ts)
            t.join();
    }
    std::vector<uint32_t> tmp(n);
    while (at.size() > 2) {
        std::vector<size_t>      next;
        std::vector<std::thread> ts;
        for (size_t i = 0; i + 1 < at.size(); i += 2) {
            next.push_back(at[i]);
            if (i + 2 < at.size()) {
                const size_t a = at[i], b = at[i + 1], e = at[i + 2];
                ts.emplace_back([&, a, b, e] {
                    std::merge(v.begin() + (ptrdiff_t)a, v.begin() + (ptrdiff_t)b, v.begin() + (ptrdiff_t)b,
                               v.begin() + (ptrdiff_t)e, tmp.begin() + (ptrdiff_t)a, less);
                });
            } else
                std::copy(v.begin() + (ptrdiff_t)at[i], v.begin() + (ptrdiff_t)at[i + 1], tmp.begin() + (ptrdiff_t)at[i]);
        }
        next.push_back(n);
        for (std::thread& t : ts)
            t.join();
        v.swap(tmp);
        at.swap(next);
    }
}

} // namespace

void sort_order(const Listing& l, const SortSpec& spec, std::vector<uint32_t>& order)
{
    const size_t n = l.entries.size();
    order.clear();
    order.reserve(n);
    for (size_t i = 0; i < n; ++i)
        if (!(l.entries[i].flags & kGone))
            order.push_back((uint32_t)i);
    if (spec.key == SortKey::Mark) {
        // Each entry's mark looked up once, here (a hash look-up a compare
        // was ~40 of them an entry); the comparisons then only read bytes.
        std::vector<uint8_t> marked;
        marks::fill(l, marked);
        sort_parallel(order, [&](uint32_t ia, uint32_t ib) {
            return entry_less(l, spec, ia, ib, nullptr, nullptr, marked.data());
        });
        return;
    }
    if (spec.key != SortKey::Type) {
        sort_parallel(order, [&](uint32_t ia, uint32_t ib) { return entry_less(l, spec, ia, ib, nullptr, nullptr); });
        return;
    }
    // By Type: each entry's type name looked up once (one per extension is
    // asked of the shell; the rest come from its cache), not at every comparison.
    // (Looked up here, on this thread: the comparisons then only read them.)
    std::vector<const fx::PathStr*> types(n, nullptr);
    for (uint32_t i : order)
        types[i] = type_of(l, i);
    sort_parallel(order, [&](uint32_t ia, uint32_t ib) { return entry_less(l, spec, ia, ib, types[ia], types[ib]); });
}

size_t sort_place(const Listing& l, const SortSpec& spec, const std::vector<uint32_t>& order, uint32_t index)
{
    return (size_t)(std::upper_bound(order.begin(), order.end(), index,
                                     [&](uint32_t a, uint32_t b) { return sort_less(l, spec, a, b); }) -
                    order.begin());
}

} // namespace fx
