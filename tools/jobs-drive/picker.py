""""Extract to..." through the system's folder picker, with nothing brought forward: the one job the driven pass
(run.ps1) leaves out, since it goes through a dialog of the system's.

    python picker.py <filo.exe> [<scratch folder>]

A portable copy is started on a folder with an archive in it; the archive's menu is opened by posted keys (as
run.ps1 -Menus does: a menu of a window that is not in front can fail to come -- tried three times), "Extract
to..." chosen, the folder typed into the picker that comes and its button pressed. Prints what the folder picked
holds after: the same line from two builds says the same was done.
"""
import ctypes
import ctypes.wintypes as wt
import os
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import drive  # noqa: E402

user32 = ctypes.windll.user32
user32.SendMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user32.GetParent.restype = wt.HWND
user32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
WM_KEYDOWN, WM_KEYUP, WM_SETTEXT, BM_CLICK = 0x0100, 0x0101, 0x000C, 0x00F5
EXTRACT_ASK = 14   # the entry's place in the menu of an archive (src/menuorder.cpp's default order)


def key(h, vk):
    user32.PostMessageW(h, WM_KEYDOWN, vk, 0)
    user32.PostMessageW(h, WM_KEYUP, vk, 0)
    time.sleep(0.05)


def children(h):
    out = []

    def cb(c, _):
        cls = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(c, cls, 64)
        out.append((c, cls.value, drive.title(c), bool(user32.IsWindowVisible(c))))
        return True

    user32.EnumChildWindows(h, drive.EnumProc(cb), 0)
    return out


def dialog_of(pid):
    for w in drive.windows_of(pid):
        cls = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(w, cls, 64)
        if cls.value == "#32770":
            return w
    return None


def attempt(exe, root):
    work, dest, app = os.path.join(root, "work"), os.path.join(root, "picked"), os.path.join(root, "app")
    shutil.rmtree(root, ignore_errors=True)
    for d in (work, dest, app):
        os.makedirs(d)
    with zipfile.ZipFile(os.path.join(work, "zz given.zip"), "w") as z:
        z.writestr("one.txt", "one")
        z.writestr("sub/two.txt", "two, in a folder")
    shutil.copy2(exe, os.path.join(app, "filo.exe"))
    with open(os.path.join(app, "settings.json"), "w") as f:
        f.write('{ "ops.progressStays": 0 }')
    si = subprocess.STARTUPINFO()
    si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    si.wShowWindow = 4
    proc = subprocess.Popen([os.path.join(app, "filo.exe"), "--instance=picker", work], cwd=app, startupinfo=si)
    try:
        h = None
        for _ in range(150):
            ws = [w for w in drive.windows_of(proc.pid) if drive.title(w)]
            if ws:
                h = ws[0]
                break
            time.sleep(0.1)
        if not h:
            return "no window"
        time.sleep(4)
        key(h, 0x23); time.sleep(0.4)          # End: the archive
        key(h, 0x5D); time.sleep(1.2)          # the menu
        if len(drive.windows_of(proc.pid)) < 2:
            return None                        # (it did not come)
        for _ in range(EXTRACT_ASK):
            key(h, 0x28)
        if len(drive.windows_of(proc.pid)) < 2:
            return None
        key(h, 0x0D)
        dlg = None
        for _ in range(80):
            time.sleep(0.1)
            dlg = dialog_of(proc.pid)
            if dlg:
                break
        if not dlg:
            return "the picker did not come"
        time.sleep(1.5)
        kids = children(dlg)
        edits = [c for c, cls, _, shown in kids if cls == "Edit" and shown]
        buttons = [c for c, cls, text, shown in kids if cls == "Button" and shown and text.replace("&", "").lower().startswith("select folder")]
        if not edits or not buttons:
            return "the picker has no folder box or no button (%d children)" % len(kids)
        text = ctypes.create_unicode_buffer(dest)   # (kept until the message has been taken)
        user32.SendMessageW(edits[-1], WM_SETTEXT, 0, ctypes.addressof(text))
        time.sleep(0.4)
        # (The button takes a typed folder in two steps: it goes into it, then picks it.)
        for _ in range(3):
            # (As the button itself tells its dialog: a click sent to a button of a dialog that is not the
            # active one is dropped.)
            user32.PostMessageW(user32.GetParent(buttons[0]), 0x0111, user32.GetDlgCtrlID(buttons[0]), buttons[0])
            time.sleep(1.5)
            if dialog_of(proc.pid) is None:
                break
        time.sleep(4)
        if os.environ.get("FILO_PICKER_SAY"):
            print("   edits %d, buttons %s, picker still there: %s, windows: %s" %
                  (len(edits), [t for _, c, t, v in kids if c == "Button" and v], dialog_of(proc.pid) is not None,
                   [drive.title(w) for w in drive.windows_of(proc.pid)]))
            for base, dirs, files in os.walk(root):
                if "app" not in base:
                    print("   ", base, dirs, files)
        found = []
        for base, _, files in os.walk(dest):
            for f in files:
                p = os.path.join(base, f)
                found.append("%s %d" % (os.path.relpath(p, dest), os.path.getsize(p)))
        return "picked folder holds: " + ("; ".join(sorted(found)) or "(nothing)")
    finally:
        proc.terminate()


def main():
    exe = os.path.abspath(sys.argv[1])
    root = os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 else os.path.join(tempfile.gettempdir(), "filo-picker")
    for _ in range(3):
        said = attempt(exe, root)
        if said is not None:
            print(said)
            return
        time.sleep(1)
    print("the menu did not come, three times")


if __name__ == "__main__":
    main()
