// The undo journal's dealing of steps (src/journal_steps.h): what an undo
// that worked in part leaves where, what a redo that did not finish still
// owes, and which of the oldest steps are let go.

#include "dil/test/dil_test.h"

#include "src/journal_steps.h"
#include "src/listing.h"

#include <unordered_set>
#include <vector>

namespace {

using fx::PathStr;
using namespace fx::journal;

const bool g_tables = (fx::listing_init(), true);

Pair pair(const PathStr& from, const PathStr& to)
{
    Pair p;
    p.from = from;
    p.to   = to;
    return p;
}

// A copy of three files into D:\out.
std::vector<Pair> three()
{
    return { pair(FX_T("C:\\in\\a.txt"), FX_T("D:\\out\\a.txt")), pair(FX_T("C:\\in\\b.txt"), FX_T("D:\\out\\b.txt")),
             pair(FX_T("C:\\in\\c.txt"), FX_T("D:\\out\\c.txt")) };
}

} // namespace

DIL_TEST(Deal, undone_go_to_redo_gone_are_dropped_the_rest_stay)
{
    // (A copy's undo acts on what was made: by `to`.)
    const Dealt d = deal(three(), false, { FX_T("D:\\out\\b.txt") }, { FX_T("D:\\out\\c.txt") });
    COMPARE((int)d.redone.size(), 1);
    COMPARE((int)d.left.size(), 1);
    COMPARE((int)d.dropped, 1);
    VERIFY(d.redone[0].from == FX_T("C:\\in\\b.txt"));
    VERIFY(d.left[0].from == FX_T("C:\\in\\a.txt"));
}

DIL_TEST(Deal, a_delete_or_a_properties_change_is_named_by_its_source)
{
    const Dealt d = deal(three(), true, { FX_T("C:\\in\\a.txt"), FX_T("C:\\in\\c.txt") }, {});
    COMPARE((int)d.redone.size(), 2);
    COMPARE((int)d.left.size(), 1);
    COMPARE((int)d.dropped, 0);
    VERIFY(d.left[0].to == FX_T("D:\\out\\b.txt"));
    // By `to`, the same paths name nothing of the step: all of it stays.
    const Dealt none = deal(three(), false, { FX_T("C:\\in\\a.txt") }, {});
    COMPARE((int)none.redone.size(), 0);
    COMPARE((int)none.left.size(), 3);
}

DIL_TEST(Deal, names_are_told_apart_as_the_disk_tells_them)
{
    const Dealt d = deal(three(), false, { FX_T("d:\\OUT\\A.TXT") }, { FX_T("D:\\Out\\B.txt") });
    COMPARE((int)d.redone.size(), 1);
    COMPARE((int)d.dropped, 1);
    COMPARE((int)d.left.size(), 1);
    VERIFY(d.left[0].to == FX_T("D:\\out\\c.txt"));
}

DIL_TEST(Deal, the_order_is_kept_and_nothing_is_lost_or_made)
{
    const Dealt all = deal(three(), false, {}, {});
    COMPARE((int)all.left.size(), 3);
    VERIFY(all.left[0].to == FX_T("D:\\out\\a.txt") && all.left[2].to == FX_T("D:\\out\\c.txt"));
    const Dealt none = deal({}, false, { FX_T("x") }, { FX_T("y") });
    VERIFY(none.redone.empty() && none.left.empty() && none.dropped == 0);
    // An item said both undone and gone counts as undone.
    const Dealt both = deal(three(), false, { FX_T("D:\\out\\a.txt") }, { FX_T("D:\\out\\a.txt") });
    COMPARE((int)both.redone.size(), 1);
    COMPARE((int)both.dropped, 0);
}

DIL_TEST(Redo, what_was_not_done_again_is_still_owed)
{
    // A new item has no source: it goes by itself.
    VERIFY(pair_key(pair(FX_T(""), FX_T("C:\\d\\New folder"))) == step_key(FX_T("C:\\d\\New folder")));
    VERIFY(pair_key(pair(FX_T("C:\\a"), FX_T("C:\\b"))) == step_key(FX_T("C:\\a")));
    std::unordered_set<PathStr> did;
    did.insert(pair_key(three()[1]));
    const std::vector<Pair> left = not_done(three(), did);
    COMPARE((int)left.size(), 2);
    VERIFY(left[0].from == FX_T("C:\\in\\a.txt") && left[1].from == FX_T("C:\\in\\c.txt"));
    VERIFY(not_done(three(), {}).size() == 3);
}

DIL_TEST(Oldest, let_go_past_the_most_steps_or_the_most_pairs)
{
    COMPARE((int)oldest_to_drop({}, 200, 1000000), 0);
    COMPARE((int)oldest_to_drop(std::vector<size_t>(200, 1), 200, 1000000), 0);
    COMPARE((int)oldest_to_drop(std::vector<size_t>(201, 1), 200, 1000000), 1);
    COMPARE((int)oldest_to_drop(std::vector<size_t>(250, 1), 200, 1000000), 50);
    // By pairs: the oldest go until what is left fits.
    COMPARE((int)oldest_to_drop({ 5, 5, 5 }, 200, 10), 1);
    COMPARE((int)oldest_to_drop({ 8, 1, 1, 5 }, 200, 6), 2);
    // The newest always stays, however large.
    COMPARE((int)oldest_to_drop({ 100 }, 200, 10), 0);
    COMPARE((int)oldest_to_drop({ 3, 100 }, 200, 10), 1);
}
