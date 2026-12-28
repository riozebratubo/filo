# Review round 2, item 17 (2026-12-28): the clipboard is looked at every 700 ms
# only while a window of Filo's has the keyboard; with none, the look comes
# every 2.5 s and asks nothing of the clipboard. The edit's record. Run from
# the filo folder.
import io

def edit(path, pairs):
    s = io.open(path, encoding='utf-8', newline='').read()
    for a, b in pairs:
        a = a.replace('\n', '\r\n')
        b = b.replace('\n', '\r\n')
        assert s.count(a) == 1, (path, s.count(a), a[:70])
        s = s.replace(a, b)
    io.open(path, 'w', encoding='utf-8', newline='').write(s)

edit('src/linux/bridge_linux.cpp', [
('''    g_clip_seen = offered();
    g_clip_watch.cancel();
    // Only while a window of Filo's has the keyboard: Paste is nobody's to
    // press otherwise, and on X11 each look is a question put to the program
    // that owns the clipboard, waited for on this thread. (clip_serial() looks
    // by itself whenever it is asked.)
    g_clip_watch = dil::every(700, [] {
        if (dil::windows::active())
            clip_look();
    });
}
''', '''    g_clip_seen = offered();
    clip_tick();
}
'''),
('''// (bridge_os.h's listen_clipboard(): from here on the clipboard is watched.)
void clip_watch()
''', '''namespace {

// Looked at only while a window of Filo's has the keyboard: Paste is nobody's
// to press otherwise, and on X11 each look is a question put to the program
// that owns the clipboard, waited for on this thread. (clip_serial() looks by
// itself whenever it is asked.) With no such window the next look is further
// off: a Filo left behind other programs woke up every 700 ms for nothing.
void clip_tick()
{
    const bool ours = dil::windows::app_active();
    if (ours)
        clip_look();
    g_clip_watch.cancel();
    g_clip_watch = dil::after(ours ? 700 : 2500, [] { clip_tick(); });
}

} // namespace

// (bridge_os.h's listen_clipboard(): from here on the clipboard is watched.)
void clip_watch()
'''),
])

edit('src/mac/bridge_mac.mm', [
('''    g_clip_seen = NSPasteboard.generalPasteboard.changeCount;
    g_clip_watch.cancel();
    g_clip_watch = dil::every(700, [] { clip_look(); });
}
''', '''    g_clip_seen = NSPasteboard.generalPasteboard.changeCount;
    clip_tick();
}
'''),
('''// (bridge_os.h's listen_clipboard(): from here on the clipboard is watched.)
void clip_watch()
''', '''namespace {

// Looked at often only while a window of Filo's has the keyboard (Paste is
// nobody's to press otherwise; clip_serial() looks by itself whenever it is
// asked): a Filo left behind other programs woke up every 700 ms for nothing.
void clip_tick()
{
    const bool ours = dil::windows::app_active();
    if (ours)
        clip_look();
    g_clip_watch.cancel();
    g_clip_watch = dil::after(ours ? 700 : 2500, [] { clip_tick(); });
}

} // namespace

// (bridge_os.h's listen_clipboard(): from here on the clipboard is watched.)
void clip_watch()
'''),
])
print('ok')
