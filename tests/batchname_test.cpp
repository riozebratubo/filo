// Batch rename's naming (src/batchname.cpp): the pattern's tokens, the
// counter, find and replace as written, the cases, and the names refused.

#include "dil/test/dil_test.h"

#include "src/batchname.h"
#include "src/listing.h"

#include <string>

namespace {

using fx::PathStr;
using namespace fx::batch;

// (The tables letters are put in upper and lower case by: as Filo's start.)
const bool g_tables = (fx::listing_init(), true);

Item photo()
{
    Item it;
    it.path = FX_T("C:\\photos\\trip\\img.JPG");
    it.dir  = FX_T("C:\\photos\\trip");
    it.stem = FX_T("img");
    it.ext  = FX_T("JPG");
    return it;
}

fx::os::DateTime when()
{
    fx::os::DateTime t;
    t.year = 2026, t.month = 11, t.day = 16;
    t.hour = 14, t.minute = 2, t.second = 5;
    return t;
}

} // namespace

DIL_TEST(Fill, the_name_the_extension_and_the_parent)
{
    const Item it = photo();
    VERIFY(fill(FX_T("[N]"), it, 1, 1, when()) == FX_T("img"));
    VERIFY(fill(FX_T("[E]"), it, 1, 1, when()) == FX_T("JPG"));
    VERIFY(fill(FX_T("[P] - [N]"), it, 1, 1, when()) == FX_T("trip - img"));
    VERIFY(fill(FX_T("plain"), it, 1, 1, when()) == FX_T("plain"));
}

DIL_TEST(Fill, the_counter_has_at_least_its_digits)
{
    const Item it = photo();
    VERIFY(fill(FX_T("[N]_[C]"), it, 7, 3, when()) == FX_T("img_007"));
    VERIFY(fill(FX_T("[C]"), it, 1234, 3, when()) == FX_T("1234"));
    VERIFY(fill(FX_T("[C]"), it, 5, 0, when()) == FX_T("5"));   // (no digits asked: one)
    VERIFY(fill(FX_T("[C][C]"), it, 2, 2, when()) == FX_T("0202"));
}

DIL_TEST(Fill, the_date_and_the_time)
{
    const Item it = photo();
    VERIFY(fill(FX_T("[YMD]_[hms]"), it, 1, 1, when()) == FX_T("20261116_140205"));
    VERIFY(has_date(FX_T("x[YMD]")));
    VERIFY(has_date(FX_T("[hms]")));
    VERIFY(!has_date(FX_T("[N][C]")));
    VERIFY(two(7, 3) == FX_T("007"));
}

DIL_TEST(Fill, what_is_no_token_stays_as_written)
{
    const Item it = photo();
    VERIFY(fill(FX_T("[X][N]"), it, 1, 1, when()) == FX_T("[X]img"));
    VERIFY(fill(FX_T("[N"), it, 1, 1, when()) == FX_T("[N"));
    VERIFY(fill(FX_T("a]b[n]"), it, 1, 1, when()) == FX_T("a]b[n]"));   // (tokens are as written: capitals)
    VERIFY(fill(FX_T(""), it, 1, 1, when()).empty());
}

DIL_TEST(Cases, lower_upper_each_word_first_letter)
{
    VERIFY(cased(FX_T("hello WORLD"), 0) == FX_T("hello WORLD"));
    VERIFY(cased(FX_T("hello WORLD"), 1) == FX_T("hello world"));
    VERIFY(cased(FX_T("hello WORLD"), 2) == FX_T("HELLO WORLD"));
    VERIFY(cased(FX_T("hello WORLD"), 3) == FX_T("Hello World"));
    VERIFY(cased(FX_T("hello WORLD"), 4) == FX_T("Hello world"));
    // An apostrophe is inside a word; a dash or an underscore starts one.
    VERIFY(cased(FX_T("don't stop"), 3) == FX_T("Don't Stop"));
    VERIFY(cased(FX_T("my_file-name"), 3) == FX_T("My_File-Name"));
    // The first letter may come after what is none.
    VERIFY(cased(FX_T("(draft) notes"), 4) == FX_T("(Draft) notes"));
}

DIL_TEST(Cases, a_files_extension_is_not_a_word)
{
    VERIFY(cased_name(FX_T("my PHOTO.JPG"), 3, false) == FX_T("My Photo.jpg"));
    VERIFY(cased_name(FX_T("my PHOTO.JPG"), 4, false) == FX_T("My photo.jpg"));
    // A folder has no extension: its dot is inside its name.
    VERIFY(cased_name(FX_T("my PHOTO.JPG"), 3, true) == FX_T("My Photo.Jpg"));
    // Lower and upper go over all of it; a leading dot is a name.
    VERIFY(cased_name(FX_T("Photo.JPG"), 2, false) == FX_T("PHOTO.JPG"));
    VERIFY(cased_name(FX_T(".gitIGNORE"), 3, false) == FX_T(".Gitignore"));
}

DIL_TEST(Replace, every_one_as_written)
{
    VERIFY(replaced_plain(FX_T("a-b-c"), FX_T("-"), FX_T("_")) == FX_T("a_b_c"));
    VERIFY(replaced_plain(FX_T("a-b-c"), FX_T(""), FX_T("_")) == FX_T("a-b-c"));
    VERIFY(replaced_plain(FX_T("a-b-c"), FX_T("x"), FX_T("_")) == FX_T("a-b-c"));
    VERIFY(replaced_plain(FX_T("IMG_1 IMG_2"), FX_T("IMG_"), FX_T("")) == FX_T("1 2"));
    // What was put in is not looked through again.
    VERIFY(replaced_plain(FX_T("aa"), FX_T("a"), FX_T("aa")) == FX_T("aaaa"));
    // As written: the case counts.
    VERIFY(replaced_plain(FX_T("Img"), FX_T("img"), FX_T("x")) == FX_T("Img"));
}

DIL_TEST(Refused, what_cannot_be_a_name_here)
{
    VERIFY(name_refused(FX_T("notes.txt")).empty());
    VERIFY(name_refused(FX_T("a b (2).tar.gz")).empty());
    VERIFY(!name_refused(FX_T("")).empty());
    VERIFY(!name_refused(FX_T("a:b")).empty());
    VERIFY(!name_refused(FX_T("a\\b")).empty());
    VERIFY(!name_refused(FX_T("what?")).empty());
    VERIFY(!name_refused(FX_T("ends in a dot.")).empty());
    VERIFY(!name_refused(FX_T("ends in a space ")).empty());
    VERIFY(!name_refused(FX_T("a\tb")).empty());
    VERIFY(!name_refused(FX_T("con.txt")).empty());
    VERIFY(name_refused(FX_T("console.txt")).empty());
    VERIFY(name_refused(PathStr(255, FX_T('a'))).empty());
    VERIFY(!name_refused(PathStr(256, FX_T('a'))).empty());
}
