// Batch rename -- see batch.h.

#include "src/batch.h"

#include "src/bridge.h"
#include "src/journal.h"
#include "src/listing.h"
#include "src/ops.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_regex.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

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
    std::wstring path, dir, stem, ext;   // ext without its dot
    FILETIME     modified{};
    bool         folder = false;
};

int                       g_pane = 0;
std::vector<Item>         g_items;
std::vector<std::wstring> g_new;     // each item's new full path
dil::VecModel<ui::BatchRow> g_rows;
// Each item's path in upper case, and those as a set.
std::vector<std::wstring>             g_upper_paths;
std::unordered_set<std::wstring>      g_ours;

// What is "already there", by a listing of each folder the items are in, read
// once (a name was asked of the disk for each new name, on the frame thread:
// every change to the pattern makes every new name new, so 5,000 items on a
// share were 5,000 round trips a pause in typing). recheck() reads them again
// off the frame thread. A folder that cannot be listed falls back to asking
// a name at a time (g_there).
struct Folder
{
    std::wstring                     path;    // as the items have it
    bool                             listed = false;
    std::unordered_set<std::wstring> names;   // upper case, long and short names
    // Each 8.3 name that is not also a long name (upper case) -> the item's
    // long name: a new name taken by one is said as such ("already there"
    // named no item the window shows).
    std::unordered_map<std::wstring, std::wstring> shorts;
};
std::unordered_map<std::wstring, Folder> g_folders;   // upper-case folder path -> its listing
std::unordered_map<std::wstring, bool>   g_there;     // the fallback: upper path -> there when asked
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
    std::wstring path;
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

std::wstring upper(std::wstring s)
{
    if (!s.empty())
        ::CharUpperBuffW(&s[0], (DWORD)s.size());
    return s;
}

std::wstring lower(std::wstring s)
{
    if (!s.empty())
        ::CharLowerBuffW(&s[0], (DWORD)s.size());
    return s;
}

std::wstring leaf(const std::wstring& p)
{
    const size_t cut = p.find_last_of(L'\\');
    return cut == std::wstring::npos ? p : p.substr(cut + 1);
}

// `dir`'s names, upper case (long and 8.3), and whose each 8.3 name is.
// False: it could not be listed.
bool list_names(const std::wstring& dir, std::unordered_set<std::wstring>& out,
                std::unordered_map<std::wstring, std::wstring>& shorts)
{
    out.clear();
    shorts.clear();
    WIN32_FIND_DATAW f;
    std::wstring     pattern = dir;
    if (pattern.empty() || pattern.back() != L'\\')
        pattern += L'\\';
    pattern += L'*';
    const HANDLE h = ::FindFirstFileExW(long_path(pattern).c_str(), FindExInfoStandard, &f, FindExSearchNameMatch, nullptr,
                                        FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE)
        return ::GetLastError() == ERROR_FILE_NOT_FOUND;   // (nothing in it)
    do {
        out.insert(upper(f.cFileName));
        if (f.cAlternateFileName[0]) {
            std::wstring alt = upper(f.cAlternateFileName);
            out.insert(alt);
            shorts.emplace(std::move(alt), f.cFileName);
        }
    } while (::FindNextFileW(h, &f));
    // (Stopped before its end -- a share gone for a moment: not listed, and
    // its names asked one by one. Taken whole, a name it had not given was
    // "free" in the preview.)
    const bool whole = ::GetLastError() == ERROR_NO_MORE_FILES;
    ::FindClose(h);
    return whole;
}

// Whether `path` (`key`: it upper case) is taken. `short_owner`: when it is
// an item's 8.3 name, that item's long name (else left empty).
bool exists(const std::wstring& key, const std::wstring& path, std::wstring* short_owner = nullptr)
{
    // (Upper case keeps the length: the folder ends at the same place in both.)
    const size_t cut = key.find_last_of(L'\\');
    if (cut != std::wstring::npos && cut < path.size()) {
        const std::wstring folder = key.substr(0, cut);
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
            const std::wstring name = key.substr(cut + 1);
            if (!f->second.names.count(name))
                return false;
            if (short_owner) {
                const auto s = f->second.shorts.find(name);
                if (s != f->second.shorts.end() && upper(s->second) != name)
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
    const bool there = ::GetFileAttributesW(long_path(path).c_str()) != INVALID_FILE_ATTRIBUTES;
    g_there.emplace(key, there);
    return there;
}

std::wstring two(int n, int width)
{
    wchar_t buf[16];
    swprintf(buf, 16, L"%0*d", width, n);
    return buf;
}

// Whether a pattern has a date token ([YMD], [hms]): only then is an item's
// local time worked out (utc_to_local: a lock and the zone's rules), for
// each item at each letter typed -- twice, the name's and the extension's.
bool has_date(const std::wstring& pattern)
{
    return pattern.find(L"[YMD]") != std::wstring::npos || pattern.find(L"[hms]") != std::wstring::npos;
}

// The pattern with its tokens filled in for item `i` (counter value `n`).
// `st`: the item's local time, as it was on that date (summer or winter
// time), as the list shows it -- read only when the pattern has a date token.
std::wstring fill(const std::wstring& pattern, const Item& it, long long n, int digits, const SYSTEMTIME& st)
{
    std::wstring out;
    for (size_t i = 0; i < pattern.size();) {
        if (pattern[i] == L'[') {
            const size_t end = pattern.find(L']', i);
            if (end != std::wstring::npos) {
                const std::wstring t = pattern.substr(i + 1, end - i - 1);
                bool               ok = true;
                if (t == L"N")
                    out += it.stem;
                else if (t == L"E")
                    out += it.ext;
                else if (t == L"C") {
                    wchar_t buf[32];
                    swprintf(buf, 32, L"%0*lld", digits < 1 ? 1 : digits, n);
                    out += buf;
                } else if (t == L"YMD")
                    out += two(st.wYear, 4) + two(st.wMonth, 2) + two(st.wDay, 2);
                else if (t == L"hms")
                    out += two(st.wHour, 2) + two(st.wMinute, 2) + two(st.wSecond, 2);
                else if (t == L"P")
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

std::wstring cased(const std::wstring& s, int mode)
{
    if (mode == 1)
        return lower(s);
    if (mode == 2)
        return upper(s);
    if (mode == 3 || mode == 4) {
        // Each Word: the first letter of every word up; First letter: of the first word only.
        std::wstring out   = lower(s);
        bool         start = true;
        for (wchar_t& ch : out) {
            // An apostrophe is inside a word ("don't", not "Don'T").
            if (ch == L'\'' || ch == 0x2019)
                continue;
            if (!::IsCharAlphaNumericW(ch)) {
                start = true;
                continue;
            }
            if (start) {
                wchar_t one[2] = { ch, 0 };
                ::CharUpperW(one);
                ch = one[0];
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
std::wstring cased_name(const std::wstring& full, int mode, bool folder)
{
    if (mode != 3 && mode != 4)
        return cased(full, mode);
    const size_t dot = folder ? std::wstring::npos : full.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0)
        return cased(full, mode);
    return cased(full.substr(0, dot), mode) + lower(full.substr(dot));
}

// (Names Windows keeps for devices: fx::device_name, src/listing.h -- one
// test with zip extract and a plain rename.)

// `re`: the expression, made once for all the items (it was made again for
// each of them, at every letter typed); null for plain text.
std::wstring replaced(const std::wstring& s, const std::wstring& find, const std::wstring& with, const dil::Regex* re,
                      const std::string& with8)
{
    if (find.empty())
        return s;
    if (re) {
        if (!re->valid)
            return s;
        return widen(dil::regex_replace(narrow(s), *re, with8, true));
    }
    std::wstring out;
    for (size_t at = 0;;) {
        const size_t hit = s.find(find, at);
        if (hit == std::wstring::npos) {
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

void open(int pane, const std::vector<std::wstring>& paths, const std::vector<int64_t>& modified,
          const std::vector<bool>& folders)
{
    g_pane = pane;
    g_items.clear();
    g_items.reserve(paths.size());
    for (size_t i = 0; i < paths.size(); ++i) {
        const std::wstring& p = paths[i];
        Item it;
        it.path = p;
        const size_t cut = p.find_last_of(L'\\');
        it.dir  = cut == std::wstring::npos ? std::wstring() : p.substr(0, cut);
        const std::wstring name = leaf(p);
        // As the list has them: the disk was asked about every item here, on
        // the frame thread (a hundred thousand selected, or a share, and the
        // window stood still).
        if (i < modified.size() && i < folders.size()) {
            it.modified.dwLowDateTime  = (DWORD)(uint64_t)modified[i];
            it.modified.dwHighDateTime = (DWORD)((uint64_t)modified[i] >> 32);
            it.folder                  = folders[i];
        } else {
            WIN32_FILE_ATTRIBUTE_DATA a{};
            if (::GetFileAttributesExW(long_path(p).c_str(), GetFileExInfoStandard, &a)) {
                it.modified = a.ftLastWriteTime;
                it.folder   = (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            }
        }
        const size_t dot = it.folder ? std::wstring::npos : name.find_last_of(L'.');
        it.stem = dot == std::wstring::npos || dot == 0 ? name : name.substr(0, dot);
        it.ext  = dot == std::wstring::npos || dot == 0 ? std::wstring() : name.substr(dot + 1);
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
        g_upper_paths.push_back(upper(it.path));
        g_ours.insert(g_upper_paths.back());
    }
    // The items' folders listed on a worker, once each: what "already there"
    // is checked against. Meanwhile the preview shows the new names, nothing
    // as taken, and Rename waits (exists(), apply()).
    {
        auto dirs = std::make_shared<std::vector<std::pair<std::wstring, std::wstring>>>();   // upper key, path
        std::unordered_set<std::wstring> seen;
        for (const Item& it : g_items) {
            if (it.dir.empty())
                continue;
            std::wstring key = upper(it.dir);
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
            std::thread([dirs, gen, at, since] {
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
            }).detach();
            // A folder that keeps it waiting is named (a dead share's timeout, or none).
            g_check_timer = dil::every(500, [gen, at, since] {
                if (gen != g_gen || !g_checking) {
                    g_check_timer.cancel();
                    return;
                }
                std::wstring path;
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
    const std::wstring pat = widen(pattern), extp = widen(ext_pattern), f = widen(find), r = widen(replace);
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
    std::vector<std::wstring> keys;    // each new path, upper case, to find duplicates
    std::vector<std::wstring> names;   // each new name
    rows.reserve(g_items.size());
    keys.reserve(g_items.size());
    names.reserve(g_items.size());
    long long  n     = start;
    const bool dates = has_date(pat) || has_date(extp);
    for (const Item& it : g_items) {
        SYSTEMTIME st{};
        if (dates)
            utc_to_local(it.modified, st);
        std::wstring name = fill(pat, it, n, digits, st);
        std::wstring ext  = it.folder ? std::wstring() : fill(extp, it, n, digits, st);
        std::wstring full = ext.empty() ? name : name + L"." + ext;
        full              = cased_name(replaced(full, f, r, use_re ? &re : nullptr, replace), case_mode, it.folder);
        n += step;
        g_new.push_back(it.dir + L"\\" + full);
        keys.push_back(upper(g_new.back()));
        const std::wstring was = leaf(it.path);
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
    std::unordered_map<std::wstring, size_t> first;   // a new path -> the first item that gets it
    first.reserve(rows.size());
    auto control = [](const std::wstring& s) {
        for (wchar_t ch : s)
            if (ch < 32)
                return true;   // a tab or a line break (pasted, or from an expression): never in a name
        return false;
    };
    for (size_t i = 0; i < rows.size(); ++i) {
        const std::wstring& name = names[i];
        std::string why;
        if (name.empty() || name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos || name.back() == L'.' ||
            name.back() == L' ' || control(name))
            why = "not a name Windows takes";
        else if (name.size() > 255)
            why = "longer than the 255 characters a name can have";
        else if (device_name(name))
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
        std::wstring short_owner;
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
        auto dirs = std::make_shared<std::vector<std::wstring>>();
        for (const auto& f : g_folders)
            if (f.second.listed)
                dirs->push_back(f.second.path);
        if (!dirs->empty()) {
            g_relisting        = true;
            const uint64_t gen = g_gen;
            std::thread([dirs, gen, start] {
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
                        const auto f = g_folders.find(upper((*dirs)[i]));
                        if (f == g_folders.end() || f->second.names == (*got)[i].names)
                            continue;
                        f->second.names.swap((*got)[i].names);
                        f->second.shorts.swap((*got)[i].shorts);
                        changed = true;
                    }
                    if (changed && !g_items.empty())
                        set_again();
                });
            }).detach();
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
        std::wstring key, path;   // upper case (g_there's), and as the preview has it (asked so)
        bool         there = false;
    };
    std::vector<Ask> now;
    for (const std::wstring& path : g_new) {
        std::wstring key = upper(path);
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
    std::thread([asked, gen] {
        for (Ask& a : *asked)
            a.there = ::GetFileAttributesW(long_path(a.path).c_str()) != INVALID_FILE_ATTRIBUTES;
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
    }).detach();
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
    std::vector<std::pair<std::wstring, std::wstring>> pairs;
    for (size_t i = 0; i < g_items.size(); ++i)
        if (g_items[i].path != g_new[i])
            pairs.push_back({ g_items[i].path, g_new[i] });
    const int pane = g_pane;
    const size_t asked = pairs.size();
    std::vector<std::wstring> sources;
    sources.reserve(pairs.size());
    for (const auto& pr : pairs)
        sources.push_back(pr.first);
    ops::rename_many(pairs, [pane, asked, sources](const std::vector<std::pair<std::wstring, std::wstring>>& done, bool all) {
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
            std::unordered_set<std::wstring> went;
            for (const auto& r : done)
                went.insert(upper(r.first));
            std::wstring stuck;
            for (const std::wstring& p : sources)
                if (!went.count(upper(p))) {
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
        bridge::items_renamed(std::vector<std::pair<std::wstring, std::wstring>>(done.rbegin(), done.rend()));
    });
    return true;
}

} // namespace batch
} // namespace fx
