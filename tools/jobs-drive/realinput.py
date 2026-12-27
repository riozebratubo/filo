"""What only the real mouse and keyboard can do to a Filo: a drag between it and Explorer, and Windows' own
context menu at the keys' place (Shift+F10).

    python realinput.py <filo.exe> [<scratch folder>]

TAKES THE MOUSE AND THE KEYBOARD for some seconds, and puts two windows on top of the others meanwhile (a Filo of
its own -- a portable copy under --instance=realinput -- and an Explorer window on a scratch folder). Only for a
desktop nobody is touching: run it when the person at the computer has said so, and keep the hands off until it
prints "done". Nothing is moved unless the place it is about to press is inside one of its own two windows.

  in:    a file dragged from the Explorer window onto Filo's list (a folder on the same volume: a move)
  out:   a file dragged from Filo's list onto the Explorer window
  menu:  Shift+F10 on a selected row: Filo's own menu (<scratch>/menu-own.png); its last entry, "More
         options...", opens the system's (<scratch>/menu-system.png), which is closed with Escape

Prints what happened for each, and what the two folders hold after.
"""
import ctypes
import ctypes.wintypes as wt
import os
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import drive  # noqa: E402

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()
user32.WindowFromPoint.restype = wt.HWND
user32.GetAncestor.restype = wt.HWND
user32.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wt.UINT]
MOVE, DOWN, UP, ABSOLUTE = 0x0001, 0x0002, 0x0004, 0x8000
VK_SHIFT, VK_F10, VK_ESCAPE, VK_MENU = 0x10, 0x79, 0x1B, 0x12


def mouse(flags, x=0, y=0):
    w, h = user32.GetSystemMetrics(0), user32.GetSystemMetrics(1)
    user32.mouse_event(flags | ABSOLUTE, int(x * 65535 / (w - 1)), int(y * 65535 / (h - 1)), 0, 0)


def key(vk, up=False):
    user32.keybd_event(vk, 0, 2 if up else 0, 0)


def top_of(x, y):
    return user32.GetAncestor(user32.WindowFromPoint(wt.POINT(int(x), int(y))), 2)   # GA_ROOT


def drag(x0, y0, x1, y1, source, target):
    """False, and nothing touched, unless both ends are in the windows they are meant to be in."""
    if top_of(x0, y0) != source or top_of(x1, y1) != target:
        if os.environ.get("FILO_REALINPUT_SAY"):
            print("   from (%d, %d) is in window %s (wanted %s); to (%d, %d) is in %s (wanted %s)" %
                  (x0, y0, top_of(x0, y0), source, x1, y1, top_of(x1, y1), target))
        return False
    mouse(MOVE, x0, y0); time.sleep(0.3)
    mouse(MOVE | DOWN, x0, y0); time.sleep(0.25)
    for i in range(1, 26):   # (a drag begins once the pointer has gone a few dots with the button down)
        t = i / 25.0
        mouse(MOVE, x0 + (x1 - x0) * t, y0 + (y1 - y0) * t)
        time.sleep(0.04)
    time.sleep(0.6)          # (the target shows what it would do)
    mouse(MOVE, x1 + 3, y1 + 3); time.sleep(0.25)
    mouse(MOVE | UP, x1 + 3, y1 + 3)
    return True


def to_front(h):
    # (Windows lets a program in the background come forward once it has "typed": an Alt tapped.)
    key(VK_MENU); key(VK_MENU, True)
    user32.SetForegroundWindow(h)
    time.sleep(0.3)


def place(h, x, y, w, ht):
    user32.ShowWindow(h, 9)
    user32.SetWindowPos(h, wt.HWND(-1), x, y, w, ht, 0x0040)   # topmost, shown


def top_windows(cls, pid=None):
    found = []

    def cb(h, _):
        buf = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(h, buf, 64)
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if buf.value == cls and user32.IsWindowVisible(h) and (pid is None or p.value == pid):
            found.append(h)
        return True

    user32.EnumWindows(drive.EnumProc(cb), 0)
    return found


def explorer_on(folder):
    name = os.path.basename(folder)
    before = set(top_windows("CabinetWClass"))
    subprocess.Popen(["explorer.exe", "/n,", folder])
    for _ in range(100):
        time.sleep(0.1)
        for h in top_windows("CabinetWClass"):
            if h not in before and drive.title(h).startswith(name):
                return h
    raise SystemExit("no Explorer window on " + folder)


def item_at(window, name):
    """Where the item named `name` is on the screen, by UI Automation (asked of a PowerShell that sees real dots)."""
    script = (
        "Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes;"
        "Add-Type -Namespace W -Name U -MemberDefinition '[DllImport(\"user32.dll\")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);';"
        "[void][W.U]::SetThreadDpiAwarenessContext([IntPtr](-4));"
        "$w = [Windows.Automation.AutomationElement]::FromHandle([IntPtr]%d);"
        "$c = New-Object Windows.Automation.PropertyCondition([Windows.Automation.AutomationElement]::NameProperty, '%s');"
        "$e = $w.FindFirst([Windows.Automation.TreeScope]::Descendants, $c);"
        "if ($e) { $r = $e.Current.BoundingRectangle; '{0} {1} {2} {3}' -f [int]$r.X, [int]$r.Y, [int]$r.Width, [int]$r.Height }"
    ) % (window, name)
    out = subprocess.run(["pwsh", "-NoProfile", "-Command", script], capture_output=True, text=True).stdout.split()
    if len(out) != 4:
        return None
    x, y, w, h = map(int, out)
    return x + min(w // 2, 40), y + h // 2


def listing(folder):
    return ", ".join(sorted(os.listdir(folder))) or "(empty)"


def main():
    exe = os.path.abspath(sys.argv[1])
    root = os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 else os.path.join(tempfile.gettempdir(), "filo-realinput")
    shutil.rmtree(root, ignore_errors=True)
    theirs, ours, app = os.path.join(root, "explorer side"), os.path.join(root, "filo side"), os.path.join(root, "app")
    for d in (theirs, ours, app):
        os.makedirs(d)
    for folder, name in ((theirs, "drag me in.txt"), (ours, "a drag me out.txt"), (ours, "stays.txt")):
        with open(os.path.join(folder, name), "w") as f:
            f.write("a file of the real input probe")
    shutil.copy2(exe, os.path.join(app, "filo.exe"))
    with open(os.path.join(app, "settings.json"), "w") as f:
        f.write("{}")
    proc = subprocess.Popen([os.path.join(app, "filo.exe"), "--instance=realinput", ours], cwd=app)
    ew = None
    try:
        fw = None
        for _ in range(150):
            ws = [w for w in drive.windows_of(proc.pid) if drive.title(w)]
            if ws:
                fw = ws[0]
                break
            time.sleep(0.1)
        if not fw:
            raise SystemExit("no Filo window")
        time.sleep(3)
        ew = explorer_on(theirs)
        half = min(900, user32.GetSystemMetrics(0) // 2 - 20)
        place(fw, 10, 40, half, 620)
        place(ew, 20 + half, 40, half, 620)
        time.sleep(1.5)
        fr, er = wt.RECT(), wt.RECT()
        user32.GetWindowRect(fw, ctypes.byref(fr)); user32.GetWindowRect(ew, ctypes.byref(er))
        if os.environ.get("FILO_REALINPUT_SAY"):
            print("   filo %s at %s; explorer %s at %s" % (fw, (fr.left, fr.top, fr.right, fr.bottom), ew, (er.left, er.top, er.right, er.bottom)))
        on_filo = (fr.left + int((fr.right - fr.left) * 0.7), fr.top + int((fr.bottom - fr.top) * 0.7))
        on_explorer = (er.left + int((er.right - er.left) * 0.6), er.top + int((er.bottom - er.top) * 0.75))

        to_front(ew)
        at = item_at(ew, "drag me in.txt") or item_at(ew, "drag me in")
        if not at:
            print("in:    NOT TRIED: the item was not found in the Explorer window")
        elif not drag(at[0], at[1], on_filo[0], on_filo[1], ew, fw):
            print("in:    NOT TRIED: another window is over the two (nothing was touched)")
        else:
            time.sleep(3)
            print("in:    %s" % ("arrived" if os.path.exists(os.path.join(ours, "drag me in.txt")) else "DID NOT ARRIVE"))

        to_front(fw)
        time.sleep(0.5)
        at = item_at(fw, "a drag me out.txt")
        if not at:
            p = wt.POINT(330, 100)   # (the first row of the Details view, right of the tree)
            user32.ClientToScreen(fw, ctypes.byref(p))
            at = (p.x, p.y)
        if not drag(at[0], at[1], on_explorer[0], on_explorer[1], fw, ew):
            print("out:   NOT TRIED: another window is over the two (nothing was touched)")
        else:
            time.sleep(3)
            print("out:   %s" % ("arrived" if os.path.exists(os.path.join(theirs, "a drag me out.txt")) else "DID NOT ARRIVE"))

        # Windows' own menu: a row selected (a click on it), then Shift+F10 from the real keyboard.
        to_front(fw)
        p = wt.POINT(330, 100)
        user32.ClientToScreen(fw, ctypes.byref(p))
        if top_of(p.x, p.y) != fw or user32.GetForegroundWindow() != fw:
            print("menu:  NOT TRIED: Filo's window is not in front (nothing was touched)")
        else:
            mouse(MOVE, p.x, p.y); time.sleep(0.2)
            mouse(MOVE | DOWN, p.x, p.y); mouse(MOVE | UP, p.x, p.y); time.sleep(0.5)
            key(VK_SHIFT); key(VK_F10); key(VK_F10, True); key(VK_SHIFT, True)
            # Filo's own menu comes (a window of its own); its last entry, "More options...", is the system's.
            own = []
            for _ in range(30):
                time.sleep(0.1)
                own = [w for w in drive.windows_of(proc.pid) if w != fw]
                if own:
                    break
            time.sleep(0.8)
            if not own:
                print("menu:  DID NOT OPEN (Filo's own, by Shift+F10)")
            else:
                drive.shot(own[0], os.path.join(root, "menu-own.png"))
                key(0x26); key(0x26, True); time.sleep(0.3)     # Up: the last entry
                key(0x0D); key(0x0D, True)                      # Enter
                menus = []
                for _ in range(50):
                    time.sleep(0.1)
                    menus = top_windows("#32768", proc.pid)
                    if menus:
                        break
                time.sleep(1.5)
                if menus:
                    r = wt.RECT()
                    user32.GetClientRect(menus[0], ctypes.byref(r))
                    drive.shot(menus[0], os.path.join(root, "menu-system.png"))
                    print("menu:  Filo's own by Shift+F10, then the system's by its last entry: %d x %d dots (%s)" %
                          (r.right, r.bottom, root))
                else:
                    print("menu:  Filo's own opened; THE SYSTEM'S DID NOT (windows of Filo: %s)" %
                          [drive.title(w) for w in drive.windows_of(proc.pid)])
            key(VK_ESCAPE); key(VK_ESCAPE, True)
            time.sleep(0.5)
        print("filo side:     " + listing(ours))
        print("explorer side: " + listing(theirs))
    finally:
        if ew:
            user32.PostMessageW(ew, 0x0010, 0, 0)   # WM_CLOSE
        proc.terminate()
        print("done: the mouse and the keyboard are free again")


if __name__ == "__main__":
    main()
