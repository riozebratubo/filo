// See src/batchname.h. (Moved here as they were, from src/batch.cpp.)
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

fx::PathStr replaced_plain(const fx::PathStr& s, const fx::PathStr& find, const fx::PathStr& with)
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
                              ? name.find_first_of(FX_T("\\/:*?\"<>|")) != fx::PathStr::npos || name.back() == FX_T('.') ||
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
