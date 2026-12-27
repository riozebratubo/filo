"""Starts a program without bringing its window to the front, and posts input to its windows.

    python drive.py "<steps>" <exe> [args...]

Steps, ';' between them:
    wait:<ms>
    size:<w>,<h>         the window's size (not moved, not brought forward)
    key:<vk>             a key press (0x.. or decimal), without Ctrl, Alt or Shift
    text:<characters>    typed, a WM_CHAR each
    click:<x>,<y>        in the current window's client area
    rclick:<x>,<y>       the same with the right button
    win:<title>          later steps go to the process's visible window whose title begins so
                         ("win:" alone: the first window again); waits up to 10 s for it
    need:<n>             stops here unless the process has that many visible windows (waits up to 3 s):
                         before a key that would mean something else without the menu or dialog it is for
    shot:<file.png>      the current window's picture (needs Pillow)
    shots:<prefix>       every visible window's, as <prefix>-<n>.png, their titles printed

The mouse and the keyboard focus are not touched: the window is shown without
being activated, and all input is posted to it. The program is ended when the
steps are done. Exit code 1 when a window was not found or the program ended by
itself; what went wrong is printed.
"""
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import time

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()

WM_MOUSEMOVE, WM_LBUTTONDOWN, WM_LBUTTONUP = 0x0200, 0x0201, 0x0202
WM_KEYDOWN, WM_KEYUP, WM_CHAR = 0x0100, 0x0101, 0x0102
SW_SHOWNOACTIVATE = 4

EnumProc = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)


def windows_of(pid):
    found = []

    def cb(h, _):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(h):
            r = wt.RECT()
            user32.GetClientRect(h, ctypes.byref(r))
            if r.right > 8 and r.bottom > 8:
                found.append(h)
        return True

    user32.EnumWindows(EnumProc(cb), 0)
    return found


def title(h):
    n = user32.GetWindowTextLengthW(h)
    buf = ctypes.create_unicode_buffer(n + 1)
    user32.GetWindowTextW(h, buf, n + 1)
    return buf.value


def lparam(x, y):
    return ((y & 0xFFFF) << 16) | (x & 0xFFFF)


def shot(h, path):
    from PIL import Image
    gdi32 = ctypes.windll.gdi32
    r = wt.RECT()
    user32.GetClientRect(h, ctypes.byref(r))
    w, ht = r.right, r.bottom
    hdc = user32.GetDC(h)
    mem = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, ht)
    gdi32.SelectObject(mem, bmp)
    user32.PrintWindow(h, mem, 3)

    class BMI(ctypes.Structure):
        _fields_ = [("size", wt.DWORD), ("w", wt.LONG), ("h", wt.LONG), ("planes", wt.WORD), ("bits", wt.WORD),
                    ("comp", wt.DWORD), ("image", wt.DWORD), ("xp", wt.LONG), ("yp", wt.LONG), ("used", wt.DWORD),
                    ("important", wt.DWORD)]

    bmi = BMI(ctypes.sizeof(BMI), w, -ht, 1, 32, 0, 0, 0, 0, 0, 0)
    buf = ctypes.create_string_buffer(w * ht * 4)
    gdi32.GetDIBits(mem, bmp, 0, ht, buf, ctypes.byref(bmi), 0)
    Image.frombuffer("RGBA", (w, ht), buf, "raw", "BGRA", 0, 1).convert("RGB").save(path)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    user32.ReleaseDC(h, hdc)


def main():
    steps, exe, args = sys.argv[1], sys.argv[2], sys.argv[3:]
    si = subprocess.STARTUPINFO()
    si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    si.wShowWindow = SW_SHOWNOACTIVATE
    proc = subprocess.Popen([exe] + args, cwd=os.path.dirname(exe), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            startupinfo=si)
    try:
        main_window = None
        for _ in range(150):
            ws = [w for w in windows_of(proc.pid) if title(w)]
            if ws:
                main_window = ws[0]
                break
            if proc.poll() is not None:
                break
            time.sleep(0.1)
        if not main_window:
            print("no window (exit code %s)" % proc.poll())
            return 1
        h = main_window
        for step in steps.split(";"):
            step = step.strip()
            if not step:
                continue
            kind, _, arg = step.partition(":")
            if kind == "wait":
                time.sleep(int(arg) / 1000)
            elif kind == "size":
                w, ht = map(int, arg.split(","))
                user32.SetWindowPos(h, 0, 0, 0, w, ht, 0x0002 | 0x0004 | 0x0010)   # no move, no z order, no activate
            elif kind == "key":
                user32.PostMessageW(h, WM_KEYDOWN, int(arg, 0), 0)
                user32.PostMessageW(h, WM_KEYUP, int(arg, 0), 0)
                time.sleep(0.03)
            elif kind == "text":
                for ch in arg:
                    user32.PostMessageW(h, WM_CHAR, ord(ch), 0)
                    time.sleep(0.02)
            elif kind == "click":
                x, y = map(int, arg.split(","))
                user32.PostMessageW(h, WM_MOUSEMOVE, 0, lparam(x, y))
                time.sleep(0.05)
                user32.PostMessageW(h, WM_LBUTTONDOWN, 1, lparam(x, y))
                time.sleep(0.08)
                user32.PostMessageW(h, WM_LBUTTONUP, 0, lparam(x, y))
            elif kind == "rclick":
                x, y = map(int, arg.split(","))
                user32.PostMessageW(h, WM_MOUSEMOVE, 0, lparam(x, y))
                time.sleep(0.05)
                user32.PostMessageW(h, 0x0204, 2, lparam(x, y))   # WM_RBUTTONDOWN
                time.sleep(0.08)
                user32.PostMessageW(h, 0x0205, 0, lparam(x, y))   # WM_RBUTTONUP
            elif kind == "win":
                if not arg:
                    h = main_window
                    continue
                found = None
                for _ in range(100):
                    found = next((w for w in windows_of(proc.pid) if title(w).startswith(arg)), None)
                    if found or proc.poll() is not None:
                        break
                    time.sleep(0.1)
                if not found:
                    print("no window titled '%s' (there: %s)" % (arg, ", ".join("'%s'" % title(w) for w in windows_of(proc.pid))))
                    return 1
                h = found
            elif kind == "need":
                # (Before a key that would mean something else without it: Enter for a menu that did not open.)
                for _ in range(30):
                    if len(windows_of(proc.pid)) >= int(arg) or proc.poll() is not None:
                        break
                    time.sleep(0.1)
                if len(windows_of(proc.pid)) < int(arg):
                    print("%s windows were to be there (there: %s)" % (arg, ", ".join("'%s'" % title(w) for w in windows_of(proc.pid))))
                    return 1
            elif kind == "front":
                user32.SetForegroundWindow(h)
            elif kind == "shot":
                shot(h, arg)
            elif kind == "shots":
                for n, w in enumerate(windows_of(proc.pid)):
                    shot(w, "%s-%d.png" % (arg, n))
                    print("shots %s-%d '%s'" % (arg, n, title(w)))
            else:
                print("not a step: %s" % step)
                return 1
        if proc.poll() is not None:
            print("the program ended by itself, code", proc.returncode)
            return 1
        return 0
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(5)
            except subprocess.TimeoutExpired:
                pass


if __name__ == "__main__":
    sys.exit(main())
