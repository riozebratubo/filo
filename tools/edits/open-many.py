"""Several files and folders on the command line: one window a folder, the files
of one folder selected together in its window. The record of that edit.

    python tools/edits/open-many.py          from Filo's folder; --dry counts only

Each old text must be there exactly once (the sources are CRLF; the texts here are LF).
"""
import sys

E = {}

E["src/bridge.cpp"] = [
("""void open_asked(const std::string& path)
{
    dil::post([path] { request_window(path); });
}
""", """void open_asked(const std::string& asked)
{
    // (Several, when it was started on several folders: requests_text().)
    dil::post([asked] {
        for (size_t at = 0;;) {
            const size_t end = asked.find(kNextMark, at);
            request_window(asked.substr(at, end == std::string::npos ? end : end - at));
            if (end == std::string::npos)
                break;
            at = end + 1;
        }
    });
}
"""),
("""// Another Filo was started: this one opens its window.
void open_asked(const std::string& asked)
""", """// Between two windows' folders, where one text carries several to the Filo that
// runs: a control character, which is in no Windows name and in none anyone types.
const char kNextMark = '\\x1e';

// Another Filo was started: this one opens its window.
void open_asked(const std::string& asked)
"""),
("""// The folder named on the command line, absolute; empty for none.
// What stands between a folder and the file to select in it, where one text
// carries both (argument_path() to new_pane()): '|', which is in no Windows
// name. Where a name may hold it ("/data/a|b" opened "/data/a" and looked for
// "b"), the unit separator instead, which no name anyone types has.
const fx::Char kPickMark = fx::kDrivePaths ? FX_T('|') : FX_T('\\x1f');

fx::PathStr argument_path()
{
    for (const std::string& a : dil::platform::arguments()) {
""", """// What stands between a folder and each file to select in it, where one text
// carries them all (window_requests() to take_names()): '|', which is in no
// Windows name. Where a name may hold it ("/data/a|b" opened "/data/a" and looked
// for "b"), the unit separator instead, which no name anyone types has.
const fx::Char kPickMark = fx::kDrivePaths ? FX_T('|') : FX_T('\\x1f');

// The windows that show `paths`: one a folder, in the order they are named,
// each "folder" or "folder|name|name" -- a file is its folder with it selected,
// and the files of one folder are selected together. What is not there is left out.
std::vector<fx::PathStr> window_requests(const std::vector<std::string>& paths)
{
    struct Want
    {
        fx::PathStr folder;
        fx::PathStr names;   // "|name|name"
    };
    std::vector<Want> wants;
    const auto        want = [&](const fx::PathStr& folder) -> Want& {
        for (Want& w : wants)
            if (os::same_text(w.folder.c_str(), (int)w.folder.size(), folder.c_str(), (int)folder.size()))
                return w;
        wants.push_back({ folder, fx::PathStr() });
        return wants.back();
    };
    for (const std::string& a : paths) {
"""),
("""        if (shellfolder::is_shell(p) || is_server(p))
            return p;   // a place the shell shows: "::{20D04FE0-...}", "shell:..."; a server's shares
        const uint32_t attrs = os::attrs(long_path(p));
        if (attrs == os::kAttrNone)
            continue;
        if (attrs & os::kAttrDir)
            return p;
        // A file: its folder, with it selected (new_pane() reads "folder|name").
        return parent_of(p) + kPickMark + leaf_name(p);
    }
    return fx::PathStr();
}
""", """        if (shellfolder::is_shell(p) || is_server(p)) {
            want(p);   // a place the shell shows: "::{20D04FE0-...}", "shell:..."; a server's shares
            continue;
        }
        const uint32_t attrs = os::attrs(long_path(p));
        if (attrs == os::kAttrNone)
            continue;
        if (attrs & os::kAttrDir)
            want(p);
        else
            want(parent_of(p)).names += kPickMark + leaf_name(p);
    }
    std::vector<fx::PathStr> out;
    for (const Want& w : wants)
        out.push_back(w.folder + w.names);
    return out;
}

// The windows asked for on the command line; empty for none.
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
"""),
("sys::leave_start_folder();   // (before argument_path(), which reads what it kept)",
 "sys::leave_start_folder();   // (before requests_text(), which reads what it kept)"),
("sys::be_the_instance([] { return narrow(argument_path()); })", "sys::be_the_instance(&requests_text)"),
("""std::string start_path()
{
    const fx::PathStr arg = argument_path();
    if (!arg.empty())
        return narrow(arg);
    return narrow(default_folder());
}
""", """std::string start_path() { return narrow(default_folder()); }
"""),
("""void request_window_from(int pane, const std::string& path)
""", """void open_paths(const std::vector<std::string>& paths, int into)
{
    for (fx::PathStr& r : window_requests(paths)) {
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

void request_window_from(int pane, const std::string& path)
"""),
("""    // When Filo starts: the windows closed last (given no folder), or the
    // loaded session's -- given a folder, only with auto-save on, the folder
    // then one more window (main.dil opens start_path() when this is empty).
    const fx::PathStr  arg = argument_path();
    const int          how = sessions::start_choice();
    if (how == 1 && arg.empty()) {
""", """    // When Filo starts: the windows closed last (given no folder), or the
    // loaded session's -- given folders, only with auto-save on, theirs then
    // more windows (main.dil opens start_path() when this is empty).
    const std::vector<fx::PathStr> args = argument_requests();
    const int                      how  = sessions::start_choice();
    if (how == 1 && args.empty()) {
"""),
("""    if (how == 2 && (arg.empty() || cfg::b("sessions.autoSave"))) {
        out = sessions::start_windows();
        if (!out.empty() && !arg.empty())
            out.push_back(narrow(arg));
    }
    return out;
""", """    if (how == 2 && (args.empty() || cfg::b("sessions.autoSave")))
        out = sessions::start_windows();
    for (const fx::PathStr& a : args)
        out.push_back(narrow(a));
    return out;
"""),
("""    // "folder|name" (argument_path(): a file named on the command line): the
    // folder, with the file selected in it. '|' is in no Windows name.
    fx::PathStr        file;
    const size_t       bar   = asked.find(kPickMark);
    if (bar != fx::PathStr::npos) {
        file = asked.substr(bar + 1);
        asked.erase(bar);
    }
    fx::PathStr start""", """    // "folder|name|name" (window_requests(): files named on the command line):
    // the folder, with the files selected in it.
    const std::vector<fx::PathStr> names = take_names(asked);
    fx::PathStr start"""),
("""    navigate(ref, start, false);
    if (!file.empty()) {
        ref.want_name   = file;
        ref.want_path   = join(start, file.data(), (int)file.size());
        ref.want_rename = false;
        ref.want_at     = false;
        ref.want_timed  = true;
        ref.want_due    = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    }
    return ref.id;
""", """    navigate(ref, start, false);
    want_names(ref, names);
    return ref.id;
"""),
("""    stop_hashes(p);
    p.want_name.clear();
    p.want_path.clear();
""", """    stop_hashes(p);
    p.want_many.clear();   // (names of the folder left)
    p.want_name.clear();
    p.want_path.clear();
"""),
]

E["src/bridge.h"] = [
("""std::string start_path();
// Says Fx.openRequested(path): the host window makes the window.
void request_window(const std::string& path);
""", """// What a window shows when Filo starts with none to reopen and none asked for.
std::string start_path();
// Says Fx.openRequested(path): the host window makes the window.
void request_window(const std::string& path);
// Windows on `paths` (absolute): one a folder, the files of one folder selected
// together in its window. The first goes into the window `into`, unless -1.
void open_paths(const std::vector<std::string>& paths, int into);
"""),
("""// The folders of the last session's windows, when they are to be reopened.
""", """// The windows Filo starts with: the last session's, when they are to be
// reopened, and those asked for on the command line.
"""),
]

E["src/bridge_os.h"] = [
("""// handed `path()` -- the folder this one was started on, UTF-8, asked only
// then -- to open a window on, and this one is to end. True: this one is the
""", """// handed `path()` -- the folders this one was started on, as one text (UTF-8,
// bridge.cpp requests_text()), asked only then -- to open windows on, and this
// one is to end. True: this one is the
"""),
("""    // Another Filo was started: a window on `path` (UTF-8; "" for none named).
""", """    // Another Filo was started: the text its be_the_instance() handed over
    // ("" for no folder named).
"""),
]

READ_OLD = """        // One message a connection: the folder, to the other end's close.
"""
READ_NEW = """        // One message a connection: the folders, to the other end's close. (As
        // long as a command line gets: cut short, its last name was another's.)
"""
CAP = ("while (text.size() < 65536 && ::poll", "while (text.size() < (8u << 20) && ::poll")
E["src/linux/bridge_linux.cpp"] = [(READ_OLD, READ_NEW), CAP]

E["src/mac/bridge_mac.mm"] = [
(READ_OLD, READ_NEW), CAP,
("""        // Filo started for it: the folder goes into the window the start
        // made, where that is the only one -- not into a second beside it.
        const std::vector<int> panes = open_panes();
        if (since_process_ms() < 5000 && panes.size() == 1) {
            go(panes[0], path);
            return;
        }
        void (*open)(const std::string&) = nullptr;
        {
            std::lock_guard<std::mutex> g(g_events_m);
            if (g_listening)
                open = g_events.open;
        }
        if (open)
            open(path);
    });
""", """        // Several opened at once come one after the other: taken together, so
        // the files of one folder share its window.
        static std::vector<std::string> handed;
        handed.push_back(path);
        if (handed.size() > 1)
            return;
        dil::post([] {
            std::vector<std::string> paths;
            paths.swap(handed);
            // Filo started for them: the first folder goes into the window the
            // start made, where that is the only one -- not into a second
            // beside it. (Once: the next ones would each take its place.)
            static bool            taken = false;
            const std::vector<int> panes = open_panes();
            const bool             into  = !taken && since_process_ms() < 5000 && panes.size() == 1;
            taken                        = true;
            open_paths(paths, into ? panes[0] : -1);
        });
    });
"""),
]

E["main.cpp"] = [
("""//     filo.exe D:\\dev          a window on that folder (a file: on its folder)
""", """//     filo.exe D:\\dev          a window on that folder (a file: on its folder,
//                              the file selected)
//     filo.exe D:\\a D:\\b\\x D:\\b\\y   several: a window a folder, the files of one
//                              folder selected together
"""),
]

E["README.md"] = [
("""## Keys (defaults)
""", """## From the command line

```
filo.exe D:\\photos                       a window on that folder
filo.exe D:\\photos\\a.jpg                 its folder, with the file selected
filo.exe D:\\music D:\\photos\\a.jpg D:\\photos\\b.jpg
```

Given several, Filo opens one window per folder, and files from the same folder are selected together in its window. Paths that do not exist are skipped. If Filo is already running, it opens the windows.

---

## Keys (defaults)
"""),
]

dry = "--dry" in sys.argv
out = {}
for path, edits in E.items():
    with open(path, encoding="utf-8", newline="") as f:
        s = f.read()
    for old, new in edits:
        old, new = old.replace("\n", "\r\n"), new.replace("\n", "\r\n")
        n = s.count(old)
        if n != 1:
            sys.exit(f"{path}: {n} times, not once:\n{old}")
        s = s.replace(old, new)
    out[path] = s
    print(path, len(edits))
if not dry:
    for path, s in out.items():
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(s)
