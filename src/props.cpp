// The properties editor -- see props.h.

#include "src/props.h"

#include "src/bridge.h"
#include "src/jobs.h"
#include "src/listing.h"

#include "globals.dil.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "dil/runtime/dil_after.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <thread>

namespace fx {
namespace props {

namespace {

int                       g_pane = 0;
std::vector<std::wstring> g_paths;

const uint32_t kPinned   = 0x00080000;   // FILE_ATTRIBUTE_PINNED
const uint32_t kUnpinned = 0x00100000;   // FILE_ATTRIBUTE_UNPINNED
const uint32_t kCloud    = kPinned | kUnpinned | 0x00040000 /* RECALL_ON_OPEN */ | 0x00400000 /* RECALL_ON_DATA_ACCESS */ |
                        FILE_ATTRIBUTE_OFFLINE;

std::string text_of(const FILETIME& utc)
{
    // Local time as it was on that date (summer or winter time): what parse()
    // turns back, and what the list shows.
    SYSTEMTIME st;
    if (!utc_to_local(utc, st))
        return std::string();
    char buf[32];
    snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

// "2026-11-16 14:02[:05]" into its six numbers (seconds 0 when not given),
// with nothing but spaces after it. False otherwise: "14:02 abc" and
// "14:02:05x" were taken, the field not red, and Apply set what it had read.
bool parts_of(const std::string& text, int v[6])
{
    for (int i = 0; i < 6; ++i)
        v[i] = 0;
    int end = -1;
    if (sscanf(text.c_str(), "%d-%d-%d %d:%d%n", &v[0], &v[1], &v[2], &v[3], &v[4], &end) < 5 || end < 0)
        return false;
    size_t at = (size_t)end;
    if (at < text.size() && text[at] == ':') {
        int more = -1;
        if (sscanf(text.c_str() + at, ":%d%n", &v[5], &more) < 1 || more < 0)
            return false;
        at += (size_t)more;
    }
    for (; at < text.size(); ++at)
        if (text[at] != ' ' && text[at] != '\t')
            return false;
    return true;
}

// "2026-11-16 14:02[:05]" in local time -> UTC.
bool parse(const std::string& text, FILETIME& out)
{
    int v[6];
    if (!parts_of(text, v))
        return false;
    const int y = v[0], mo = v[1], d = v[2], h = v[3], mi = v[4], s = v[5];
    if (y < 1601 || y > 30827 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 ||
        s > 59)
        return false;
    SYSTEMTIME local{};
    local.wYear   = (WORD)y;
    local.wMonth  = (WORD)mo;
    local.wDay    = (WORD)d;
    local.wHour   = (WORD)h;
    local.wMinute = (WORD)mi;
    local.wSecond = (WORD)s;
    return local_to_utc(local, out);   // false for a day the month does not have
}

uint64_t u64(const FILETIME& f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }

// 0 every item off, 1 every item on, 2 they differ.
int state_of(const std::vector<DWORD>& attrs, DWORD bit)
{
    int on = 0;
    for (DWORD a : attrs)
        on += (a & bit) ? 1 : 0;
    return on == 0 ? 0 : on == (int)attrs.size() ? 1 : 2;
}

} // namespace

namespace {

// What the items have, read on a worker and shown on the frame thread.
struct Read
{
    std::vector<std::wstring> paths;
    std::vector<DWORD>        attrs;
    std::vector<FILETIME>     c, m, a;
    bool                      folder = false;
    DWORD                     flags  = 0;   // what the drive can do
};

// Which open() is the last asked: an older one's answer is dropped.
uint32_t g_asked = 0;

void show(int pane, const Read& r)
{
    g_pane  = pane;
    g_paths = r.paths;
    if (g_paths.empty())
        return;
    // A date shows when every item has the same one (to the second); "" when they differ.
    auto date = [](const std::vector<FILETIME>& v) {
        const uint64_t first = u64(v[0]) / 10000000ull;
        for (const FILETIME& f : v)
            if (u64(f) / 10000000ull != first)
                return std::string();
        return text_of(v[0]);
    };
    const std::wstring& p0   = g_paths[0];
    const size_t        cut  = p0.find_last_of(L'\\');
    // A drive's root ("C:\") has nothing after its '\': it is its own name, in
    // no folder (the title was empty, and "C:" stood as where it is).
    const bool root = cut != std::wstring::npos && cut + 1 >= p0.size();
    ui::Props::set_title(g_paths.size() == 1 ? narrow(cut == std::wstring::npos || root ? p0 : p0.substr(cut + 1))
                                             : std::to_string(g_paths.size()) + " items");
    ui::Props::set_where(narrow(cut == std::wstring::npos || root ? std::wstring() : p0.substr(0, cut)));
    ui::Props::set_count((int)g_paths.size());
    ui::Props::set_created(date(r.c));
    ui::Props::set_modified(date(r.m));
    ui::Props::set_accessed(date(r.a));
    ui::Props::set_readOnly(state_of(r.attrs, FILE_ATTRIBUTE_READONLY));
    ui::Props::set_hidden(state_of(r.attrs, FILE_ATTRIBUTE_HIDDEN));
    ui::Props::set_system(state_of(r.attrs, FILE_ATTRIBUTE_SYSTEM));
    ui::Props::set_archive(state_of(r.attrs, FILE_ATTRIBUTE_ARCHIVE));
    ui::Props::set_notIndexed(state_of(r.attrs, FILE_ATTRIBUTE_NOT_CONTENT_INDEXED));
    ui::Props::set_compressed(state_of(r.attrs, FILE_ATTRIBUTE_COMPRESSED));
    ui::Props::set_encrypted(state_of(r.attrs, FILE_ATTRIBUTE_ENCRYPTED));
    ui::Props::set_anyFolder(r.folder);
    ui::Props::set_canCompress((r.flags & FILE_FILE_COMPRESSION) != 0);
    ui::Props::set_canEncrypt((r.flags & FILE_SUPPORTS_ENCRYPTION) != 0);
    // Cloud files (OneDrive and the like): kept on this device or not.
    bool cloud = false;
    for (DWORD x : r.attrs)
        cloud = cloud || (x & kCloud);
    ui::Props::set_cloud(cloud);
    ui::Props::set_pinned(state_of(r.attrs, kPinned));
    ui::Props::set_openSerial(ui::Props::openSerial() + 1);
}

} // namespace

void open(int pane, const std::vector<std::wstring>& paths)
{
    if (paths.empty())
        return;
    // Every item's dates and attributes are asked of the disk (the list has
    // no access date, nor every attribute): on a worker -- thousands of items,
    // or a share, held the window meanwhile. The editor opens when they are in.
    const uint32_t asked = ++g_asked;
    if (paths.size() > 200)
        bridge::note(pane, "Reading the properties of " + std::to_string(paths.size()) + " items...", 4000);
    std::thread([pane, paths, asked] {
        auto r = std::make_shared<Read>();
        for (const std::wstring& p : paths) {
            WIN32_FILE_ATTRIBUTE_DATA d{};
            if (!::GetFileAttributesExW(long_path(p).c_str(), GetFileExInfoStandard, &d))
                continue;
            r->paths.push_back(p);
            r->attrs.push_back(d.dwFileAttributes);
            r->c.push_back(d.ftCreationTime);
            r->m.push_back(d.ftLastWriteTime);
            r->a.push_back(d.ftLastAccessTime);
            r->folder = r->folder || (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
        }
        if (!r->paths.empty()) {
            // Through the long form, into the longest buffer: an item past
            // MAX_PATH gave no volume, no flags, and Compressed and Encrypted
            // were hidden for it.
            std::vector<wchar_t> root(32768, L'\0');
            if (::GetVolumePathNameW(long_path(r->paths[0]).c_str(), root.data(), (DWORD)root.size()))
                ::GetVolumeInformationW(root.data(), nullptr, 0, nullptr, nullptr, &r->flags, nullptr, 0);
        }
        const size_t wanted = paths.size();
        dil::post([pane, asked, r, wanted] {
            if (asked != g_asked)
                return;
            // None could be read: said, not nothing (no window opened, no word).
            // Some: the editor opens on the rest, and says how many were left out.
            const size_t lost = wanted - r->paths.size();
            if (r->paths.empty())
                bridge::note(pane, wanted == 1 ? std::string("Its properties could not be read (gone, or no access)")
                                               : "None of the " + std::to_string(wanted) +
                                                     " items' properties could be read (gone, or no access)",
                             6000);
            else if (lost > 0)
                bridge::note(pane, std::to_string(lost) + (lost == 1 ? " item" : " items") +
                                       " could not be read and are left out of the editor",
                             6000);
            show(pane, *r);
        });
    }).detach();
}

std::string now_text()
{
    FILETIME f;
    ::GetSystemTimeAsFileTime(&f);
    return text_of(f);
}

bool valid_date(const std::string& text)
{
    FILETIME f;
    return parse(text, f);
}

int date_part(const std::string& text, int i)
{
    int v[6] = {};
    if (!parts_of(text, v) || v[0] < 1601) {
        SYSTEMTIME st;
        ::GetLocalTime(&st);
        const int now[6] = { st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond };
        return i >= 0 && i < 6 ? now[i] : 0;
    }
    return i >= 0 && i < 6 ? v[i] : 0;
}

std::string date_text(int year, int month, int day, int hour, int minute, int second)
{
    char buf[32];
    snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d:%02d", year, month, day, hour, minute, second);
    return buf;
}

void apply(bool set_created, const std::string& created, bool set_modified, const std::string& modified, bool set_accessed,
           const std::string& accessed, int read_only, int hidden, int system, int archive, int not_indexed, int compressed,
           int encrypted, int pinned, bool recursive, int created_from, int modified_from, int accessed_from)
{
    if (g_paths.empty())
        return;
    jobs::PropsChange ch;
    FILETIME          f;
    // Each item's own other date (copied per item), or the date typed.
    auto valid_from = [](int from) { return from >= 0 && from <= 2 ? from : -1; };
    if (set_created && valid_from(created_from) >= 0) {
        ch.set_created  = true;
        ch.created_from = created_from;
    } else if (set_created && parse(created, f)) {
        ch.set_created = true;
        ch.created     = u64(f);
    }
    if (set_modified && valid_from(modified_from) >= 0) {
        ch.set_modified  = true;
        ch.modified_from = modified_from;
    } else if (set_modified && parse(modified, f)) {
        ch.set_modified = true;
        ch.modified     = u64(f);
    }
    if (set_accessed && valid_from(accessed_from) >= 0) {
        ch.set_accessed  = true;
        ch.accessed_from = accessed_from;
    } else if (set_accessed && parse(accessed, f)) {
        ch.set_accessed = true;
        ch.accessed     = u64(f);
    }
    auto bit = [&](int state, uint32_t b) {
        if (state == 1)
            ch.attrs_on |= b;
        else if (state == 0)
            ch.attrs_off |= b;
    };
    bit(read_only, FILE_ATTRIBUTE_READONLY);
    bit(hidden, FILE_ATTRIBUTE_HIDDEN);
    bit(system, FILE_ATTRIBUTE_SYSTEM);
    bit(archive, FILE_ATTRIBUTE_ARCHIVE);
    bit(not_indexed, FILE_ATTRIBUTE_NOT_CONTENT_INDEXED);
    ch.compress  = compressed == 2 ? -1 : compressed;
    ch.encrypt   = encrypted == 2 ? -1 : encrypted;
    ch.pin       = pinned == 2 ? -1 : (pinned == 1 ? 1 : 2);
    if (!ui::Props::cloud())
        ch.pin = -1;
    ch.recursive = recursive;
    // Nothing asked to change: no job, and no undo step that undoes nothing.
    if (!ch.set_created && !ch.set_modified && !ch.set_accessed && ch.attrs_on == 0 && ch.attrs_off == 0 &&
        ch.compress < 0 && ch.encrypt < 0 && ch.pin < 0) {
        bridge::note(g_pane, "Nothing was changed", 3000);
        return;
    }

    jobs::Request r;
    r.kind  = jobs::Kind::Props;
    r.pane  = g_pane;
    r.props = ch;
    for (const std::wstring& p : g_paths) {
        jobs::Item it;
        it.src = p;
        r.items.push_back(it);
    }
    r.done = [](bool) { bridge::after_change(); };
    jobs::submit(std::move(r));
}

} // namespace props
} // namespace fx
