# The edit that gave Filo's taskbar button its own menu on Windows (a jump
# list of the pinned and the recent folders, src/win/jumplist.cpp): the
# declaration, the capability, the setting, the session's notice and the
# bridge's follower. Kept as the edit's record; run once, from the
# repository's top.
import io


class F:
    def __init__(self, path):
        self.path = path
        self.s = io.open(path, encoding='utf-8', newline='').read()
        self.crlf = '\r\n' in self.s
        self.s = self.s.replace('\r\n', '\n')

    def sub(self, old, new):
        n = self.s.count(old)
        assert n == 1, (self.path, n, old[:70])
        self.s = self.s.replace(old, new)

    def save(self):
        out = self.s.replace('\n', '\r\n') if self.crlf else self.s
        io.open(self.path, 'w', encoding='utf-8', newline='').write(out)


f = F('src/bridge_os.h')
f.sub('''// ---- windows and keys ---------------------------------------------------------------
''', '''// ---- the taskbar button's own menu --------------------------------------------------

// Where os::caps().jumpList: the menu of Filo's button on the taskbar lists
// `pins` and then `recent` (folders a "filo <folder>" opens; one said twice
// is listed once), each opening a window on it. Both empty: no list. Written
// on a thread of its own; any thread.
void jump_list(const std::vector<PathStr>& pins, const std::vector<PathStr>& recent);

// ---- windows and keys ---------------------------------------------------------------
''')
f.save()

f = F('src/os.h')
f.sub('''    bool taskbarPerWindow = false;  // a job's progress on each window's own button
''', '''    bool taskbarPerWindow = false;  // a job's progress on each window's own button
    bool jumpList        = false;   // the taskbar button has a menu of folders to fill (bridge_os.h jump_list)
''')
f.save()

f = F('src/win/os_win.cpp')
f.sub('''        w.taskbarPerWindow = true;
''', '''        w.taskbarPerWindow = true;
        w.jumpList         = true;
''')
f.save()

f = F('src/posix/windows_posix.cpp')
f.sub('''    return -1;
}

} // namespace sys
} // namespace bridge
} // namespace fx
''', '''    return -1;
}

// Windows' (os::caps().jumpList is off here: never asked).
void jump_list(const std::vector<PathStr>&, const std::vector<PathStr>&) {}

} // namespace sys
} // namespace bridge
} // namespace fx
''')
f.save()

f = F('CMakeLists.txt')
f.sub('''    src/win/perms_win.cpp
''', '''    src/win/perms_win.cpp
    src/win/jumplist.cpp
''')
f.save()

f = F('src/config.cpp')
f.sub('''    { "nav.return", "General",''', '''    { "ui.jumpList", "General", "Pinned and recent folders in the taskbar button's menu", "A right click on Filo's taskbar button lists the pinned folders and the folders gone to last; picking one opens a window on it. Off: Filo's list is taken away.", Bool, 1, 0, 0, "" },
    { "nav.return", "General",''')
f.sub('''        { "tree.places", &os::Caps::shellPlaces },
''', '''        { "tree.places", &os::Caps::shellPlaces },
        // The taskbar button's own menu.
        { "ui.jumpList", &os::Caps::jumpList },
''')
f.save()

f = F('src/session.h')
f.sub('''void load();

// The lowest number no open window has''', '''void load();

// `fn` is called on the frame thread a moment after anything kept here
// changed (as it is saved): for what follows the pins or the Recent list
// outside Filo's windows.
void on_changed(void (*fn)());

// The lowest number no open window has''')
f.save()

f = F('src/session.cpp')
f.sub('''void save_soon()
{
    g_save.cancel();
    g_save = dil::after(700, [] {
''', '''void (*g_on_changed)() = nullptr;

void save_soon()
{
    g_save.cancel();
    g_save = dil::after(700, [] {
        if (g_on_changed)
            g_on_changed();
''')
f.s = f.s.rstrip('\n')
assert f.s.endswith('} // namespace session') or '} // namespace session' in f.s[-200:], f.s[-200:]
at = f.s.rindex('} // namespace session')
f.s = f.s[:at] + '''void on_changed(void (*fn)()) { g_on_changed = fn; }

''' + f.s[at:] + '\n'
f.save()

f = F('src/bridge.cpp')
f.sub('''bool markable(const fx::PathStr& dir)
{
    return !dir.empty() && !mtp::is_mtp(dir) && !shellfolder::is_shell(dir) && !is_server(dir) && !bin::in_bin(dir);
}
''', '''bool markable(const fx::PathStr& dir)
{
    return !dir.empty() && !mtp::is_mtp(dir) && !shellfolder::is_shell(dir) && !is_server(dir) && !bin::in_bin(dir);
}

// ---- the taskbar button's own menu (src/bridge_os.h jump_list) ----------------------
// The pinned folders and the newest of the recent ones that a "filo <folder>"
// opens: a disk's or a share's, not a phone's or a place of the shell's.
// Written when the lists it shows changed (session::on_changed) or the
// setting ui.jumpList did. Not by a Filo named with --instance: the list is
// kept by the exe's path, and it would write over the one in use.
bool                     g_named_instance = false;
bool                     g_jump_sent      = false;   // the two below are what the button shows
std::vector<fx::PathStr> g_jump_pins, g_jump_recent;

void jump_list_follow()
{
    if (!os::caps().jumpList || g_named_instance)
        return;
    constexpr size_t         kMost = 20;
    std::vector<fx::PathStr> pins, recent;
    if (cfg::b("ui.jumpList")) {
        for (const fx::PathStr& f : session::pins())
            if (markable(f) && pins.size() < kMost)
                pins.push_back(f);
        for (const fx::PathStr& f : session::recents())
            if (markable(f) && recent.size() < kMost)
                recent.push_back(f);
    }
    if (!g_jump_sent) {
        g_jump_sent = true;
        // Switched off before this Filo started: its list was taken away then.
        if (pins.empty() && recent.empty())
            return;
    } else if (pins == g_jump_pins && recent == g_jump_recent) {
        return;
    }
    g_jump_pins   = pins;
    g_jump_recent = recent;
    sys::jump_list(pins, recent);
}
''')
f.sub('''        if (a.compare(0, 11, "--instance=") == 0 && a.size() > 11)
            sys::name_instance(widen(a.substr(11)));
''', '''        if (a.compare(0, 11, "--instance=") == 0 && a.size() > 11) {
            sys::name_instance(widen(a.substr(11)));
            g_named_instance = true;
        }
''')
f.sub('''    sessions::load();   // (after push_settings(): its times are written as the settings say)
''', '''    sessions::load();   // (after push_settings(): its times are written as the settings say)
    session::on_changed(&jump_list_follow);
    jump_list_follow();
''')
f.sub('''    if (all || key == "ops.taskbarProgress")
        jobs::refresh_bars();
''', '''    if (all || key == "ops.taskbarProgress")
        jobs::refresh_bars();
    // The taskbar button's menu of folders switched on or off.
    if (key == "ui.jumpList")
        jump_list_follow();
''')
f.save()
print('done')
