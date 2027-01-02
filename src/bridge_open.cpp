// See src/bridge.h. The windows asked for from outside: the command line's folders and files,
// a second Filo's, many at once asked about first.
// (Cut out of src/bridge.cpp as it was; what it shares with that file is
// src/bridge_impl.h.)

#include "src/bridge_impl.h"

namespace fx {
namespace bridge {

namespace impl {

// Between two windows' folders, where one text carries several to the Filo that
// runs: a control character, which is in no Windows name and in none anyone types.
const char kNextMark = '\x1e';

// The windows held until the question about them is answered (ask_windows()).
std::vector<std::string> g_windows_held;

// Whether `n` windows asked for at once are more than Filo opens unasked
// ("ops.openAskCount"; 0: never asked).
bool too_many_windows(size_t n)
{
    const int most = cfg::i("ops.openAskCount");
    return most > 0 && n > (size_t)most;
}

// Asked before they open, in a window of its own: at a start there is no other.
// More asked for while the question is up are added to it.
void ask_windows(const std::vector<std::string>& requests)
{
    static int serial = 0;
    g_windows_held.insert(g_windows_held.end(), requests.begin(), requests.end());
    ui::Fx::set_windowsAsked((int)g_windows_held.size());
    ui::Fx::set_windowsAskSerial(++serial);
}

void request_windows(const std::vector<std::string>& requests)
{
    if (too_many_windows(requests.size()))
        ask_windows(requests);
    else
        for (const std::string& r : requests)
            request_window(r);
}

// Before a path named on the command line that is not there, in the text a
// second Filo hands over ('?' is in no path): said in the window, not opened.
const char kMissingMark[] = "?not-there:";

// Before a mistyped option among the paths that are not there (window_requests()):
// a control character, which is in no path anyone names.
const char kOptionMark = '\x01';

// The paths named on the command line that are not there, said in the window
// in front once the windows asked for are up: they were left out without a
// word, and "filo D:\typo" opened the Start folder as if that had been asked.
// A mistyped option among them (behind kOptionMark) is said the same way:
// "--allmin" was passed over, and the windows opened as if it had not been there.
void say_missing(const std::vector<std::string>& all)
{
    std::vector<std::string> missing, options;
    for (const std::string& m : all)
        if (!m.empty() && m[0] == kOptionMark)
            options.push_back(m.substr(1));
        else
            missing.push_back(m);
    std::string text;
    if (!missing.empty())
        text = missing.size() == 1 ? "Not found: " + missing[0]
                                   : "Not found: " + missing[0] + " and " + std::to_string(missing.size() - 1) +
                                         (missing.size() == 2 ? " other path" : " other paths");
    for (const std::string& o : options)
        text += (text.empty() ? "" : ". ") + ("Not an option: " + o);
    if (text.empty())
        return;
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

// The folder Filo was started in (leave_start_folder()): what a relative path
// on the command line is taken from.
fx::PathStr g_start_dir;

// What stands between a folder and each file to select in it, where one text
// carries them all (window_requests() to take_names()): '|', which is in no
// Windows name. Where a name may hold it ("/data/a|b" opened "/data/a" and looked
// for "b"), the unit separator instead, which no name anyone types has.
const fx::Char kPickMark = fx::kDrivePaths ? FX_T('|') : FX_T('\x1f');

// Before a folder, how its window opens ('?' is in no path): minimised, or
// made the active one once the others are up (window_requests() to new_pane()).
extern const fx::Char kMinimizedMark[] = FX_T("?minimized:");
extern const fx::Char kFrontMark[]     = FX_T("?in-front:");

// Whether `asked` starts with `mark`, which is then taken off it.
bool take_mark(fx::PathStr& asked, const fx::Char* mark)
{
    const size_t n = fx::tlen(mark);
    if (asked.compare(0, n, mark) != 0)
        return false;
    asked.erase(0, n);
    return true;
}

// The windows that show `paths`: one a folder, in the order they are named,
// each "folder" or "folder|name|name" -- a file is its folder with it selected,
// and the files of one folder are selected together. What is not there is left out.
// "--min" has the path after it open minimised, "--all-min" every one; a folder
// named both with and without "--min" opens as usual. "--" ends the options:
// what follows is a path, whatever it begins with (a folder called "--x"
// could not be named). Any other option is not Filo's (DIL's own, the
// system's) and is passed over; one that is a slip of Filo's own is said.
// `missing`: gets each path that is not there, as it was asked for, and each
// mistyped option (say_missing()).
std::vector<fx::PathStr> window_requests(const std::vector<std::string>& paths, std::vector<std::string>* missing = nullptr)
{
    struct Want
    {
        fx::PathStr folder;
        fx::PathStr names;   // "|name|name"
        bool        minimized = true;   // every path that asks for it says so
    };
    std::vector<Want> wants;
    // (Up to a "--": after it "--all-min" is a path's name.)
    const auto        options_end = std::find(paths.begin(), paths.end(), "--");
    const bool        all_min     = std::find(paths.begin(), options_end, "--all-min") != options_end;
    bool              next_min = false, ended = false;
    const auto        want = [&](const fx::PathStr& folder) -> Want& {
        for (Want& w : wants)
            if (os::same_text(w.folder.c_str(), (int)w.folder.size(), folder.c_str(), (int)folder.size()))
                return w;
        wants.push_back({ folder, fx::PathStr() });
        return wants.back();
    };
    for (const std::string& a : paths) {
        if (a.empty())
            continue;
        if (!ended) {
            const cmdline::Option o = cmdline::option_of(a);
            if (o.kind == cmdline::Arg::End)
                ended = true;
            else if (o.kind == cmdline::Arg::Min)
                next_min = true;
            else if (o.kind == cmdline::Arg::Mistyped && missing)
                missing->push_back(kOptionMark + a + " (" + o.meant + "?)");
            if (o.kind != cmdline::Arg::Path)
                continue;
        }
        const bool min = std::exchange(next_min, false) || all_min;
        // (A relative one -- "filo .", "filo sub" -- from where Filo was started.)
        fx::PathStr p = clean_path(widen(a), g_start_dir, false);
        if (shellfolder::is_shell(p) || is_server(p)) {
            want(p).minimized &= min;   // a place the shell shows: "::{20D04FE0-...}", "shell:..."; a server's shares
            continue;
        }
        const uint32_t attrs = os::attrs(long_path(p));
        if (attrs == os::kAttrNone) {
            if (missing)
                missing->push_back(narrow(p));
            continue;
        }
        const bool dir = (attrs & os::kAttrDir) != 0;
        Want&      w   = want(dir ? p : parent_of(p));
        w.minimized &= min;
        if (!dir)
            w.names += kPickMark + leaf_name(p);
    }
    // Some minimised and some not: a window shown minimised takes the activation
    // too, so the last of the others is made the active one after them.
    size_t front = wants.size();
    bool   any   = false;
    for (size_t i = 0; i < wants.size(); ++i)
        if (wants[i].minimized)
            any = true;
        else
            front = i;
    std::vector<fx::PathStr> out;
    for (size_t i = 0; i < wants.size(); ++i) {
        const Want& w = wants[i];
        out.push_back((w.minimized ? kMinimizedMark : any && i == front ? kFrontMark : FX_T("")) + w.folder + w.names);
    }
    return out;
}

// The windows asked for on the command line; empty for none.
std::vector<fx::PathStr> argument_requests(std::vector<std::string>* missing)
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

// "folder|name|name" taken apart: the folder is left in `asked`.
std::vector<fx::PathStr> take_names(fx::PathStr& asked)
{
    std::vector<fx::PathStr> names;
    size_t                   bar = asked.find(kPickMark);
    const size_t             end = bar;
    while (bar != fx::PathStr::npos) {
        const size_t next = asked.find(kPickMark, bar + 1);
        names.push_back(asked.substr(bar + 1, next == fx::PathStr::npos ? next : next - bar - 1));
        bar = next;
    }
    if (end != fx::PathStr::npos)
        asked.erase(end);
    return names;
}

// `names` selected in the folder `p` was just sent to, once it is read.
void want_names(Pane& p, const std::vector<fx::PathStr>& names)
{
    if (names.size() == 1) {
        p.want_name   = names[0];
        p.want_path   = join(p.path, names[0].data(), (int)names[0].size());
        p.want_rename = false;
        p.want_at     = false;
        p.want_timed  = true;
        p.want_due    = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    } else if (!names.empty()) {
        // Those the folder shows when its read ends: they were there already,
        // so one that is hidden is not waited for (due at once).
        p.want_many     = names;
        p.want_many_due = std::chrono::steady_clock::time_point();
    }
}

} // namespace impl

void open_paths(const std::vector<std::string>& paths, int into)
{
    std::vector<fx::PathStr> requests = window_requests(paths);
    if (too_many_windows(requests.size())) {
        std::vector<std::string> held;
        for (const fx::PathStr& r : requests)
            held.push_back(narrow(r));
        ask_windows(held);
        return;
    }
    for (fx::PathStr& r : requests) {
        Pane* p = find(into);
        into    = -1;   // (the first alone)
        if (!p || p->closed) {
            request_window(narrow(r));
            continue;
        }
        const std::vector<fx::PathStr> names = take_names(r);
        navigate(*p, fx::kDrivePaths ? r : real_case(r), true);
        want_names(*p, names);
    }
}

void answer_windows(bool open)
{
    std::vector<std::string> held;
    held.swap(g_windows_held);
    if (held.empty())
        return;
    if (open)
        for (const std::string& r : held)
            request_window(r);
    ui::Fx::set_windowsAsked(0);
    // Cancelled, and Filo was started for them alone: it ends, the last
    // session's windows kept as they were (unless jobs still run).
    if (open_windows() == 0 && !(g_background && jobs::any()))
        quit();
}

} // namespace bridge
} // namespace fx
