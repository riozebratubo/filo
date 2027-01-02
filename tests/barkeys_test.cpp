// The top bar's order (src/barkeys.cpp): the default, a saved order brought up
// to the pieces there are now -- one deleted stays deleted, a new one goes to
// its place -- and the edits of an order.

#include "dil/test/dil_test.h"

#include "src/barkeys.h"

#include <algorithm>
#include <string>
#include <vector>

namespace {

using namespace fx::bar;
using Keys = std::vector<std::string>;

bool has(const Keys& keys, const char* k) { return index_of(keys, k) >= 0; }

// A saved order's two texts for `keys`, as save() writes them.
std::string known_text(const Keys& cmd_ids) { return join(known_of(cmd_ids)); }

} // namespace

DIL_TEST(Keys, a_saved_list_comes_apart_and_together)
{
    const Keys k = split(" tree, back ,\tdiv,,cmd:ab12 \r\n");
    COMPARE((int)k.size(), 4);
    VERIFY(k[0] == "tree" && k[1] == "back" && k[2] == "div" && k[3] == "cmd:ab12");
    VERIFY(join(k) == "tree,back,div,cmd:ab12");
    VERIFY(split("").empty());
}

DIL_TEST(Keys, what_a_key_is)
{
    VERIFY(is_div("div") && !is_div("divide"));
    VERIFY(is_cmd("cmd:1") && !is_cmd("cmd:") && !is_cmd("copy"));
    VERIFY(builtin("paste") && builtin("path") && !builtin("div") && !builtin("cmd:1") && !builtin("nothing"));
    COMPARE(slot_of("tree"), (int)STree);
    COMPARE(slot_of("delete"), (int)SDelete);   // (the bin's buttons are "delete" too: the first is its own)
    COMPARE(slot_of("nothing"), -1);
    COMPARE(cmd_index("cmd:b", { "a", "b" }), 1);
    COMPARE(cmd_index("cmd:z", { "a", "b" }), -1);
    COMPARE(cmd_index("copy", { "a", "b" }), -1);
}

DIL_TEST(Order, nothing_saved_is_the_default_with_the_commands_at_its_end)
{
    const Keys d = defaults({ "a", "b" });
    VERIFY(merge("", "", { "a", "b" }) == d);
    VERIFY(d.front() == "tree");
    VERIFY(d[d.size() - 2] == "cmd:a" && d.back() == "cmd:b");
    // Every built-in piece is in it once.
    for (const std::string& k : known_of({}))
        COMPARE((int)std::count(d.begin(), d.end(), k), 1);
}

DIL_TEST(Order, a_saved_order_is_kept_as_it_was_arranged)
{
    const Keys cmds  = { "a" };
    Keys       order = defaults(cmds);
    order            = moved(order, index_of(order, "paste"), 0);
    VERIFY(order.front() == "paste");
    VERIFY(merge(join(order), known_text(cmds), cmds) == order);
}

DIL_TEST(Order, a_deleted_piece_stays_deleted_but_never_the_path_or_the_search)
{
    const Keys cmds  = {};
    Keys       order = defaults(cmds);
    order            = removed(order, index_of(order, "refresh"));
    VERIFY(!has(order, "refresh"));
    VERIFY(!has(merge(join(order), known_text(cmds), cmds), "refresh"));
    // The path cannot be deleted by an edit...
    VERIFY(removed(order, index_of(order, "path")) == order);
    VERIFY(!deletable("path") && !deletable("search") && deletable("refresh") && !deletable(""));
    // ...and one taken out by hand comes back.
    Keys by_hand = order;
    by_hand.erase(by_hand.begin() + index_of(by_hand, "path"));
    VERIFY(has(merge(join(by_hand), known_text(cmds), cmds), "path"));
}

DIL_TEST(Order, a_piece_the_saved_order_never_knew_goes_after_its_neighbour)
{
    // Saved by a Filo that had no "pin" yet: not in the order, not among what it knew.
    Keys order = defaults({});
    order.erase(order.begin() + index_of(order, "pin"));
    Keys known = known_of({});
    known.erase(known.begin() + index_of(known, "pin"));
    const Keys now = merge(join(order), join(known), {});
    VERIFY(has(now, "pin"));
    COMPARE(index_of(now, "pin"), index_of(now, "path") + 1);   // (the piece before it in the default bar)
}

DIL_TEST(Order, commands_come_and_go_with_the_toolbar)
{
    Keys order = defaults({ "a" });
    // One no longer on the toolbar is dropped; one put there since goes after the last command.
    const Keys now = merge(join(order), known_text({ "a" }), { "b" });
    VERIFY(!has(now, "cmd:a"));
    VERIFY(has(now, "cmd:b"));
    // One the user took off the bar (known, not in the order) stays off.
    order = removed(order, index_of(order, "cmd:a"));
    VERIFY(!has(merge(join(order), known_text({ "a" }), { "a" }), "cmd:a"));
    // What is neither a piece nor a command of now is dropped; a piece twice is once.
    const Keys odd = merge("tree,bogus,tree,cmd:gone,path,search", known_text({}), {});
    VERIFY(!has(odd, "bogus") && !has(odd, "cmd:gone"));
    COMPARE((int)std::count(odd.begin(), odd.end(), std::string("tree")), 1);
}

DIL_TEST(Edits, moved_inserted_and_what_could_be_put_back)
{
    const Keys k = { "tree", "div", "path", "search", "copy" };
    VERIFY(moved(k, 4, 0) == Keys({ "copy", "tree", "div", "path", "search" }));
    VERIFY(moved(k, 0, 99) == Keys({ "div", "path", "search", "copy", "tree" }));
    VERIFY(moved(k, 9, 0) == k);
    // A piece is there once; a divider any number of times.
    VERIFY(inserted(k, 0, "copy") == k);
    VERIFY(inserted(k, 0, "div") == Keys({ "tree", "div", "div", "path", "search", "copy" }));
    VERIFY(inserted(k, -1, "paste").back() == "paste");
    COMPARE(divs(inserted(k, 0, "div")), 2);
    // What could be put back: every piece not in it, in the default bar's order, then the commands.
    const Keys back = deleted(k, { "a" });
    VERIFY(has(back, "paste") && has(back, "cmd:a") && !has(back, "copy") && !has(back, "path") && !has(back, "div"));
    VERIFY(index_of(back, "back") < index_of(back, "paste"));
}
