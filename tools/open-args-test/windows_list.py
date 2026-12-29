"""Every top-level window a Filo has (untitled, popup and hidden ones too), while the
question about many windows is up and after it is answered yes.

    python tools/open-args-test/windows_list.py <filo.exe> <scratch folder>

A portable copy under an instance name of its own, ended by its own handle; about 15 seconds.
"""
import ctypes
import ctypes.wintypes as wt
import os
import shutil
import subprocess
import sys
import time
from collections import Counter

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "jobs-drive"))
import drive as d   # noqa: E402

exe, root = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
u = d.user32
folders = []
for n in range(1, 13):
    folders.append(os.path.join(root, "list-tree", "w%02d" % n))
    os.makedirs(folders[-1], exist_ok=True)
app = os.path.join(root, "app-list")
shutil.rmtree(app, ignore_errors=True)   # (this script's own)
os.makedirs(app)
shutil.copy(exe, os.path.join(app, "filo.exe"))
with open(os.path.join(app, "settings.json"), "w") as f:
    f.write("{}")


def listed(pid, what):
    rows = []

    def cb(h, _):
        p = wt.DWORD()
        u.GetWindowThreadProcessId(wt.HWND(h), ctypes.byref(p))
        if p.value == pid:
            cls = ctypes.create_unicode_buffer(256)
            u.GetClassNameW(wt.HWND(h), cls, 256)
            r = wt.RECT()
            u.GetWindowRect(wt.HWND(h), ctypes.byref(r))
            ex = u.GetWindowLongW(wt.HWND(h), -20)
            rows.append((bool(u.IsWindowVisible(wt.HWND(h))), cls.value, d.title(h), (r.left, r.top, r.right, r.bottom), bool(ex & 0x80000)))
        return True

    u.EnumWindows(d.EnumProc(cb), 0)
    print("==", what)
    for vis, cls, title, rect, layered in sorted(rows, reverse=True):
        if vis:
            print("  shown  %-22s %-20r %s%s" % (cls, title, rect, " layered" if layered else ""))
    print("  hidden", dict(Counter(cls for vis, cls, *_ in rows if not vis)))


proc = subprocess.Popen([os.path.join(app, "filo.exe"), "--instance=openargs-list"] + folders)
try:
    time.sleep(3)
    listed(proc.pid, "while asked")
    h = next(w for w in d.windows_of(proc.pid) if d.title(w) == "Open many windows?")
    for key in (0x09, 0x0D):   # Tab, Enter: "Open 12 windows"
        u.PostMessageW(h, d.WM_KEYDOWN, key, 0)
        u.PostMessageW(h, d.WM_KEYUP, key, 0)
        time.sleep(0.4)
    time.sleep(4)
    listed(proc.pid, "after yes")
finally:
    proc.kill()
    proc.wait()
