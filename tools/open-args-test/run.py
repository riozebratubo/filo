"""Filo started on several files and folders: which windows open, and a picture of each.

    python tools/open-args-test/run.py <filo.exe> <scratch folder>

Portable copies under instance names of their own, side by side, each ended by
its own handle: another Filo that runs is not touched, no real mouse or keys.
The windows' titles, and that none is on another or off the screen, are checked here; what is selected is seen in the pictures
(<scratch folder>/<case>-<title>.png). About 50 seconds.
"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "jobs-drive"))
import drive as d   # noqa: E402

d.user32.MonitorFromWindow.restype = wt.HMONITOR


class MONITORINFO(ctypes.Structure):
    _fields_ = [("size", wt.DWORD), ("monitor", wt.RECT), ("work", wt.RECT), ("flags", wt.DWORD)]


EXE, ROOT = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
T = os.path.join(ROOT, "tree")
MANY = ["m%02d" % n for n in range(1, 13)]
for folder in ["alpha", "beta", "gamma sp"] + MANY:
    os.makedirs(os.path.join(T, folder), exist_ok=True)
    for n in range(1, 7):
        open(os.path.join(T, folder, "f%d.txt" % n), "w").close()


def p(*parts):
    return os.path.join(T, *parts)


# name: (first start's arguments, a second start's or None, the folders shown, settings)
CASES = {
    "folder": ([p("alpha")], None, ["alpha"], {}),
    "file": ([p("alpha", "f3.txt")], None, ["alpha"], {}),
    "folders": ([p("alpha"), p("beta"), p("gamma sp")], None, ["alpha", "beta", "gamma sp"], {}),
    "samefolder": ([p("alpha", "f2.txt"), p("alpha", "f4.txt"), p("alpha", "f5.txt")], None, ["alpha"], {}),
    "mixed": ([p("beta"), p("alpha", "f1.txt"), p("missing"), p("ALPHA", "f6.txt"), p("beta", "f2.txt"), p("beta") + "\\"],
              None, ["alpha", "beta"], {}),
    "relative": (["alpha", r"beta\f2.txt", r"beta\f3.txt"], None, ["alpha", "beta"], {}),
    "running": ([p("alpha")], [p("beta", "f2.txt"), p("gamma sp"), p("beta", "f5.txt")], ["alpha", "beta", "gamma sp"], {}),
    "icons": ([p("alpha", "f2.txt"), p("alpha", "f5.txt")], None, ["alpha"], {"view.mode": 2}),
}


ASK = "Open many windows?"
many = [p(m) for m in MANY]
# The question about many windows. name: (first start, later starts, titles while
# it is up, what is done to it, titles after -- None: Filo has ended --, settings)
ASKED = {
    "ask-enter": (many, [], [ASK], ["enter"], None, {}),
    "ask-esc": (many, [], [ASK], ["esc"], None, {}),
    "ask-close": (many, [], [ASK], ["close"], None, {}),
    "ask-running": ([p("alpha")], [many], [ASK, "alpha"], ["enter"], ["alpha"], {}),
    "ask-yes": (many, [], [ASK], ["tab", "enter"], MANY, {}),
    "ask-more": ([p("alpha")], [many[:3], many[3:6]], [ASK, "alpha"], ["tab", "enter"], ["alpha"] + MANY[:6], {"ops.openAskCount": 2}),
    "ask-ten": (many[:10], [], MANY[:10], [], MANY[:10], {}),
    "ask-never": (many, [], MANY, [], MANY, {"ops.openAskCount": 0}),
}
# --min and --all-min. name: (first start, a second start's or None, windows shown, windows minimised, the active one or None, settings)
MIN = {
    "min-one": ([p("alpha"), "--min", p("beta"), p("gamma sp")], None, ["alpha", "gamma sp"], ["beta"], "gamma sp", {}),
    "min-last": ([p("alpha"), "--min", p("beta")], None, ["alpha"], ["beta"], "alpha", {}),
    "min-file": (["--min", p("alpha", "f3.txt")], None, [], ["alpha"], None, {}),
    "min-both": (["--min", p("alpha"), p("alpha", "f3.txt")], None, ["alpha"], [], None, {}),
    "min-missing": (["--min", p("missing"), p("alpha")], None, ["alpha"], [], None, {}),
    "min-all": ([p("alpha"), "--all-min", p("beta"), p("gamma sp")], None, [], ["alpha", "beta", "gamma sp"], None, {}),
    "min-running": ([p("alpha")], ["--min", p("beta"), "--min", "gamma sp"], ["alpha"], ["beta", "gamma sp"], None, {}),
    "min-nopath": (["--all-min"], None, ["alpha"], [], None, {"start.from": 3, "start.custom": p("alpha")}),
}
KEYS = {"enter": 0x0D, "esc": 0x1B, "tab": 0x09}


def titles(pid):
    return sorted(d.title(w) for w in d.windows_of(pid) if d.title(w))


def start(name, settings):
    app = os.path.join(ROOT, "app-" + name)
    shutil.rmtree(app, ignore_errors=True)   # (this script's own)
    os.makedirs(app)
    shutil.copy(EXE, os.path.join(app, "filo.exe"))
    with open(os.path.join(app, "settings.json"), "w") as f:
        json.dump(settings, f)
    return [os.path.join(app, "filo.exe"), "--instance=openargs-" + name]


def places(pid):
    """What is wrong with where the windows are ("" for nothing): two at one place, or one off the screen."""
    seen = {}
    for h in d.windows_of(pid):
        if not d.title(h):
            continue
        b, mi = wt.RECT(), MONITORINFO(ctypes.sizeof(MONITORINFO))
        d.user32.GetWindowRect(wt.HWND(h), ctypes.byref(b))
        mon = d.user32.MonitorFromWindow(wt.HWND(h), 2)
        d.user32.GetMonitorInfoW(wt.HMONITOR(mon), ctypes.byref(mi))
        if (b.left, b.top) in seen:
            return "%s is on %s at %d,%d" % (d.title(h), seen[(b.left, b.top)], b.left, b.top)
        seen[(b.left, b.top)] = d.title(h)
        w = mi.work
        # (The frame's unseen edges, about 8 px at 100 %, may go past the work area.)
        if b.left < w.left - 20 or b.top < w.top - 20 or b.right > w.right + 20 or b.bottom > w.bottom + 20:
            return "%s is off the screen: %s in %s" % (d.title(h), (b.left, b.top, b.right, b.bottom), (w.left, w.top, w.right, w.bottom))
    return ""


def settled(proc, want):
    """The titles, once there are as many as wanted (None: the process ended) and a moment more."""
    for _ in range(60):
        if proc.poll() is not None or (want is not None and len(titles(proc.pid)) == len(want)):
            break
        time.sleep(0.1)
    time.sleep(1.5)
    return None if proc.poll() is not None else titles(proc.pid)


def run_asked(name):
    first, later, up, does, after, settings = ASKED[name]
    cmd = start(name, settings)
    proc = subprocess.Popen(cmd + first, cwd=T)
    try:
        time.sleep(3)
        for more in later:
            subprocess.run(cmd + more, cwd=T, timeout=20)
        got = settled(proc, up)
        if got != sorted(up):
            return name, False, ["while asked:", got]
        for step in does:
            h = next(w for w in d.windows_of(proc.pid) if d.title(w) == ASK)
            if step == does[0]:
                d.shot(h, os.path.join(ROOT, name + ".png"))
            if step == "close":
                d.user32.PostMessageW(h, 0x0010, 0, 0)
            else:
                d.user32.PostMessageW(h, d.WM_KEYDOWN, KEYS[step], 0)
                d.user32.PostMessageW(h, d.WM_KEYUP, KEYS[step], 0)
            time.sleep(0.4)
        got = settled(proc, after)
        ok = got == (None if after is None else sorted(after)) and (after is not None or proc.returncode == 0)
        if got is None:
            return name, ok, "ended with %d" % proc.returncode
        wrong = places(proc.pid)
        return name, ok and not wrong, wrong or got
    finally:
        proc.kill()
        proc.wait()


def run(name):
    first, second, want, settings = CASES[name]
    cmd = start(name, settings)
    proc = subprocess.Popen(cmd + first, cwd=T)
    try:
        time.sleep(4)
        if second:
            rc = subprocess.run(cmd + second, cwd=T, timeout=20).returncode
            if rc != 0:
                return name, False, "the second start ended with %d" % rc
        for _ in range(40):
            if len(titles(proc.pid)) >= len(want):
                break
            time.sleep(0.1)
        time.sleep(3)   # (one window too many has the time to come, the lists to be drawn)
        got = titles(proc.pid)
        for i, w in enumerate(d.windows_of(proc.pid)):
            d.shot(w, os.path.join(ROOT, "%s-%d.png" % (name, i)))
        ok = len(got) == len(want) and all(g.startswith(w) for g, w in zip(got, sorted(want)))
        wrong = places(proc.pid)
        return name, ok and not wrong, wrong or got
    finally:
        proc.kill()
        proc.wait()


def minimised(pid):
    """The minimised windows (drive.py's windows_of() leaves them out: they have no inside)."""
    found = []

    def cb(h, _):
        owner = wt.DWORD()
        d.user32.GetWindowThreadProcessId(h, ctypes.byref(owner))
        if owner.value == pid and d.user32.IsWindowVisible(h) and d.user32.IsIconic(h) and d.title(h):
            found.append(h)
        return True

    d.user32.EnumWindows(d.EnumProc(cb), 0)
    return found


class GUITHREADINFO(ctypes.Structure):
    _fields_ = [("size", wt.DWORD), ("flags", wt.DWORD), ("active", wt.HWND), ("focus", wt.HWND), ("capture", wt.HWND),
                ("menu", wt.HWND), ("move", wt.HWND), ("caret", wt.HWND), ("rect", wt.RECT)]


def active_of(pid):
    """The title of the window active within Filo: Windows may not let one started from here come to the front."""
    for h in d.windows_of(pid) + minimised(pid):
        g = GUITHREADINFO(ctypes.sizeof(GUITHREADINFO))
        tid = d.user32.GetWindowThreadProcessId(wt.HWND(h), None)
        if d.user32.GetGUIThreadInfo(tid, ctypes.byref(g)) and g.active:
            return d.title(g.active)
    return ""


def run_min(name):
    first, second, shown, small, active, settings = MIN[name]
    cmd = start(name, settings)
    proc = subprocess.Popen(cmd + first, cwd=T)
    try:
        time.sleep(4)
        if second:
            subprocess.run(cmd + second, cwd=T, timeout=20)
            time.sleep(3)
        down = minimised(proc.pid)
        got = [titles(proc.pid), sorted(d.title(h) for h in down)]
        front = active_of(proc.pid)
        ok = got == [sorted(shown), sorted(small)] and (active is None or front == active)
        # Put back, not activated: each has a place of its own, and its rows.
        for h in down:
            d.user32.ShowWindow(wt.HWND(h), 4)
        time.sleep(1)
        for i, h in enumerate(down):
            d.shot(h, os.path.join(ROOT, "%s-%d.png" % (name, i)))
        wrong = places(proc.pid)
        return name, ok and not wrong, wrong or got + ["active: " + front]
    finally:
        proc.kill()
        proc.wait()


with ThreadPoolExecutor(4) as pool:
    results = list(pool.map(run_min, MIN)) + list(pool.map(run, CASES)) + list(pool.map(run_asked, ASKED))
for name, ok, got in results:
    print("%-4s %-11s %s" % ("ok" if ok else "FAIL", name, got))
sys.exit(0 if all(r[1] for r in results) else 1)
