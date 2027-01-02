// A zip entry's name made safe (src/zipnames.cpp): nothing of an archive is
// ever written outside the folder it is extracted into, and no name is made
// that Windows cannot keep.

#include "dil/test/dil_test.h"

#include "src/listing.h"
#include "src/zipnames.h"

#include <vector>

namespace {

using fx::PathStr;
using Parts = std::vector<PathStr>;

const bool g_tables = (fx::listing_init(), true);

Parts parts(const PathStr& name, bool back = false) { return fx::zip::safe_parts(name, back); }

} // namespace

DIL_TEST(ZipNames, parted_at_either_slash)
{
    VERIFY(parts(FX_T("a/b/c.txt")) == (Parts{ FX_T("a"), FX_T("b"), FX_T("c.txt") }));
    VERIFY(parts(FX_T("a\\b.txt")) == (Parts{ FX_T("a"), FX_T("b.txt") }));
    VERIFY(parts(FX_T("dir/")) == (Parts{ FX_T("dir") }));
    VERIFY(parts(FX_T("a//b")) == (Parts{ FX_T("a"), FX_T("b") }));
    VERIFY(parts(FX_T("")).empty());
}

DIL_TEST(ZipNames, an_entry_that_would_leave_the_folder_is_refused_whole)
{
    VERIFY(parts(FX_T("../../x")).empty());
    VERIFY(parts(FX_T("a/../b")).empty());
    VERIFY(parts(FX_T("a/b/..")).empty());
    VERIFY(parts(FX_T("..\\x")).empty());
    // Spaces round the dots are what Windows drops: still "..".
    VERIFY(parts(FX_T(" .. /x")).empty());
    VERIFY(parts(FX_T("a/.. /x")).empty());
}

DIL_TEST(ZipNames, a_root_or_a_drive_at_the_start_is_left_out)
{
    VERIFY(parts(FX_T("/etc/passwd")) == (Parts{ FX_T("etc"), FX_T("passwd") }));
    VERIFY(parts(FX_T("C:/x/y")) == (Parts{ FX_T("x"), FX_T("y") }));
    VERIFY(parts(FX_T("C:\\Windows\\x")) == (Parts{ FX_T("Windows"), FX_T("x") }));
    VERIFY(parts(FX_T("\\\\server\\share\\x")) == (Parts{ FX_T("server"), FX_T("share"), FX_T("x") }));
}

DIL_TEST(ZipNames, a_dot_alone_is_nothing_to_make)
{
    VERIFY(parts(FX_T("./a")) == (Parts{ FX_T("a") }));
    VERIFY(parts(FX_T("a/./b")) == (Parts{ FX_T("a"), FX_T("b") }));
    VERIFY(parts(FX_T(".")).empty());
    VERIFY(parts(FX_T("...")).empty());
}

DIL_TEST(ZipNames, what_windows_cannot_keep_in_a_name_is_changed)
{
    VERIFY(parts(FX_T("ab:c?.txt")) == (Parts{ FX_T("ab_c_.txt") }));
    // (One letter and a colon at the very start is a drive, left out.)
    VERIFY(parts(FX_T("a:b?.txt")) == (Parts{ FX_T("b_.txt") }));
    VERIFY(parts(FX_T("x<y>|z\"*")) == (Parts{ FX_T("x_y__z__") }));
    VERIFY(parts(FX_T("tab\there")) == (Parts{ FX_T("tab_here") }));
    // A dot or a space at a name's end goes.
    VERIFY(parts(FX_T("dir./file ")) == (Parts{ FX_T("dir"), FX_T("file") }));
    // A device's name gets a "_" in front.
    VERIFY(parts(FX_T("con.txt")) == (Parts{ FX_T("_con.txt") }));
    VERIFY(parts(FX_T("sub/NUL")) == (Parts{ FX_T("sub"), FX_T("_NUL") }));
    VERIFY(parts(FX_T("console.txt")) == (Parts{ FX_T("console.txt") }));
}
