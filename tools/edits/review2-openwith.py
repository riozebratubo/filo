# Review round 2, item 7 (2026-12-28): "Open with" on more items than the
# settings open unasked asks first, where the program is started once for each.
# The edit's record: exact replacements, CRLF kept. Run from the filo folder.
import io

def edit(path, pairs):
    s = io.open(path, encoding='utf-8', newline='').read()
    for a, b in pairs:
        a = a.replace('\n', '\r\n')
        b = b.replace('\n', '\r\n')
        assert s.count(a) == 1, (path, s.count(a), a[:70])
        s = s.replace(a, b)
    io.open(path, 'w', encoding='utf-8', newline='').write(s)

edit('src/openwith.h', [
('''inline bool start(const std::string&, const std::vector<fx::PathStr>&, std::string&) { return false; }
''', '''inline bool start(const std::string&, const std::vector<fx::PathStr>&, std::string&) { return false; }
inline bool one_each(const std::string&) { return false; }
'''),
('''bool start(const std::string& id, const std::vector<fx::PathStr>& paths, std::string& why);
''', '''bool start(const std::string& id, const std::vector<fx::PathStr>& paths, std::string& why);

// Whether start() starts the program `id` once for each item (it takes one
// file at a time), not once for them all: many items are then many programs.
bool one_each(const std::string& id);
'''),
])

edit('src/linux/apps_linux.cpp', [
('''bool start(const std::string& id, const std::vector<PathStr>& paths, std::string& why)
{
    const Entry e = entry(id);
''', '''bool one_each(const std::string& id)
{
    const Entry e = entry(id);
    if (e.file.empty())
        return false;
    bool files = false, several = false;
    exec_takes(exec_words(e.exec), files, several);
    return !several;
}

bool start(const std::string& id, const std::vector<PathStr>& paths, std::string& why)
{
    const Entry e = entry(id);
'''),
])

edit('src/mac/apps_mac.mm', [
('''// Every application in the folders the system keeps them in, by name.
''', '''// (The system hands an application every item in one go.)
bool one_each(const std::string&) { return false; }

// Every application in the folders the system keeps them in, by name.
'''),
])

edit('src/bridge.cpp', [
('''    std::vector<std::pair<fx::PathStr, bool>> open_held;
''', '''    std::vector<std::pair<fx::PathStr, bool>> open_held;
    // ...or, asked about the same way, the items "Open with" starts a program
    // for one by one (openwith::one_each), and that program.
    std::vector<fx::PathStr>                  open_with_held;
    openwith::App                             open_with_app;
'''),
('''    std::vector<std::pair<fx::PathStr, bool>> held;
    held.swap(p->open_held);
''', '''    if (!p->open_with_held.empty()) {
        std::vector<fx::PathStr> paths;
        paths.swap(p->open_with_held);
        std::string why;
        if (!openwith::start(p->open_with_app.id, paths, why))
            note(pane, "Could not start " + p->open_with_app.name + (why.empty() ? "" : ": " + why), 5000);
        return;
    }
    std::vector<std::pair<fx::PathStr, bool>> held;
    held.swap(p->open_held);
'''),
('''    const Listing& l = shown(*p);
    p->open_held.clear();
    for (int r : rows)
        if (r >= 0 && r < (int)p->order.size()) {
            const Entry& e = l.entries[p->order[(size_t)r]];
''', '''    const Listing& l = shown(*p);
    p->open_held.clear();
    p->open_with_held.clear();
    p->st.openAskWith.clear();
    for (int r : rows)
        if (r >= 0 && r < (int)p->order.size()) {
            const Entry& e = l.entries[p->order[(size_t)r]];
'''),
('''void open_with(int pane, int index, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || index < 0 || (size_t)index >= g_open_with.size())
        return;
    const std::vector<fx::PathStr> paths = paths_of(*p, rows);
    if (paths.empty())
        return;
    std::string why;
    if (!openwith::start(g_open_with[(size_t)index].id, paths, why))
        note(pane, "Could not start " + g_open_with[(size_t)index].name + (why.empty() ? "" : ": " + why), 5000);
}
''', '''// `paths` opened with `app` -- asked first (the window's "Open them all?",
// answered by open_held()) when they are more than the settings open unasked
// ("ops.openAskCount"; 0: never) and the program is started once for each:
// two thousand pictures were two thousand programs, at once and unasked.
// False when it was to start now and could not (said in the status line).
bool start_with(int pane, const openwith::App& app, const std::vector<fx::PathStr>& paths)
{
    Pane*     p    = find(pane);
    const int most = cfg::i("ops.openAskCount");
    if (p && most > 0 && (int)paths.size() > most && openwith::one_each(app.id)) {
        p->open_held.clear();
        p->open_with_held   = paths;
        p->open_with_app    = app;
        p->st.openAskWith   = app.name;
        p->st.openAskCount  = (int)paths.size();
        ++p->st.openAskSerial;
        return true;
    }
    std::string why;
    if (openwith::start(app.id, paths, why))
        return true;
    note(pane, "Could not start " + app.name + (why.empty() ? "" : ": " + why), 5000);
    return false;
}

void open_with(int pane, int index, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || index < 0 || (size_t)index >= g_open_with.size())
        return;
    const std::vector<fx::PathStr> paths = paths_of(*p, rows);
    if (paths.empty())
        return;
    const openwith::App app = g_open_with[(size_t)index];
    start_with(pane, app, paths);
}
'''),
('''    const openwith::App app = g_other_shown[(size_t)index];
    std::string         why;
    if (!openwith::start(app.id, g_other_paths, why)) {
        note(g_other_pane, "Could not start " + app.name + (why.empty() ? "" : ": " + why), 5000);
        return false;
    }
''', '''    const openwith::App app = g_other_shown[(size_t)index];
    std::string         why;
    if (!start_with(g_other_pane, app, g_other_paths))
        return false;
'''),
])

edit('ui/globals.dil', [
('''    openAskSerial: int
    openAskCount: int
''', '''    openAskSerial: int
    openAskCount: int
    // ...and, when it is "Open with" that asks, the program started once for each ("": Enter's).
    openAskWith: string
'''),
])

edit('ui/browser.dil', [
('''            text: dTr("%1 items are selected: every file is opened, and every folder in a window of its own.").arg(win.st.openAskCount)
''', '''            text: win.st.openAskWith != ""
                ? dTr("%1 items are selected: %2 takes one at a time, and is started once for each of them.").arg(win.st.openAskCount).arg(win.st.openAskWith)
                : dTr("%1 items are selected: every file is opened, and every folder in a window of its own.").arg(win.st.openAskCount)
'''),
])
print('ok')
