"""Filo started on more folders than "ops.openAskCount": asked first, in a window of
its own (there may be no other yet), Cancel the default. The record of that edit;
it goes on from open-many.py.

    python tools/edits/open-many-ask.py          from Filo's folder; --dry counts only
"""
import sys

E = {}

E["src/bridge.cpp"] = [
("""// Another Filo was started: this one opens its window.
void open_asked(""", """// The windows held until the question about them is answered (ask_windows()).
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

// Another Filo was started: this one opens its windows.
void open_asked("""),
("""        for (size_t at = 0;;) {
            const size_t end = asked.find(kNextMark, at);
            request_window(asked.substr(at, end == std::string::npos ? end : end - at));
            if (end == std::string::npos)
                break;
            at = end + 1;
        }
""", """        std::vector<std::string> requests;
        for (size_t at = 0;;) {
            const size_t end = asked.find(kNextMark, at);
            requests.push_back(asked.substr(at, end == std::string::npos ? end : end - at));
            if (end == std::string::npos)
                break;
            at = end + 1;
        }
        request_windows(requests);
"""),
("""        if (g_background && open_windows() == 0)
            quit();
    });
""", """        if (g_background && open_windows() == 0 && g_windows_held.empty())
            quit();
    });
"""),
("""    for (fx::PathStr& r : window_requests(paths)) {
        Pane* p = find(into);
""", """    std::vector<fx::PathStr> requests = window_requests(paths);
    if (too_many_windows(requests.size())) {
        std::vector<std::string> held;
        for (const fx::PathStr& r : requests)
            held.push_back(narrow(r));
        ask_windows(held);
        return;
    }
    for (fx::PathStr& r : requests) {
        Pane* p = find(into);
"""),
("""void request_window_from(int pane, const std::string& path)
""", """void answer_windows(bool open)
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

void request_window_from(int pane, const std::string& path)
"""),
("""    for (const fx::PathStr& a : args)
        out.push_back(narrow(a));
    return out;
}
""", """    std::vector<std::string> asked;
    for (const fx::PathStr& a : args)
        asked.push_back(narrow(a));
    if (too_many_windows(asked.size()))
        ask_windows(asked);
    else
        out.insert(out.end(), asked.begin(), asked.end());
    return out;
}
"""),
]

E["src/bridge.h"] = [
("""void open_paths(const std::vector<std::string>& paths, int into);
""", """void open_paths(const std::vector<std::string>& paths, int into);
// The question about many windows asked for at once (Fx.windowsAsked of them)
// answered: they are opened, or let go of.
void answer_windows(bool open);
"""),
("""// reopened, and those asked for on the command line.
""", """// reopened, and those asked for on the command line (unless they are so many
// that they are asked about first: Fx.windowsAsked).
"""),
]

E["src/config.cpp"] = [
('With more items than this, Filo asks first. 0: never asks.", Int, 10, 0, 100000',
 'With more items than this, Filo asks first; so it does when it is started on more folders than this. 0: never asks.", Int, 10, 0, 100000'),
]

E["ui/globals.dil"] = [
("""    readonly property bool canPaste: false
""", """    readonly property bool canPaste: false
    // Windows asked for at once (the command line's folders), more than Filo
    // opens unasked: how many wait for the answer (0: none asked about), and a
    // number moved each time it is asked (ui/progress.dil ManyWindow).
    readonly property int windowsAsked: 0
    readonly property int windowsAskSerial: 0
    function answerWindows(open: bool) native { fx::bridge::answer_windows(open); }
"""),
]

E["ui/main.dil"] = [
("""        } else {
            host.open(Fx.startPath())
        }
    }
""", """        } else if Fx.windowsAsked == 0 {
            host.open(Fx.startPath())
        }
        // (A session's windows came up over the question.)
        if Fx.windowsAsked > 0 { manyWin.ask() }
    }

    // Many windows asked for at once: asked about first.
    readonly property int windowsAskSerial: Fx.windowsAskSerial
    onWindowsAskSerialChanged: { if Fx.windowsAsked > 0 { manyWin.ask() } }
    readonly property int windowsAsked: Fx.windowsAsked
    onWindowsAskedChanged: { if host.windowsAsked == 0 { manyWin.hide() } }
"""),
("""    FailWindow { id: failWin }
""", """    FailWindow { id: failWin }
    ManyWindow { id: manyWin }
"""),
]

E["ui/progress.dil"] = [
("""// A change on the disk that did not work (no access""", """// Filo started on many folders at once: whether to open a window for each
// (src/bridge.cpp ask_windows()). Cancel has the keys: Enter, Escape and the
// window closed all open none.
ManyWindow : Window {
    id: mw

    title: dTr("Open many windows?")
    width: 480
    height: 200
    readonly property real grow: Math.max(1, (Cfg.fontSize + 1) / 17)
    minimumWidth: Math.round(480 * mw.grow)
    minimumHeight: Math.round(200 * mw.grow)
    independent: true
    onClosing: (close) => { Fx.answerWindows(false) }
    Shortcut { sequence: "Escape"; onActivated: { Fx.answerWindows(false) } }

    function ask() {
        mw.show()
        mw.raise()
        manyCancel.forceActiveFocus()
    }

    Rectangle {
        anchors.fill: parent
        color: Theme.window
    }

    VerticalLayout {
        anchors.fill: parent
        padding: 16
        spacing: 10

        Text {
            width: fill
            text: dTr("Open %1 windows?").arg(Fx.windowsAsked)
            wrapMode: Text.Wrap
            font.pixelSize: Cfg.fontSize + 1
            font.bold: true
            color: Theme.textPrimary
        }
        Text {
            width: fill
            text: dTr("Filo was asked to open %1 folders, and each one opens in a window of its own.").arg(Fx.windowsAsked)
            wrapMode: Text.WordWrap
            font.pixelSize: Cfg.fontSize
            color: Theme.textSecondary
        }
        Item { width: 1; stretch: 1 }
        Flow {
            width: fill
            spacing: 8
            Button { id: manyCancel; text: dTr("Cancel"); highlighted: true; onClicked: { Fx.answerWindows(false) } }
            Button { text: dTr("Open %1 windows").arg(Fx.windowsAsked); onClicked: { Fx.answerWindows(true) } }
        }
    }
}

// A change on the disk that did not work (no access"""),
]

E["README.md"] = [
("Paths that do not exist are skipped. If Filo", "Paths that do not exist are skipped. For more than 10 folders it asks first (Settings, File operations, \"Ask before opening more than\"). If Filo"),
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
