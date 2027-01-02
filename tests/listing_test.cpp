// Names (src/listing.cpp): the order numbers in them give, how they are
// folded to be compared and searched, what a disk refuses as a name, and how
// a typed needle matches one.

#include "dil/test/dil_test.h"

#include "src/listing.h"

#include <string>
#include <vector>

namespace {

using fx::PathStr;

// The tables names are folded by, made before the first test (as Filo makes
// them at its start): without them every letter folds to nothing.
const bool g_tables = (fx::listing_init(), true);

int natural(const PathStr& a, const PathStr& b)
{
    return fx::compare_natural(a.c_str(), (int)a.size(), b.c_str(), (int)b.size());
}

// A needle as typed, folded as the search folds it.
PathStr needle_of(PathStr typed)
{
    fx::fold_search(typed);
    return typed;
}

int match(const PathStr& name, const PathStr& typed, bool partial, int* at = nullptr)
{
    const PathStr n = needle_of(typed);
    return fx::match(name.c_str(), (int)name.size(), n.c_str(), (int)n.size(), partial, at);
}

int score(const PathStr& name, const PathStr& typed, bool partial = false)
{
    const PathStr n = needle_of(typed);
    return fx::match_score(name.c_str(), (int)name.size(), n.c_str(), (int)n.size(), partial);
}

} // namespace

DIL_TEST(Order, numbers_count_as_numbers)
{
    VERIFY(natural(FX_T("file2.txt"), FX_T("file10.txt")) < 0);
    VERIFY(natural(FX_T("file10.txt"), FX_T("file2.txt")) > 0);
    COMPARE(natural(FX_T("same"), FX_T("same")), 0);
    VERIFY(natural(FX_T("a"), FX_T("b")) < 0);
}

DIL_TEST(Fold, names_compare_in_upper_case)
{
    PathStr s = FX_T("Read Me.txt");
    fx::fold(s);
    VERIFY(s == FX_T("READ ME.TXT"));
}

DIL_TEST(Fold, a_search_drops_case_and_accents)
{
    VERIFY(needle_of(FX_T("A\u00E7\u00E3o")) == FX_T("ACAO"));
    VERIFY(needle_of(FX_T("caf\u00E9")) == FX_T("CAFE"));
}

DIL_TEST(Names, a_device_name_is_told)
{
    VERIFY(fx::device_name(FX_T("CON")));
    VERIFY(fx::device_name(FX_T("con.txt")));
    VERIFY(fx::device_name(FX_T("COM1")));
    VERIFY(fx::device_name(FX_T("nul ")));
    VERIFY(!fx::device_name(FX_T("console")));
    VERIFY(!fx::device_name(FX_T("notes.txt")));
}

DIL_TEST(Names, what_a_disk_refuses)
{
    VERIFY(fx::bad_name_why(FX_T("notes.txt")).empty());
    VERIFY(!fx::bad_name_why(FX_T("a:b")).empty());
    VERIFY(!fx::bad_name_why(FX_T("what?.txt")).empty());
    VERIFY(!fx::bad_name_why(PathStr(256, FX_T('x'))).empty());
    VERIFY(fx::bad_name_why(PathStr(255, FX_T('x'))).empty());
    // A device's name: refused on a disk, taken by a phone's own storage.
    VERIFY(!fx::bad_name_why(FX_T("con.txt")).empty());
    VERIFY(fx::bad_name_why(FX_T("con.txt"), false).empty());
    // The folder itself and the one above it are no names, on a disk or a phone.
    VERIFY(!fx::bad_name_why(FX_T(".")).empty());
    VERIFY(!fx::bad_name_why(FX_T("..")).empty());
    VERIFY(!fx::bad_name_why(FX_T(".."), false).empty());
    VERIFY(fx::bad_name_why(FX_T("...")).empty() || fx::kDrivePaths);
    VERIFY(fx::bad_name_why(FX_T(".notes")).empty());
}

DIL_TEST(Match, a_pattern_is_told_by_its_stars_and_marks)
{
    const PathStr star = FX_T("*.MP3"), mark = FX_T("IMG_20??"), plain = FX_T("NOTES");
    VERIFY(fx::is_pattern(star.c_str(), (int)star.size()));
    VERIFY(fx::is_pattern(mark.c_str(), (int)mark.size()));
    VERIFY(!fx::is_pattern(plain.c_str(), (int)plain.size()));
}

DIL_TEST(Match, held_as_written_without_case_or_accents)
{
    int at = -1;
    COMPARE(match(FX_T("Documents"), FX_T("doc"), false, &at), 2);
    COMPARE(at, 0);
    COMPARE(match(FX_T("My Documents"), FX_T("DOC"), false, &at), 2);
    COMPARE(at, 3);
    COMPARE(match(FX_T("Configura\u00E7\u00F5es"), FX_T("coes"), false), 2);
    COMPARE(match(FX_T("Documents"), FX_T("xyz"), true), 0);
}

DIL_TEST(Match, letters_in_order_only_when_asked)
{
    COMPARE(match(FX_T("documents"), FX_T("dcmn"), true), 1);
    COMPARE(match(FX_T("documents"), FX_T("dcmn"), false), 0);
}

DIL_TEST(Match, a_pattern_is_over_the_whole_name)
{
    COMPARE(match(FX_T("song.mp3"), FX_T("*.mp3"), false), 2);
    COMPARE(match(FX_T("song.wav"), FX_T("*.mp3"), false), 0);
    COMPARE(match(FX_T("IMG_2026_01.jpg"), FX_T("img_20??*"), false), 2);
    COMPARE(match(FX_T("IMG_19.jpg"), FX_T("img_20??*"), false), 0);
}

DIL_TEST(Match, a_better_place_scores_higher)
{
    // The whole name, its start, a word's start, anywhere in it.
    VERIFY(score(FX_T("notes"), FX_T("notes")) > score(FX_T("notes.txt"), FX_T("notes")));
    VERIFY(score(FX_T("notes.txt"), FX_T("notes")) > score(FX_T("my notes.txt"), FX_T("notes")));
    VERIFY(score(FX_T("my notes.txt"), FX_T("notes")) > score(FX_T("mynotes.txt"), FX_T("notes")));
    COMPARE(score(FX_T("notes.txt"), FX_T("xyz")), 0);
    // Letters in order score, but only when asked.
    VERIFY(score(FX_T("documents"), FX_T("dcmn"), true) > 0);
    COMPARE(score(FX_T("documents"), FX_T("dcmn"), false), 0);
}
