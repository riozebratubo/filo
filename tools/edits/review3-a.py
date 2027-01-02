"""Review round 3 (2027-01-01), part a: the record of the edits, as they were made.

- Reset all settings kept only the unlisted texts: the unlisted switches (the
  menus' "added once" marks) went back to off, and the next start put removed
  menu entries back.
- A command's parameters: a name with a double quote in it (Linux, macOS) was
  put in as it is, and read as the end of an argument.
- "Undone: ..." was said as an undo started; now "Undoing", and "Undone" at its end.
- A path on the command line that is not there is said in the window.
- Work names that named another function; two comments that were out of date.
"""
from subst import sub

sub('src/marks.cpp', [
    ('#include "src/config.h"\n', '#include "src/config.h"\n#include "src/ownfile.h"\n'),
])

sub('CMakeLists.txt', [
    ('    src/work.cpp\n', '    src/work.cpp\n    src/ownfile.cpp\n'),
    ('''# miniz (third_party/miniz, vendored 3.0.2): Filo's zips go through Win32
# handles of its own, so none of miniz's stdio is linked; its zlib-style names
# are left out so nothing else's zlib can clash with them.''',
     '''# miniz (third_party/miniz, vendored 3.0.2): Filo's zips go through files of
# its own (os::File, src/os.h), so none of miniz's stdio is linked; its
# zlib-style names are left out so nothing else's zlib can clash with them.'''),
])

sub('src/config.cpp', [
    ('''    // What is kept but never listed (the bar's order) is not a setting to reset.
    Texts kept;
    for (const Def& d : kDefs)
        if (!*d.category)
            kept[d.key] = g_texts[d.key];
''', '''    // What is kept but never listed (the bar's order, the menus' and what was
    // added to them once) is not a setting to reset. The switches among them
    // too: only the texts were kept, so the menus' "added once" marks went
    // back to off, and the next start put into a saved menu the entries its
    // owner had taken out of it (menus::migrate()).
    Texts kept;
    Ints  kept_ints;
    for (const Def& d : kDefs)
        if (!*d.category) {
            if (d.kind == Text)
                kept[d.key] = g_texts[d.key];
            else
                kept_ints[d.key] = g_ints[d.key];
        }
'''),
    ('''    for (const auto& k : kept)
        g_texts[k.first] = k.second;
    journal_diff(was_i, was_t, g_ints, g_texts, "reset");''',
     '''    for (const auto& k : kept)
        g_texts[k.first] = k.second;
    for (const auto& k : kept_ints)
        g_ints[k.first] = k.second;
    journal_diff(was_i, was_t, g_ints, g_texts, "reset");'''),
])

sub('src/commands.cpp', [
    ('''fx::PathStr quoted(const fx::PathStr& path)
{
    // Quoted for a space, and for what a .bat's command line would take apart
    // ("R&D.txt", "a,b", "100%"); a last backslash is doubled, or it would
    // escape the closing quote.
    if (!path.empty() && path.find_first_of(FX_T(" \\t&()[]{}^=;!'+,`~%<>|")) == fx::PathStr::npos)
        return path;
    fx::PathStr out = FX_T("\\"") + path;
    if (!path.empty() && path.back() == fx::kSep)
        out += fx::kSep;
    return out + FX_T("\\"");
}
''', '''// `text` as it stands between two double quotes of a command line: a double
// quote in it escaped (\\"), with the backslashes right before it doubled --
// as a program's own reading of its command line takes them, and as
// src/posix/commands_posix.cpp parts a line. `closing`: the closing quote
// comes right after it, so the backslashes at its end are doubled too (they
// would escape that quote). No name on Windows has a double quote; on Linux
// and macOS one does ('a"b.txt'), and it was put in as it is: the quote ended
// the argument there, and what followed joined the next one.
fx::PathStr escaped(const fx::PathStr& text, bool closing)
{
    fx::PathStr out;
    size_t      slashes = 0;
    for (const fx::Char ch : text) {
        if (ch == FX_T('\\\\')) {
            ++slashes;
            out += ch;
            continue;
        }
        if (ch == FX_T('"')) {
            out.append(slashes, FX_T('\\\\'));
            out += FX_T('\\\\');
        }
        slashes = 0;
        out += ch;
    }
    if (closing)
        out.append(slashes, FX_T('\\\\'));
    return out;
}

fx::PathStr quoted(const fx::PathStr& path)
{
    // Quoted for a space, and for what a .bat's command line would take apart
    // ("R&D.txt", "a,b", "100%"), and for a double quote of its own; the
    // backslashes at its end are doubled, or they would escape the closing quote.
    if (!path.empty() && path.find_first_of(FX_T(" \\t&()[]{}^=;!'+,`~%<>|\\"")) == fx::PathStr::npos)
        return path;
    return FX_T("\\"") + escaped(path, true) + FX_T("\\"");
}
'''),
    ('''        all += quoted(p);
        all_raw += p;
''', '''        all += quoted(p);
        all_raw += escaped(p, false);   // (between the user's quotes: escaped() there)
'''),
    ('''                    } else if (in_q) {
                        fx::PathStr v = s.inside;
                        if (next_q && !v.empty() && v.back() == fx::kSep)
                            v += fx::kSep;
                        out += v;
                        at += len;''', '''                    } else if (in_q) {
                        // (The list is escaped item by item already; only its end is left.)
                        fx::PathStr v = s.list ? s.inside : escaped(s.inside, false);
                        if (next_q) {
                            size_t n = 0;
                            while (n < v.size() && v[v.size() - 1 - n] == FX_T('\\\\'))
                                ++n;
                            v.append(n, FX_T('\\\\'));
                        }
                        out += v;
                        at += len;'''),
])

sub('src/journal.cpp', [
    ('''        bridge::note(pane, "Nothing to undo for the " + what, 4000);
        return false;
    }
    bridge::note(pane, "Undone: " + what, 4000);
    return true;''', '''        bridge::note(pane, "Nothing to undo for the " + what, 4000);
        return false;
    }
    // Said as it starts only while it still runs (a rename is over by now,
    // and has said how it went): "Undone" is undone()'s to say, at its end.
    // It was said here, before the job had run -- and then "Could not undo".
    if (g_out.count(id))
        bridge::note(pane, "Undoing the " + what + "...", 30000);
    return true;'''),
    ('''    g_redo_out.era  = g_era;
    g_redo_out.did.clear();''', '''    g_redo_out.era  = g_era;
    g_redo_out.pane = pane;
    g_redo_out.what = what;
    g_redo_out.did.clear();'''),
    ('''        bridge::note(pane, "Nothing to redo for the " + what, 4000);
        return false;
    }
    bridge::note(pane, "Redone: " + what, 4000);
    return true;''', '''        bridge::note(pane, "Nothing to redo for the " + what, 4000);
        return false;
    }
    // (As an undo: "Redone" is said at its end, redo_ended().)
    if (g_redo_out.on)
        bridge::note(pane, "Redoing the " + what + "...", 30000);
    return true;'''),
    ('''    uint64_t                         era = 0;
    std::unordered_set<fx::PathStr>  did;   // pair_key() of each pair done''',
     '''    uint64_t                         era = 0;
    int                              pane = 0;   // the window that asked, and what it is told
    std::string                      what;
    std::unordered_set<fx::PathStr>  did;   // pair_key() of each pair done'''),
    ('''    RedoOut out;
    std::swap(out, g_redo_out);
    if (!ok && out.on && out.era == g_era) {''', '''    RedoOut out;
    std::swap(out, g_redo_out);
    if (out.on)
        bridge::note(out.pane, (ok ? "Redone: " : "Could not redo the ") + out.what, ok ? 4000 : 6000);
    if (!ok && out.on && out.era == g_era) {'''),
    ('''            const bool finished = left.pairs.empty();
            if (finished) {
                if (dropped > 0)
                    bridge::note(pane, dropped == 1 ? std::string("Undone, but 1 item was no longer there")
                                                    : "Undone, but " + std::to_string(dropped) + " items were no longer there",
                                 6000);
            } else {''', '''            const bool finished = left.pairs.empty();
            if (finished) {
                if (dropped > 0)
                    bridge::note(pane, dropped == 1 ? std::string("Undone, but 1 item was no longer there")
                                                    : "Undone, but " + std::to_string(dropped) + " items were no longer there",
                                 6000);
                else
                    bridge::note(pane, "Undone: " + what, 4000);
            } else {'''),
    ('''    if (ok) {
        // Redoable only while nothing new was done since it started.
        if (was.era == g_era) {''', '''    if (ok) {
        bridge::note(pane, "Undone: " + what, 4000);
        // Redoable only while nothing new was done since it started.
        if (was.era == g_era) {'''),
])

sub('src/journal.cpp', [
    ('''    const int   pane = g_out_pane[id];
''', '''    const int   pane = g_out_pane[id];
    const std::string what = label(it->second);   // (before its pairs are dealt out, below)
'''),
])

sub('src/batch.cpp', [('work::run("batch: cased_name", ', 'work::run("batch: open", ')])
sub('src/win/ops.cpp', [('work::run("ops: item_of", ', 'work::run("ops: run", ')])
sub('src/win/shellmenu.cpp', [('work::run("shellmenu: pump_once", ', 'work::run("shellmenu: context_menu_at", ')])
sub('src/linux/watch_linux.cpp', [
    ('work::run("watch_linux: begin", [this] { run(); });', 'work::run("watch_linux: run", [this] { run(); });'),
    ('work::run("watch_linux: begin", [this] { walk(); });', 'work::run("watch_linux: walk", [this] { walk(); });'),
])

sub('src/bridge.cpp', [
    ('work::run("bridge: start", [folder] { remove_folder_tree(folder); });',
     'work::run("bridge: remove_folder_tree", [folder] { remove_folder_tree(folder); });'),
    # ---- a path on the command line that is not there is said ----
    ('''// Another Filo was started: this one opens its windows.
void open_asked(const std::string& asked)
{
    // (Several, when it was started on several folders: requests_text().)
    dil::post([asked] {
        std::vector<std::string> requests;
        for (size_t at = 0;;) {
            const size_t end = asked.find(kNextMark, at);
            requests.push_back(asked.substr(at, end == std::string::npos ? end : end - at));
            if (end == std::string::npos)
                break;
            at = end + 1;
        }
        request_windows(requests);
    });
}
''', '''// Before a path named on the command line that is not there, in the text a
// second Filo hands over ('?' is in no path): said in the window, not opened.
const char kMissingMark[] = "?not-there:";

// The paths named on the command line that are not there, said in the window
// in front once the windows asked for are up: they were left out without a
// word, and "filo D:\\typo" opened the Start folder as if that had been asked.
void say_missing(const std::vector<std::string>& missing)
{
    if (missing.empty())
        return;
    std::string text = missing.size() == 1 ? "Not found: " + missing[0]
                                           : "Not found: " + missing[0] + " and " + std::to_string(missing.size() - 1) +
                                                 (missing.size() == 2 ? " other path" : " other paths");
    dil::after(kFirstShowHoldMs + 600, [text] { note(-1, text, 10000); });
}

// Another Filo was started: this one opens its windows.
void open_asked(const std::string& asked)
{
    // (Several, when it was started on several folders: requests_text().)
    dil::post([asked] {
        std::vector<std::string> requests, missing;
        const size_t             mark = sizeof kMissingMark - 1;
        for (size_t at = 0;;) {
            const size_t      end = asked.find(kNextMark, at);
            const std::string one = asked.substr(at, end == std::string::npos ? end : end - at);
            if (one.compare(0, mark, kMissingMark) == 0)
                missing.push_back(one.substr(mark));
            else
                requests.push_back(one);
            if (end == std::string::npos)
                break;
            at = end + 1;
        }
        // (Only paths that are not there: a window all the same, as for none named.)
        if (requests.empty())
            requests.push_back(std::string());
        request_windows(requests);
        say_missing(missing);
    });
}
'''),
    ('''// "--min" has the path after it open minimised, "--all-min" every one; a folder
// named both with and without "--min" opens as usual.
std::vector<fx::PathStr> window_requests(const std::vector<std::string>& paths)
{''', '''// "--min" has the path after it open minimised, "--all-min" every one; a folder
// named both with and without "--min" opens as usual.
// `missing`: gets each path that is not there, as it was asked for (say_missing()).
std::vector<fx::PathStr> window_requests(const std::vector<std::string>& paths, std::vector<std::string>* missing = nullptr)
{'''),
    ('''        const uint32_t attrs = os::attrs(long_path(p));
        if (attrs == os::kAttrNone)
            continue;
        const bool dir = (attrs & os::kAttrDir) != 0;
        Want&      w   = want(dir ? p : parent_of(p));''', '''        const uint32_t attrs = os::attrs(long_path(p));
        if (attrs == os::kAttrNone) {
            if (missing)
                missing->push_back(narrow(p));
            continue;
        }
        const bool dir = (attrs & os::kAttrDir) != 0;
        Want&      w   = want(dir ? p : parent_of(p));'''),
    ('''// The windows asked for on the command line; empty for none.
std::vector<fx::PathStr> argument_requests() { return window_requests(dil::platform::arguments()); }

// ...as the one text handed to the Filo that runs (open_asked() reads it).
std::string requests_text()
{
    std::string out;
    for (const fx::PathStr& r : argument_requests()) {
        if (!out.empty())
            out += kNextMark;
        out += narrow(r);
    }
    return out;
}
''', '''// The windows asked for on the command line; empty for none.
std::vector<fx::PathStr> argument_requests(std::vector<std::string>* missing = nullptr)
{
    return window_requests(dil::platform::arguments(), missing);
}

// ...as the one text handed to the Filo that runs (open_asked() reads it):
// the windows, then the paths that are not there, each behind kMissingMark.
std::string requests_text()
{
    std::string              out;
    std::vector<std::string> missing;
    for (const fx::PathStr& r : argument_requests(&missing)) {
        if (!out.empty())
            out += kNextMark;
        out += narrow(r);
    }
    for (const std::string& m : missing) {
        if (!out.empty())
            out += kNextMark;
        out += kMissingMark + m;
    }
    return out;
}
'''),
    ('''    const std::vector<fx::PathStr> args = argument_requests();
    const int                      how  = sessions::start_choice();''',
     '''    std::vector<std::string>       missing;
    const std::vector<fx::PathStr> args = argument_requests(&missing);
    const int                      how  = sessions::start_choice();
    say_missing(missing);'''),
])
