"""Windows opened together no longer land on one another: the first is given its
centred place by Filo, so the next has one to step from, and a step off the
screen starts again at its other side. The record of that edit.

    python tools/edits/step-windows.py          from Filo's folder; --dry counts only
"""
import sys

E = {}

E["src/session.cpp"] = [
("""    g.h = cfg::i("win.height");
    return g;
}

// 0 stepped from the active window, 1 the centre of the mouse's screen, 2 over
// the active window. `size`: the size to give it.
Geo by_rule(int rule, const Geo* active, Geo size)
{
    Geo g       = size;
    g.maximized = false;
""", """    g.h = cfg::i("win.height");
    g.tree = cfg::b("tree.show");
    return g;
}

// A window's place is its content's: this much above it is its title bar (dp).
const int kTitleBar = 32;

// A screen's work area in dp, the title bar's room taken off its top.
struct Area
{
    int l = 0, t = 0, r = 0, b = 0;
    explicit Area(const os::Rect& px)
    {
        const float s = dil::desktop::scale() > 0.0f ? dil::desktop::scale() : 1.0f;
        l = (int)((float)px.left / s);
        t = (int)((float)px.top / s) + kTitleBar;
        r = (int)((float)px.right / s);
        b = (int)((float)px.bottom / s);
    }
};

// `g` stepped off the bottom or the right of the screen `from` is on: at its
// top, or its left, again. (A dozen windows opened at once went out of sight.)
void step_back_in(Geo& g, const Geo& from)
{
    const float    s  = dil::desktop::scale() > 0.0f ? dil::desktop::scale() : 1.0f;
    const os::Rect at = { (int)((float)from.x * s), (int)((float)from.y * s), (int)((float)(from.x + from.w) * s),
                          (int)((float)(from.y + from.h) * s) };
    os::Rect       work;
    if (!os::work_area_near(at, work))
        return;
    const Area a(work);
    if (g.y + g.h > a.b)
        g.y = a.t;
    if (g.x + g.w > a.r)
        g.x = a.l;
}

// 0 stepped from the active window, 1 the centre of the mouse's screen, 2 over
// the active window. `size`: the size to give it.
Geo by_rule(int rule, const Geo* active, Geo size)
{
    Geo g       = size;
    g.maximized = false;
"""),
("""            g.col[c] = active->col[c];
        g.placed = true;
        return g;
    }
    if (rule == 1) {
        os::Rect work;
        if (os::work_area_at_pointer(work)) {
            const float s = dil::desktop::scale() > 0.0f ? dil::desktop::scale() : 1.0f;
            const int   l = (int)((float)work.left / s), t = (int)((float)work.top / s);
            const int   w = (int)((float)(work.right - work.left) / s);
            const int   h = (int)((float)(work.bottom - work.top) / s);
            g.x      = l + (w - g.w) / 2;
            g.y      = t + (h - g.h) / 2;
            if (g.y < t)
                g.y = t;
            g.placed = true;
        }
    }
""", """            g.col[c] = active->col[c];
        g.placed = true;
        if (step > 0)
            step_back_in(g, *active);
        return g;
    }
    // The centre; also where there is no window to go by. Left to the system,
    // that first one's place was not known until it was up, and the windows
    // opened with it had none to step from: they were all centred, one on another.
    os::Rect work;
    if (os::work_area_at_pointer(work)) {
        const Area a(work);
        g.x      = std::max(a.l, a.l + (a.r - a.l - g.w) / 2);
        g.y      = std::max(a.t, a.t + (a.b - a.t - g.h) / 2);
        g.placed = true;
    }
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
