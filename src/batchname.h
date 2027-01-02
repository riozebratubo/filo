// Batch rename's naming (src/batch.h), as plain text work: a pattern's tokens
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
struct Item
{
    fx::PathStr  path, dir, stem, ext;   // ext without its dot
    int64_t      modified = 0;   // FILETIME ticks, UTC
    bool         folder = false;
};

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
