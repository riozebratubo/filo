// Batch rename -- see batch.h.

#include "src/batch.h"
#include "src/work.h"

#include "src/bridge.h"
#include "src/journal.h"
#include "src/listing.h"
#include "src/ops.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_regex.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace batch {

namespace {

struct Item
{
    fx::PathStr  path, dir, stem, ext;   // ext without its dot
    int64_t      modified = 0;   // FILETIME ticks, UTC
    bool         folder = false;
};

int                       g_pane = 0;
std::vector<Item>         g_items;
std::vector<fx::PathStr>  g_new;     // each item's new full path
dil::VecModel<ui::BatchRow> g_rows;
// Each item's path in upper case, and those as a set.
std::vector<fx::PathStr>              g_upper_paths;
std::unordered_set<fx::PathStr>       g_ours;

// What is "already there", by a listing of each folder the items are in, read
// once (a name was asked of the disk for each new name, on the frame thread:
// every change to the pattern makes every new name new, so 5,000 items on a
// share were 5,000 round trips a pause in typing). recheck() reads them again
// off the frame thread. A folder that cannot be listed falls back to asking
// a name at a time (g_there).
struct Folder
{
    fx::PathStr                      path;    // as the items have it
    bool                             listed = false;
    std::unordered_set<fx::PathStr>  names;   // upper case, long and short names
    // Each 8.3 name that is not also a long name (upper case) -> the item's
    // long name: a new name taken by one is said as such ("already there"
    // named no item the window shows).
    std::unordered_map<fx::PathStr, fx::PathStr> shorts;
};
std::unordered_map<fx::PathStr, Folder> g_folders;    // upper-case folder path -> its listing
std::unordered_map<fx::PathStr, bool>   g_there;      // the fallback: upper path -> there when asked
size_t                                   g_recheck_at = 0;   // recheck(): where the next few fallbacks start
bool                                     g_there_asking = false;   // recheck()'s fallback asks on their worker
uint64_t                                 g_gen        = 0;   // open() starts a new one: a relist from before is dropped
bool                                     g_relisting  = false;
std::chrono::steady_clock::time_point    g_relist_after;     // not again before (a slow folder is read less often)
// The items' folders being listed on a worker (open()): until they are in,
// nothing is "already there" and Rename waits (ui::Batch::checking). They
// were listed on the frame thread at the first name typed -- a whole share
// folder, or hundreds of a search's folders, in one keystroke.
bool                                     g_checking   = false;
// The folder that worker is listing now: past kSlowCheckMs it is named in the
// window ("waiting for \\server\x"). It said only "checking..." for as long as
// a share that does not answer took -- for good, with Rename never enabled.
struct CheckingAt
{
    std::mutex   m;
    fx::PathStr  path;
};
const int        kSlowCheckMs = 3000;
dil::TimerHandle g_check_timer;

// What the window said last (recheck() makes the preview again with it).
struct Asked
{
    std::string pattern = "[N]", ext = "[E]", find, replace;
    int         start = 1, step = 1, digits = 1, case_mode = 0;
    bool        regex = false;
} g_asked;
std::vector<int> g_clash_rows;   // the rows that cannot be renamed so, in order

fx::PathStr upper(fx::PathStr s)
{
    os::upper(s);
    return s;
}

// A name or a path as names are told apart: what the sets and maps here go by.
fx::PathStr key_of(fx::PathStr s)
{
    os::name_key(s);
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

// `dir`'s names, upper case (long and 8.3), and whose each 8.3 name is.
// False: it could not be listed.
bool list_names(const fx::PathStr& dir, std::unordered_set<fx::PathStr>& out,
                std::unordered_map<fx::PathStr, fx::PathStr>& shorts)
{
    out.clear();
    shorts.clear();
    fx::PathStr pattern = dir;
    if (pattern.empty() || pattern.back() != fx::kSep)
        pattern += fx::kSep;
    // A name's key as exists() asks for it: the last part of its whole path's
    // key. Where a name by itself says nothing of how its volume tells names
    // apart (kNamesFold false: os::name_key folds a path, never a bare name),
    // the key is made of the path -- made of the name alone, no name with a
    // small letter in it was ever found on a volume that folds (every usual
    // Mac volume, a FAT stick), and nothing was "already there".
    const fx::PathStr in_dir = pattern;   // the folder, with its separator
    const auto        name_key_of = [&](const fx::Char* name) {
        if (fx::kNamesFold)
            return key_of(name);
        return key_of(in_dir + name).substr(in_dir.size());
    };
    pattern += FX_T('*');
    bool           opened = false;
    const uint32_t e      = os::list_dir(long_path(pattern), os::kListShortNames, [&](const os::DirItem& f) {
        out.insert(name_key_of(f.name));
        if (f.short_name[0]) {
            fx::PathStr alt = key_of(f.short_name);
            out.insert(alt);
            shorts.emplace(std::move(alt), f.name);
        }
        return true;
    }, &opened);
    if (!opened)
        return e == os::err::not_found;   // (nothing in it)
    // (Stopped before its end -- a share gone for a moment: not listed, and
    // its names asked one by one. Taken whole, a name it had not given was
    // "free" in the preview.)
    return e == 0;
}

// Whether `path` (`key`: it upper case) is taken. `short_owner`: when it is
// an item's 8.3 name, that item's long name (else left empty).
bool exists(const fx::PathStr& key, const fx::PathStr& path, fx::PathStr* short_owner = nullptr)
{
    // (Upper case keeps the length: the folder ends at the same place in both.)
    const size_t cut = key.find_last_of(fx::kSep);
    if (cut != fx::PathStr::npos && cut < path.size()) {
        const fx::PathStr  folder = key.substr(0, cut);
        auto               f      = g_folders.find(folder);
        // Still being listed (open()): asked again when the listings are in.
        if (f == g_folders.end() && g_checking)
            return false;
        if (f == g_folders.end()) {
            Folder nf;
            nf.path   = path.substr(0, cut);
            nf.listed = list_names(nf.path, nf.names, nf.shorts);
            f         = g_folders.emplace(folder, std::move(nf)).first;
        }
        if (f->second.listed) {
            const fx::PathStr name = key.substr(cut + 1);
            if (!f->second.names.count(name))
                return false;
            if (short_owner) {
                const auto s = f->second.shorts.find(name);
                if (s != f->second.shorts.end() && key_of(s->second) != name)
                    *short_owner = s->second;
            }
            return true;
        }
    }
    const auto it = g_there.find(key);
    if (it != g_there.end())
        return it->second;
    if (g_there.size() > 200000)
        g_there.clear();
    const bool there = os::attrs(long_path(path)) != os::kAttrNone;
    g_there.emplace(key, there);
    return there;
}

fx::PathStr two(int n, int width)
{
    fx::Char buf[16];
    FX_SPRINTF(buf, 16, FX_T("%0*d"), width, n);
    return buf;
}

// Whether a pattern has a date token ([YMD], [hms]): only then is an item's
// local time worked out (utc_to_local: a lock and the zone's rules), for
// each item at each letter typed -- twice, the name's and the extension's.
bool has_date(const fx::PathStr& pattern)
{
    return pattern.find(FX_T("[YMD]")) != fx::PathStr::npos || pattern.find(FX_T("[hms]")) != fx::PathStr::npos;
}

// The pattern with its tokens filled in for item `i` (counter value `n`).
// `st`: the item's local time, as it was on that date (summer or winter
// time), as the list shows it -- read only when the pattern has a date token.
fx::PathStr fill(const fx::PathStr& pattern, const Item& it, long long n, int digits, const os::DateTime& st)
{
    fx::PathStr out;
    for (size_t i = 0; i < pattern.size();) {
        if (pattern[i] == FX_T('[')) {
            const size_t end = pattern.find(FX_T(']'), i);
            if (end != fx::PathStr::npos) {
                const fx::PathStr  t = pattern.substr(i + 1, end - i - 1);
                bool               ok = true;
                if (t == FX_T("N"))
                    out += it.stem;
                else if (t == FX_T("E"))
                    out += it.ext;
                else if (t == FX_T("C")) {
                    fx::Char buf[32];
                    FX_SPRINTF(buf, 32, FX_T("%0*lld"), digits < 1 ? 1 : digits, n);
                    out += buf;
                } else if (t == FX_T("YMD"))
                    out += two(st.year, 4) + two(st.month, 2) + two(st.day, 2);
                else if (t == FX_T("hms"))
                    out += two(st.hour, 2) + two(st.minute, 2) + two(st.second, 2);
                else if (t == FX_T("P"))
                    out += leaf(it.dir);
                else
                    ok = false;
                if (ok) {
                    i = end + 1;
                    continue;
                }
            }
        }
        out += pattern[i++];
    }
    return out;
}

fx::PathStr cased(const fx::PathStr& s, int mode)
{
    if (mode == 1)
        return lower(s);
    if (mode == 2)
        return upper(s);
    if (mode == 3 || mode == 4) {
        // Each Word: the first letter of every word up; First letter: of the first word only.
        fx::PathStr  out   = lower(s);
        bool         start = true;
        for (fx::Char& ch : out) {
            // An apostrophe is inside a word ("don't", not "Don'T").
            if (ch == FX_T('\'') || ch == 0x2019)
                continue;
            if (!os::is_alnum(ch)) {
                start = true;
                continue;
            }
            if (start) {
                ch = os::upper_char(ch);
                if (mode == 4)
                    return out;
            }
            start = false;
        }
        return out;
    }
    return s;
}

// A whole new name in `mode`'s case. Each Word / First letter go over the
// name only: its extension is not a word ("My Photo.jpg", not "My Photo.Jpg"),
// and is put in small letters as the rest of those modes does.
fx::PathStr cased_name(const fx::PathStr& full, int mode, bool folder)
{
    if (mode != 3 && mode != 4)
        return cased(full, mode);
    const size_t dot = folder ? fx::PathStr::npos : full.find_last_of(FX_T('.'));
    if (dot == fx::PathStr::npos || dot == 0)
        return cased(full, mode);
    return cased(full.substr(0, dot), mode) + lower(full.substr(dot));
}

// (Names Windows keeps for devices: fx::device_name, src/listing.h -- one
// test with zip extract and a plain rename.)

// `re`: the expression, made once for all the items (it was made again for
// each of them, at every letter typed); null for plain text.
fx::PathStr replaced(const fx::PathStr& s, const fx::PathStr& find, const fx::PathStr& with, const dil::Regex* re,
                      const std::string& with8)
{
    if (find.empty())
        return s;
    if (re) {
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

void set_again();

} // namespace

void open(int pane, const std::vector<fx::PathStr>& paths, const std::vector<int64_t>& modified,
          const std::vector<bool>& folders)
{
    g_pane = pane;
    g_items.clear();
    g_items.reserve(paths.size());
    for (size_t i = 0; i < paths.size(); ++i) {
        const fx::PathStr& p = paths[i];
        Item it;
        it.path = p;
        const size_t cut = p.find_last_of(fx::kSep);
        it.dir  = cut == fx::PathStr::npos ? fx::PathStr() : p.substr(0, cut);
        const fx::PathStr name = leaf(p);
        // As the list has them: the disk was asked about every item here, on
        // the frame thread (a hundred thousand selected, or a share, and the
        // window stood still).
        if (i < modified.size() && i < folders.size()) {
            it.modified = modified[i];
            it.folder   = folders[i];
        } else {
            os::Info a;
            if (os::stat(long_path(p), a)) {
                it.modified = a.mtime;
                it.folder   = (a.attrs & os::kAttrDir) != 0;
            }
        }
        const size_t dot = it.folder ? fx::PathStr::npos : name.find_last_of(FX_T('.'));
        it.stem = dot == fx::PathStr::npos || dot == 0 ? name : name.substr(0, dot);
        it.ext  = dot == fx::PathStr::npos || dot == 0 ? fx::PathStr() : name.substr(dot + 1);
        g_items.push_back(std::move(it));
    }
    g_upper_paths.clear();
    g_ours.clear();
    g_there.clear();
    g_folders.clear();
    ++g_gen;
    g_relisting    = false;   // (one on its way belongs to the last window: dropped when it comes)
    g_there_asking = false;   // (the same)
    for (const Item& it : g_items) {
        g_upper_paths.push_back(key_of(it.path));
        g_ours.insert(g_upper_paths.back());
    }
    // The items' folders listed on a worker, once each: what "already there"
    // is checked against. Meanwhile the preview shows the new names, nothing
    // as taken, and Rename waits (exists(), apply()).
    {
        auto dirs = std::make_shared<std::vector<std::pair<fx::PathStr, fx::PathStr>>>();     // upper key, path
        std::unordered_set<fx::PathStr> seen;
        for (const Item& it : g_items) {
            if (it.dir.empty())
                continue;
            fx::PathStr key = key_of(it.dir);
            if (seen.insert(key).second)
                dirs->push_back({ std::move(key), it.dir });
        }
        g_checking = !dirs->empty();
        ui::Batch::set_checking(g_checking);
        ui::Batch::set_checkingAt(std::string());
        g_check_timer.cancel();
        if (g_checking) {
            const uint64_t gen = g_gen;
            auto           at  = std::make_shared<CheckingAt>();
            const auto     since = std::make_shared<std::chrono::steady_clock::time_point>();
            work::run("batch: cased_name", [dirs, gen, at, since] {
                auto got = std::make_shared<std::vector<Folder>>(dirs->size());
                for (size_t i = 0; i < dirs->size(); ++i) {
                    Folder& f = (*got)[i];
                    f.path    = (*dirs)[i].second;
                    {
                        std::lock_guard<std::mutex> lock(at->m);
                        at->path = f.path;
                        *since   = std::chrono::steady_clock::now();
                    }
                    f.listed = list_names(f.path, f.names, f.shorts);
                }
                dil::post([dirs, got, gen] {
                    if (gen != g_gen)
                        return;   // the last window's
                    for (size_t i = 0; i < dirs->size(); ++i)
                        g_folders[(*dirs)[i].first] = std::move((*got)[i]);
                    g_checking = false;
                    g_check_timer.cancel();
                    ui::Batch::set_checking(false);
                    ui::Batch::set_checkingAt(std::string());
                    if (!g_items.empty())
                        set_again();
                });
            });
            // A folder that keeps it waiting is named (a dead share's timeout, or none).
            g_check_timer = dil::every(500, [gen, at, since] {
                if (gen != g_gen || !g_checking) {
                    g_check_timer.cancel();
                    return;
                }
                fx::PathStr  path;
                bool         slow = false;
                {
                    std::lock_guard<std::mutex> lock(at->m);
                    path = at->path;
                    slow = !path.empty() &&
                           std::chrono::steady_clock::now() - *since >= std::chrono::milliseconds(kSlowCheckMs);
                }
                const std::string text = slow ? narrow(path) : std::string();
                if (ui::Batch::checkingAt() != text)
                    ui::Batch::set_checkingAt(text);
            });
        }
    }
    set("[N]", "[E]", 1, 1, 1, "", "", false, 0);
    ui::Batch::set_count((int)g_items.size());
    ui::Batch::set_openSerial(ui::Batch::openSerial() + 1);
}

dil::Model<ui::BatchRow>* rows() { return &g_rows; }

void set(const std::string& pattern, const std::string& ext_pattern, int start, int step, int digits,
         const std::string& find, const std::string& replace, bool regex, int case_mode)
{
    g_asked.pattern   = pattern;
    g_asked.ext       = ext_pattern;
    g_asked.start     = start;
    g_asked.step      = step;
    g_asked.digits    = digits;
    g_asked.find      = find;
    g_asked.replace   = replace;
    g_asked.regex     = regex;
    g_asked.case_mode = case_mode;
    const fx::PathStr pat = widen(pattern), extp = widen(ext_pattern), f = widen(find), r = widen(replace);
    std::string error;
    dil::Regex  re;
    const bool  use_re = regex && !find.empty();
    if (use_re) {
        re = dil::regex_runtime(find, "g");
        if (!re.valid)
            error = "The expression is not valid: " + re.error;
    }
    g_new.clear();
    g_new.reserve(g_items.size());
    std::vector<ui::BatchRow> rows;
    std::vector<fx::PathStr> keys;     // each new path, upper case, to find duplicates
    std::vector<fx::PathStr> names;    // each new name
    rows.reserve(g_items.size());
    keys.reserve(g_items.size());
    names.reserve(g_items.size());
    long long  n     = start;
    const bool dates = has_date(pat) || has_date(extp);
    for (const Item& it : g_items) {
        os::DateTime st;
        if (dates)
            os::utc_to_local(it.modified, st);
        fx::PathStr name = fill(pat, it, n, digits, st);
        fx::PathStr ext  = it.folder ? fx::PathStr() : fill(extp, it, n, digits, st);
        fx::PathStr full = ext.empty() ? name : name + FX_T(".") + ext;
        full              = cased_name(replaced(full, f, r, use_re ? &re : nullptr, replace), case_mode, it.folder);
        n += step;
        g_new.push_back(it.dir + FX_SEP + full);
        keys.push_back(key_of(g_new.back()));
        const fx::PathStr was = leaf(it.path);
        ui::BatchRow row;
        row.from    = narrow(was);
        row.to      = narrow(full);
        row.changed = full != was;
        rows.push_back(row);
        names.push_back(std::move(full));
    }
    // Clashes: an empty or unusable name, two of them alike, or an item already
    // there that is not one of those being renamed.
    // (By name through hash tables: with thousands of items, every keystroke
    // in the window comes here.)
    int clashes = 0, changes = 0;
    std::unordered_map<fx::PathStr, size_t> first;    // a new path -> the first item that gets it
    first.reserve(rows.size());
    auto control = [](const fx::PathStr& s) {
        for (fx::Char ch : s)
            if ((unsigned)ch < 32)   // (as a number: a byte of a letter past ASCII is none)
                return true;   // a tab or a line break (pasted, or from an expression): never in a name
        return false;
    };
    for (size_t i = 0; i < rows.size(); ++i) {
        const fx::PathStr& name = names[i];
        std::string why;
        // (Where paths are one tree a name is refused only its separator, a
        // control character and the two names of dots: Windows' own rules --
        // no colon, no question mark, no "con" -- were asked of every system.)
        const bool unusable = name.empty() ? true : fx::kDrivePaths
                                  ? name.find_first_of(FX_T("\\/:*?\"<>|")) != fx::PathStr::npos || name.back() == FX_T('.') ||
                                        name.back() == FX_T(' ')
                                  : name.find(fx::kSep) != fx::PathStr::npos || name == FX_T(".") || name == FX_T("..");
        if (name.empty() || unusable || control(name))
            why = os::worded("not a name {system} takes");
        else if (name.size() > 255)
            why = fx::kDrivePaths ? "longer than the 255 characters a name can have" : "longer than the 255 bytes a name can have";
        else if (fx::kDrivePaths && device_name(name))
            why = "a name Windows keeps for a device";
        const auto before = first.emplace(keys[i], i);
        if (why.empty() && !before.second) {
            const size_t other = before.first->second;
            why = "the same as \"" + rows[other].from + "\" gets";
            // ...and the first of them says so too (it looked as if it would go).
            if (rows[other].clash.empty()) {
                rows[other].clash = "the same as \"" + rows[i].from + "\" gets";
                ++clashes;
            }
        }
        // (Another item's 8.3 name is refused too -- even one being renamed:
        // its new name may well get the same short name again -- and said
        // so: "already there" named nothing the window shows.)
        fx::PathStr short_owner;
        if (why.empty() && rows[i].changed && g_upper_paths[i] != keys[i] && !g_ours.count(keys[i]) &&
            exists(keys[i], g_new[i], &short_owner))
            why = short_owner.empty() ? std::string("already there")   // and not one of those being renamed too
                                      : "the short (8.3) name of \"" + narrow(short_owner) + "\"";
        if (!why.empty() && rows[i].clash.empty())
            ++clashes;
        if (!why.empty())
            rows[i].clash = why;
        changes += rows[i].changed ? 1 : 0;
    }
    // The first that cannot go, said under the preview (with thousands of
    // items it may be far down), and every such row for "Next problem".
    g_clash_rows.clear();
    std::string first_clash;
    for (size_t i = 0; i < rows.size(); ++i)
        if (!rows[i].clash.empty()) {
            if (g_clash_rows.empty())
                first_clash = "\"" + rows[i].from + "\": " + rows[i].clash;
            g_clash_rows.push_back((int)i);
        }
    g_rows.assign(std::move(rows));
    ui::Batch::set_error(error);
    ui::Batch::set_clashes(clashes);
    ui::Batch::set_changes(changes);
    ui::Batch::set_firstClash(first_clash);
}

namespace {
void set_again()
{
    set(g_asked.pattern, g_asked.ext, g_asked.start, g_asked.step, g_asked.digits, g_asked.find, g_asked.replace,
        g_asked.regex, g_asked.case_mode);
}
} // namespace

void recheck()
{
    if (g_items.empty())
        return;
    // The folders listed, read again on a thread of their own (an item made
    // or deleted in another window since): a share answers slowly, and this
    // is the frame thread. Not again before four times what the last read took.
    const auto start = std::chrono::steady_clock::now();
    if (!g_relisting && start >= g_relist_after) {
        auto dirs = std::make_shared<std::vector<fx::PathStr>>();
        for (const auto& f : g_folders)
            if (f.second.listed)
                dirs->push_back(f.second.path);
        if (!dirs->empty()) {
            g_relisting        = true;
            const uint64_t gen = g_gen;
            work::run("batch: recheck", [dirs, gen, start] {
                auto got = std::make_shared<std::vector<Folder>>(dirs->size());
                for (size_t i = 0; i < dirs->size(); ++i)
                    (*got)[i].listed = list_names((*dirs)[i], (*got)[i].names, (*got)[i].shorts);
                const auto took = std::chrono::steady_clock::now() - start;
                dil::post([dirs, got, gen, took] {
                    if (gen != g_gen)
                        return;   // the last window's
                    g_relisting    = false;
                    g_relist_after = std::chrono::steady_clock::now() + 4 * took;
                    bool changed   = false;
                    for (size_t i = 0; i < dirs->size(); ++i) {
                        if (!(*got)[i].listed)
                            continue;   // not listed this time: what it had stays
                        const auto f = g_folders.find(key_of((*dirs)[i]));
                        if (f == g_folders.end() || f->second.names == (*got)[i].names)
                            continue;
                        f->second.names.swap((*got)[i].names);
                        f->second.shorts.swap((*got)[i].shorts);
                        changed = true;
                    }
                    if (changed && !g_items.empty())
                        set_again();
                });
            });
        }
    }
    if (g_there.empty() || g_there_asking)
        return;
    // The fallback's (a folder that could not be listed): the names the
    // preview has now, a few at a time, on a worker -- one there then and
    // gone now lets the rename go, one made since stops it. (Only those found
    // there were asked again, and on the frame thread: a name kept as free
    // stayed free whatever was made under it -- the rename then failed on it --
    // and 32 asks of a slow share stood the window still every two seconds.)
    struct Ask
    {
        fx::PathStr  key, path;   // upper case (g_there's), and as the preview has it (asked so)
        bool         there = false;
    };
    std::vector<Ask> now;
    for (const fx::PathStr& path : g_new) {
        fx::PathStr key = key_of(path);
        if (g_there.count(key))
            now.push_back(Ask{ std::move(key), path, false });
    }
    if (now.empty())
        return;
    auto         asked = std::make_shared<std::vector<Ask>>();
    const size_t n     = std::min<size_t>(now.size(), 32);
    for (size_t k = 0; k < n; ++k)
        asked->push_back(std::move(now[(g_recheck_at + k) % now.size()]));
    g_recheck_at += n;
    g_there_asking     = true;
    const uint64_t gen = g_gen;
    work::run("batch: recheck", [asked, gen] {
        for (Ask& a : *asked)
            a.there = os::attrs(long_path(a.path)) != os::kAttrNone;
        dil::post([asked, gen] {
            if (gen != g_gen)
                return;   // the last window's (open() let the flag go)
            g_there_asking = false;
            bool changed   = false;
            for (const Ask& a : *asked) {
                const auto it = g_there.find(a.key);
                if (it != g_there.end() && it->second != a.there) {
                    it->second = a.there;
                    changed    = true;
                }
            }
            if (changed && !g_items.empty())
                set_again();
        });
    });
}

int next_clash(int after)
{
    if (g_clash_rows.empty())
        return -1;
    const auto it = std::upper_bound(g_clash_rows.begin(), g_clash_rows.end(), after);
    return it == g_clash_rows.end() ? g_clash_rows.front() : *it;
}

bool apply()
{
    // A broken expression is not left out: the names would be made without it.
    // (Nor while the folders are still being listed: what is taken is not known yet.)
    if (g_checking || ui::Batch::clashes() > 0 || ui::Batch::changes() == 0 || !ui::Batch::error().empty() ||
        g_new.size() != g_items.size())
        return false;
    std::vector<std::pair<fx::PathStr, fx::PathStr>> pairs;
    for (size_t i = 0; i < g_items.size(); ++i)
        if (g_items[i].path != g_new[i])
            pairs.push_back({ g_items[i].path, g_new[i] });
    const int pane = g_pane;
    const size_t asked = pairs.size();
    std::vector<fx::PathStr> sources;
    sources.reserve(pairs.size());
    for (const auto& pr : pairs)
        sources.push_back(pr.first);
    ops::rename_many(pairs, [pane, asked, sources](const std::vector<std::pair<fx::PathStr, fx::PathStr>>& done, bool all) {
        journal::Step s;
        s.what = journal::What::Rename;
        for (const auto& r : done)
            s.pairs.push_back({ r.first, r.second, {} });
        journal::add(std::move(s));
        auto items = [](size_t n) { return std::to_string(n) + (n == 1 ? " item" : " items"); };
        std::string text;
        if (all)
            text = "Renamed " + items(done.size());
        else {
            // Which one did not go: the first of them, by name.
            std::unordered_set<fx::PathStr> went;
            for (const auto& r : done)
                went.insert(key_of(r.first));
            fx::PathStr stuck;
            for (const fx::PathStr& p : sources)
                if (!went.count(key_of(p))) {
                    stuck = leaf(p);
                    break;
                }
            const size_t failed = asked > done.size() ? asked - done.size() : 0;
            text = done.empty() ? "Nothing was renamed" : "Renamed " + items(done.size());
            text += "; " + (failed == 1 ? std::string("\"") + narrow(stuck) + "\" could not be renamed"
                                        : items(failed) + " could not be renamed (\"" + narrow(stuck) + "\" among them)");
        }
        bridge::note(pane, text, all ? 4000 : 8000);
        bridge::after_change();
        // A window inside a renamed folder goes with it. (One call: every
        // path is looked up once against the old paths -- windows, history,
        // pins, Recent, views -- so the pairs' order does not matter.)
        bridge::items_renamed(std::vector<std::pair<fx::PathStr, fx::PathStr>>(done.rbegin(), done.rend()));
    });
    return true;
}

} // namespace batch
} // namespace fx
