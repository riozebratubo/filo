// The undo journal -- see journal.h.

#include "src/journal.h"
#include "src/journal_steps.h"

#include "src/bridge.h"
#include "src/jobs.h"
#include "src/listing.h"
#include "src/mtp.h"
#include "src/ops.h"

#include "globals.dil.h"

#include <algorithm>
#include <deque>
#include <unordered_map>
#include <unordered_set>

namespace fx {
namespace journal {

namespace {

std::vector<Step>             g_undo, g_redo;
std::unordered_map<int, Step> g_out;    // being undone: their jobs are running
std::unordered_map<int, int>  g_out_pane;
// Where each step being undone stood in g_undo, and the count of new actions
// then: a new action made while it ran keeps its step out of the redo list
// (the action cleared that list), and an undo that failed goes back below the
// steps made meanwhile -- it went on top of them, so the next Ctrl+Z took the
// older step back first.
struct OutAt
{
    size_t   at;
    uint64_t era;
};
std::unordered_map<int, OutAt> g_out_at;
uint64_t                      g_era  = 0;   // new actions so far (add() without redo)
int                           g_next = 1;

// One undo or redo at a time: each is the opposite operation run as a job (or
// a rename on a thread of its own), and two at once ran in no order -- a move
// taken back before the rename before it was, "Could not undo", the step lost.
// Ctrl+Z or Ctrl+Y pressed meanwhile waits here (true: a redo) and starts
// when the one running has ended.
int                                g_running = 0;
std::deque<std::pair<bool, int>>   g_waiting;   // redo?, the window that asked

void ended(bool ok);
void redo_ended(bool ok);

// The step being redone, and what of it the redo did (add(redo) while it runs):
// a redo that did not finish puts what it did not do back on the redo list.
// (The step left both lists: a redo that failed lost it.)
struct RedoOut
{
    bool                             on = false;
    Step                             step;
    uint64_t                         era = 0;
    int                              pane = 0;   // the window that asked, and what it is told
    std::string                      what;
    std::unordered_set<fx::PathStr>  did;   // pair_key() of each pair done
};
RedoOut g_redo_out;

// (pair_key(), deal(), not_done(), oldest_to_drop(): src/journal_steps.h.)

fx::PathStr leaf_of(const fx::PathStr& p)
{
    const size_t cut = p.find_last_of(fx::kSep);
    return cut == fx::PathStr::npos ? p : p.substr(cut + 1);
}

fx::PathStr parent_of(const fx::PathStr& p)
{
    const size_t cut = p.find_last_of(fx::kSep);
    if (cut == fx::PathStr::npos)
        return fx::PathStr();
    if (cut == 0 && !fx::kDrivePaths)
        return p.substr(0, 1);   // "/a" -> "/"
    return cut == 2 && p.size() > 1 && (fx::kDrivePaths && p[1] == FX_T(':')) ? p.substr(0, 3) : p.substr(0, cut);
}

std::string what_of(const Step& s)
{
    const size_t n = s.pairs.size();
    // (A drive's root has nothing after its '\': by its own text, not `""`.)
    auto one = [&](const fx::PathStr& p) {
        const fx::PathStr leaf = leaf_of(p);
        return n == 1 ? "\"" + narrow(leaf.empty() ? p : leaf) + "\"" : std::to_string(n) + " items";
    };
    switch (s.what) {
    case What::NewItem: return "new " + std::string(s.is_folder ? "folder " : "file ") + one(s.pairs[0].to);
    case What::Rename: return "rename of " + one(s.pairs[0].from);
    case What::Copy: return "copy of " + one(n ? s.pairs[0].from : fx::PathStr());
    case What::Move: return "move of " + one(n ? s.pairs[0].from : fx::PathStr());
    case What::Recycle: return "delete of " + one(n ? s.pairs[0].from : fx::PathStr());
    case What::Compress: return "compress to \"" + narrow(leaf_of(n ? s.pairs[0].to : fx::PathStr())) + "\"";
    case What::Extract: return "extract of \"" + narrow(leaf_of(s.zip)) + "\"";
    case What::Props: return "properties of " + one(n ? s.pairs[0].from : fx::PathStr());
    }
    return std::string();
}

void say()
{
    ui::Ops::set_canUndo(!g_undo.empty());
    ui::Ops::set_canRedo(!g_redo.empty());
    ui::Ops::set_undoText(g_undo.empty() ? std::string() : "Undo " + label(g_undo.back()));
    ui::Ops::set_redoText(g_redo.empty() ? std::string() : "Redo " + label(g_redo.back()));
}

// The job that takes step `s` back.
bool run_undo(const Step& s, int pane)
{
    jobs::Request r;
    r.pane    = pane;
    r.undo_of = s.id;
    switch (s.what) {
    case What::Rename: {
        // One rename or a batch: each back to its old name, all at once.
        std::vector<std::pair<fx::PathStr, fx::PathStr>> back;
        for (const Pair& p : s.pairs)
            back.push_back({ p.to, p.from });
        const int id = s.id;
        ops::rename_many(back, [id](const std::vector<std::pair<fx::PathStr, fx::PathStr>>& done, bool all) {
            // Each renamed back by where it was (the step's `to`): one that
            // could not be stays to be tried again.
            std::vector<fx::PathStr> keys;
            for (const auto& d : done)
                keys.push_back(d.first);
            undone(id, all && !done.empty(), keys);
            bridge::after_change();
            // A window inside one goes with it (deepest first); pins, Recent and views follow once for all.
            bridge::items_renamed(std::vector<std::pair<fx::PathStr, fx::PathStr>>(done.rbegin(), done.rend()));
        });
        return true;
    }
    case What::NewItem:
    case What::Copy:
    case What::Compress:
    case What::Extract: {
        // What was made goes to the Recycle Bin (one archive, however many
        // sources); for good where there is none -- asked first (device_deletes()).
        r.kind = os::caps().trash ? jobs::Kind::Recycle : jobs::Kind::Delete;
        std::unordered_set<fx::PathStr> seen;    // (a set: a list was n * n comparisons)
        for (const Pair& p : s.pairs) {
            if (p.to.empty() || !seen.insert(p.to).second)
                continue;
            jobs::Item it;
            it.src = p.to;
            r.items.push_back(it);
        }
        break;
    }
    case What::Move:
        r.kind = jobs::Kind::Move;
        for (const Pair& p : s.pairs) {
            jobs::Item it;
            it.src      = p.to;
            it.dest_dir = parent_of(p.from);
            it.name     = leaf_of(p.from) == leaf_of(p.to) ? fx::PathStr() : leaf_of(p.from);
            r.items.push_back(it);
        }
        break;
    case What::Props:
        // Each item's dates and attributes as they were.
        r.kind = jobs::Kind::Props;
        for (const Pair& p : s.pairs) {
            jobs::Item it;
            it.src = p.from;
            r.items.push_back(it);
            r.metas.push_back(p.before);
        }
        break;
    case What::Recycle:
        r.kind = jobs::Kind::Restore;
        for (const Pair& p : s.pairs) {
            jobs::Item it;
            it.src      = p.from;
            it.dest_dir = parent_of(p.from);
            it.name     = leaf_of(p.from);
            it.pidl     = p.pidl;
            r.items.push_back(it);
        }
        break;
    }
    if (r.items.empty())
        return false;
    r.done = [](bool) { bridge::after_change(); };
    jobs::submit(std::move(r));
    return true;
}

// The job that does step `s` again.
bool run_redo(const Step& s, int pane)
{
    jobs::Request r;
    r.pane = pane;
    r.redo = true;
    switch (s.what) {
    case What::Rename: {
        std::vector<std::pair<fx::PathStr, fx::PathStr>> again;
        for (const Pair& p : s.pairs)
            again.push_back({ p.from, p.to });
        ops::rename_many(again, [](const std::vector<std::pair<fx::PathStr, fx::PathStr>>& done, bool all) {
            Step d;
            d.what = What::Rename;
            for (const auto& r : done)
                d.pairs.push_back({ r.first, r.second, {} });
            add(d, true);
            bridge::after_change();
            bridge::items_renamed(std::vector<std::pair<fx::PathStr, fx::PathStr>>(done.rbegin(), done.rend()));
            redo_ended(all);
        });
        return true;
    }
    case What::NewItem: {
        Step again = s;
        // (Refused when the name is taken now; journaled at the path it was
        // made at -- a phone's engine names it.)
        ops::new_item(parent_of(s.pairs[0].to), leaf_of(s.pairs[0].to), s.is_folder,
                      [again](bool ok, const fx::PathStr& made) mutable {
            if (ok) {
                if (!made.empty())
                    again.pairs[0].to = made;
                add(again, true);
            }
            bridge::after_change();
            redo_ended(ok);
        });
        return true;
    }
    case What::Copy:
    case What::Move:
        r.kind = s.what == What::Copy ? jobs::Kind::Copy : jobs::Kind::Move;
        for (const Pair& p : s.pairs) {
            jobs::Item it;
            it.src      = p.from;
            it.dest_dir = parent_of(p.to);
            it.name     = leaf_of(p.from) == leaf_of(p.to) ? fx::PathStr() : leaf_of(p.to);
            r.items.push_back(it);
        }
        break;
    case What::Props:
        r.kind = jobs::Kind::Props;
        for (const Pair& p : s.pairs) {
            jobs::Item it;
            it.src = p.from;
            r.items.push_back(it);
            r.metas.push_back(p.after);
        }
        break;
    case What::Recycle:
        r.kind = jobs::Kind::Recycle;
        for (const Pair& p : s.pairs) {
            jobs::Item it;
            it.src = p.from;
            r.items.push_back(it);
        }
        break;
    case What::Compress:
        r.kind = jobs::Kind::Compress;
        r.zip  = s.pairs.empty() ? fx::PathStr() : s.pairs[0].to;
        for (const Pair& p : s.pairs) {
            jobs::Item it;
            it.src = p.from;
            r.items.push_back(it);
        }
        break;
    case What::Extract:
        r.kind      = jobs::Kind::Extract;
        r.zip       = s.zip;
        r.dest      = s.staged ? s.dest : (s.pairs.empty() ? s.dest : s.pairs[0].to);
        r.strip_top = s.strip_top;
        r.staged    = s.staged;
        break;
    }
    if (r.items.empty() && r.kind != jobs::Kind::Extract)
        return false;
    r.done = [](bool ok) {
        bridge::after_change();
        redo_ended(ok);   // (an undo's job says so through undone())
    };
    jobs::submit(std::move(r));
    return true;
}

// How many of what step `s` made its undo deletes from a phone or camera:
// for good, there being no Recycle Bin there (0: none, nothing to ask).
size_t device_deletes(const Step& s)
{
    if (s.what != What::NewItem && s.what != What::Copy && s.what != What::Compress && s.what != What::Extract)
        return 0;
    // (A set: a copy of 10,000 files was 50 million comparisons on the frame thread at Ctrl+Z.)
    // (Where there is no bin at all, every one of them goes for good.)
    const bool no_bin = !os::caps().trash;
    std::unordered_set<fx::PathStr> seen;
    for (const Pair& p : s.pairs)
        if (!p.to.empty() && (no_bin || mtp::is_mtp(p.to)))
            seen.insert(p.to);
    return seen.size();
}

// The window asking whether the undo may delete from the device (-1: none),
// and the step it asks about.
int g_asking    = -1;
int g_asking_id = 0;

// Takes back the last step now. False when there was none to take back.
// `asked`: the id of the step whose question was answered yes (see
// device_deletes()) -- that one is undone, wherever it is on the list now: a
// job that ended while the question was open, or a new item made in another
// window, put a step on top of it, and the yes undid that one, unasked.
bool start_undo(int pane, int asked = 0)
{
    if (g_undo.empty())
        return false;
    size_t at = g_undo.size() - 1;
    if (asked) {
        size_t i = g_undo.size();
        while (i > 0 && g_undo[i - 1].id != asked)
            --i;
        if (i == 0) {
            bridge::note(pane, "Not undone: that step is no longer on the undo list", 4000);
            return false;
        }
        at = i - 1;
    } else if (const size_t n = device_deletes(g_undo.back())) {
        g_asking    = pane;
        g_asking_id = g_undo.back().id;
        ++g_running;   // Ctrl+Z / Ctrl+Y meanwhile wait for the answer
        bridge::ask_undo(pane, label(g_undo.back()), (int)n);
        return true;
    }
    Step s = std::move(g_undo[at]);
    g_undo.erase(g_undo.begin() + (ptrdiff_t)at);
    const int         id   = s.id;
    const std::string what = label(s);
    // Moved where it is kept while it runs (it was copied: a delete of
    // 100,000 items, every path twice, on the frame thread at Ctrl+Z).
    // run_undo() reads it only before it hands anything on: an end heard at
    // once (undone(), which lets it go) finds nothing read after.
    const Step& kept = (g_out[id] = std::move(s));
    g_out_pane[id]   = pane;
    g_out_at[id]     = OutAt{ at, g_era };
    say();
    ++g_running;
    if (!run_undo(kept, pane)) {
        --g_running;
        g_out.erase(id);
        g_out_pane.erase(id);
        g_out_at.erase(id);
        bridge::note(pane, "Nothing to undo for the " + what, 4000);
        return false;
    }
    // Said as it starts only while it still runs (a rename is over by now,
    // and has said how it went): "Undone" is undone()'s to say, at its end.
    // It was said here, before the job had run -- and then "Could not undo".
    if (g_out.count(id))
        bridge::note(pane, "Undoing the " + what + "...", 30000);
    return true;
}

bool start_redo(int pane)
{
    if (g_redo.empty())
        return false;
    Step s = std::move(g_redo.back());
    g_redo.pop_back();
    say();
    ++g_running;
    const std::string what = label(s);
    // Moved where it is kept while it runs, not copied (as start_undo()).
    // run_redo() reads it only before it hands anything on.
    g_redo_out.on   = true;
    g_redo_out.step = std::move(s);
    g_redo_out.era  = g_era;
    g_redo_out.pane = pane;
    g_redo_out.what = what;
    g_redo_out.did.clear();
    if (!run_redo(g_redo_out.step, pane)) {
        --g_running;
        g_redo_out = RedoOut{};
        bridge::note(pane, "Nothing to redo for the " + what, 4000);
        return false;
    }
    // (As an undo: "Redone" is said at its end, redo_ended().)
    if (g_redo_out.on)
        bridge::note(pane, "Redoing the " + what + "...", 30000);
    return true;
}

// The undo or redo running has ended: the next one waiting starts. After one
// that did not work the rest are let go -- they were pressed on the belief
// that it would.
void ended(bool ok)
{
    if (g_running > 0)
        --g_running;
    if (!ok)
        g_waiting.clear();
    while (g_running == 0 && !g_waiting.empty()) {
        const std::pair<bool, int> w = g_waiting.front();
        g_waiting.pop_front();
        if (w.first)
            start_redo(w.second);
        else
            start_undo(w.second);
    }
}

// A redo ended. One that did not finish: what of its step it did not do goes
// back on the redo list -- unless something new was done meanwhile (that
// emptied the list) -- for Ctrl+Y to try again.
void redo_ended(bool ok)
{
    RedoOut out;
    std::swap(out, g_redo_out);
    if (out.on)
        bridge::note(out.pane, (ok ? "Redone: " : "Could not redo the ") + out.what, ok ? 4000 : 6000);
    if (!ok && out.on && out.era == g_era) {
        // (A zip made or one extracted is one thing: back whole when none of
        // it was made, not in parts -- a second archive of the rest.)
        const bool whole = out.step.what == What::Extract || out.step.what == What::Compress;
        if (whole) {
            if (out.did.empty()) {
                g_redo.push_back(std::move(out.step));
                say();
            }
        } else {
            // What it did not do, moved out of the step (it was copied whole --
            // a redo of 100,000 items, every path -- only to be emptied).
            std::vector<Pair> all = std::move(out.step.pairs);
            Step              left = std::move(out.step);
            left.pairs = not_done(std::move(all), out.did);
            if (!left.pairs.empty()) {
                g_redo.push_back(std::move(left));
                say();
            }
        }
    }
    ended(ok);
}

// Ctrl+Z or Ctrl+Y while one is running: it waits its turn.
bool wait_turn(bool redo, int pane)
{
    if (g_running == 0)
        return false;
    if (g_waiting.size() < 64) {
        g_waiting.emplace_back(redo, pane);
        bridge::note(pane, redo ? "Redo: waiting for the one before it" : "Undo: waiting for the one before it", 4000);
    }
    return true;
}

} // namespace

std::string label(const Step& s) { return what_of(s); }

void add(Step s, bool redo)
{
    if (s.pairs.empty())
        return;
    s.id = g_next++;
    if (redo && g_redo_out.on)
        for (const Pair& p : s.pairs)
            g_redo_out.did.insert(pair_key(p));
    g_undo.push_back(std::move(s));
    if (!redo) {
        g_redo.clear();
        ++g_era;
    }
    // The oldest steps let go past kMostSteps, or past kMostPairs paths in all:
    // every step was kept for the whole run (a delete of 100,000 items is
    // 100,000 paths and their places in the bin), and a Filo left running for
    // days only grew. The newest always stays.
    {
        const size_t        kMostSteps = 200, kMostPairs = 1000000;
        std::vector<size_t> counts;
        counts.reserve(g_undo.size());
        for (const Step& k : g_undo)
            counts.push_back(k.pairs.size());
        const size_t drop = oldest_to_drop(counts, kMostSteps, kMostPairs);
        if (drop > 0) {
            g_undo.erase(g_undo.begin(), g_undo.begin() + (ptrdiff_t)drop);
            // Steps being undone go back where they stood: those places moved up too.
            for (auto& o : g_out_at)
                o.second.at = o.second.at > drop ? o.second.at - drop : 0;
        }
    }
    say();
}

bool undo(int pane)
{
    if (wait_turn(false, pane))
        return true;
    return start_undo(pane);
}

bool redo(int pane)
{
    if (wait_turn(true, pane))
        return true;
    return start_redo(pane);
}

void undo_answer(int pane, bool yes)
{
    if (g_asking < 0 || g_asking != pane)
        return;   // (answered already, or another window's: its window closing says no)
    const int id = g_asking_id;
    g_asking     = -1;
    g_asking_id  = 0;
    if (g_running > 0)
        --g_running;   // the question's turn, given back
    if (yes && start_undo(pane, id))
        return;        // its job's end starts the next waiting
    if (!yes)
        bridge::note(pane, "Not undone: nothing was deleted from the device", 4000);
    ended(yes);        // no: those waiting are let go, as after an undo that did not work
}

void undone(int id, bool ok, const std::vector<fx::PathStr>& done, const std::vector<fx::PathStr>& gone,
            const std::vector<std::pair<fx::PathStr, fx::PathStr>>& renamed)
{
    const auto it = g_out.find(id);
    if (it == g_out.end())
        return;
    // A step on its way to the redo list: each item put back under another
    // name is deleted again by that one.
    auto as_now = [&renamed](Step& s) {
        if (renamed.empty())
            return;
        std::unordered_map<fx::PathStr, fx::PathStr> now;
        for (const auto& r : renamed) {
            fx::PathStr k = r.first;
            os::name_key(k);
            now[std::move(k)] = r.second;
        }
        for (Pair& p : s.pairs) {
            fx::PathStr k = p.from;
            os::name_key(k);
            const auto f = now.find(k);
            if (f != now.end())
                p.from = f->second;
        }
    };
    const int   pane = g_out_pane[id];
    const std::string what = label(it->second);   // (before its pairs are dealt out, below)
    const auto  at   = g_out_at.find(id);
    const OutAt was  = at != g_out_at.end() ? at->second : OutAt{ g_undo.size(), g_era };
    // Worked in part: split by what the job says it did.
    if (!ok && (!done.empty() || !gone.empty())) {
        Step&      s      = it->second;
        const bool by_src = s.what == What::Recycle || s.what == What::Props;
        // The pairs moved out and dealt into the two (the step was copied
        // twice whole -- an undo of 100,000 items, every path twice -- and
        // both copies emptied); the step's own come back when neither is wanted.
        const size_t all_n = s.pairs.size();   // (the step's count, before they are dealt out)
        Dealt        dealt = deal(std::move(s.pairs), by_src, done, gone);
        s.pairs.clear();   // (a moved-from vector is only "valid": said empty, for the two copies)
        Step         redone = s, left = s;   // (no pairs in them now)
        redone.pairs         = std::move(dealt.redone);
        left.pairs           = std::move(dealt.left);
        const size_t dropped = dealt.dropped;
        if (redone.pairs.empty() && dropped == 0)
            s.pairs = std::move(left.pairs);   // (all of them: the step as it was, for below)
        if (!redone.pairs.empty() || dropped > 0) {
            if (!redone.pairs.empty() && was.era == g_era) {
                as_now(redone);
                g_redo.push_back(std::move(redone));
            }
            const bool finished = left.pairs.empty();
            if (finished) {
                if (dropped > 0)
                    bridge::note(pane, dropped == 1 ? std::string("Undone, but 1 item was no longer there")
                                                    : "Undone, but " + std::to_string(dropped) + " items were no longer there",
                                 6000);
                else
                    bridge::note(pane, "Undone: " + what, 4000);
            } else {
                left.id = g_next++;
                bridge::note(pane, "Undone in part: " + std::to_string(all_n - left.pairs.size()) + " of " +
                                       std::to_string(all_n) + " items. Undo again tries the rest.",
                             6000);
                const size_t put = std::min(was.at, g_undo.size());
                g_undo.insert(g_undo.begin() + (ptrdiff_t)put, std::move(left));
            }
            g_out.erase(it);
            g_out_pane.erase(id);
            if (at != g_out_at.end())
                g_out_at.erase(at);
            say();
            ended(finished);
            return;
        }
    }
    if (ok) {
        bridge::note(pane, "Undone: " + what, 4000);
        // Redoable only while nothing new was done since it started.
        if (was.era == g_era) {
            as_now(it->second);
            g_redo.push_back(std::move(it->second));
        }
    } else {
        // Not taken back: it can be tried again, from where it stood (it was
        // dropped from both lists) -- under any step made meanwhile.
        // A rename whose old name something else has by now says so: that is
        // why, and nothing told it ("Could not undo the rename of ...").
        std::string why;
        if (it->second.what == What::Rename)
            for (const Pair& p : it->second.pairs) {
                fx::PathStr a = p.from, b = p.to;
                os::name_key(a);
                os::name_key(b);
                if (a != b && os::attrs(long_path(p.from)) != os::kAttrNone && os::attrs(long_path(p.to)) != os::kAttrNone) {
                    why = ": an item called " + narrow(leaf_of(p.from)) + " is there now";
                    break;
                }
            }
        bridge::note(pane, "Could not undo the " + label(it->second) + why, 6000);
        const size_t put = std::min(was.at, g_undo.size());
        g_undo.insert(g_undo.begin() + (ptrdiff_t)put, std::move(it->second));
    }
    g_out.erase(it);
    g_out_pane.erase(id);
    if (at != g_out_at.end())
        g_out_at.erase(at);
    say();
    ended(ok);
}

} // namespace journal
} // namespace fx
