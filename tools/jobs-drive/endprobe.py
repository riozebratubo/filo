"""How a Filo ends when it is ended from outside, not by its own quit.

    python endprobe.py <way> <exe> [args...]

Starts the exe without bringing its window forward, waits for its windows,
prints every top-level window it has (the hidden ones too), then ends it:

    host      WM_CLOSE posted to its hidden windows of DIL's host class only (the
              host's loop ends with Filo's windows still open)
    taskkill  taskkill /PID without /F (WM_CLOSE to its windows, as Task
              Manager's "End task" begins)
    session   WM_QUERYENDSESSION and WM_ENDSESSION sent to every window, as at
              a log-off (Windows then ends the process itself: here it is
              only seen whether Filo ended by itself, and it is killed after)
    windows   WM_CLOSE posted to each visible window (the user's own closing)

Prints how long the process took to end and its exit code. Exit code 1 when it
had to be killed.
"""
import ctypes
import ctypes.wintypes as wt
import subprocess
import sys
import time

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()
WM_CLOSE, WM_QUERYENDSESSION, WM_ENDSESSION = 0x0010, 0x0011, 0x0016
SW_SHOWNOACTIVATE = 4
EnumProc = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)


def windows_of(pid):
    found = []

    def cb(h, _):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid:
            cls = ctypes.create_unicode_buffer(256)
            user32.GetClassNameW(h, cls, 256)
            n = user32.GetWindowTextLengthW(h)
            text = ctypes.create_unicode_buffer(n + 1)
            user32.GetWindowTextW(h, text, n + 1)
            found.append((h, bool(user32.IsWindowVisible(h)), cls.value, text.value))
        return True

    user32.EnumWindows(EnumProc(cb), 0)
    return found


def main():
    way, exe, args = sys.argv[1], sys.argv[2], sys.argv[3:]
    si = subprocess.STARTUPINFO()
    si.dwFlags = subprocess.STARTF_USESHOWWINDOW
    si.wShowWindow = SW_SHOWNOACTIVATE
    p = subprocess.Popen([exe] + args, startupinfo=si)
    time.sleep(5)
    if p.poll() is not None:
        print("ended by itself at the start, code", p.returncode)
        return 1
    wins = windows_of(p.pid)
    for h, vis, cls, text in wins:
        print("  window %s %-28s %r" % ("shown " if vis else "hidden", cls, text))
    # FILO_ENDPROBE_KEYS="0x73,0x7B": keys posted to the shown window first (a
    # job started by them is running when Filo is ended), a second after each.
    import os
    for k in filter(None, os.environ.get("FILO_ENDPROBE_KEYS", "").split(",")):
        for h, vis, cls, text in wins:
            if vis:
                user32.PostMessageW(h, 0x0100, int(k, 0), 0)
                user32.PostMessageW(h, 0x0101, int(k, 0), 0)
        time.sleep(1)
    began = time.time()
    if way == "host":
        for h, vis, cls, text in wins:
            if not vis and cls.startswith("DilApp"):
                print("  WM_CLOSE to hidden", cls, repr(text))
                user32.PostMessageW(h, WM_CLOSE, 0, 0)
    elif way == "taskkill":
        r = subprocess.run(["taskkill", "/PID", str(p.pid)], capture_output=True, text=True)
        print("  taskkill:", (r.stdout + r.stderr).strip())
    elif way == "session":
        for h, vis, cls, text in wins:
            res = wt.DWORD()
            ok = user32.SendMessageTimeoutW(h, WM_QUERYENDSESSION, 0, 0, 2, 5000, ctypes.byref(res))
            if cls not in ("IME", "MSCTFIME UI"):
                print("  WM_QUERYENDSESSION %-28s -> %s" % (cls, res.value if ok else "no answer"))
        for h, vis, cls, text in wins:
            res = wt.DWORD()
            user32.SendMessageTimeoutW(h, WM_ENDSESSION, 1, 0, 2, 5000, ctypes.byref(res))
    elif way == "windows":
        for h, vis, cls, text in wins:
            if vis:
                user32.PostMessageW(h, WM_CLOSE, 0, 0)
    try:
        code = p.wait(timeout=12)
        print("ended by itself after %.2f s, exit code %d" % (time.time() - began, code))
        return 0
    except subprocess.TimeoutExpired:
        left = [(vis, cls, text) for _, vis, cls, text in windows_of(p.pid) if cls not in ("IME", "MSCTFIME UI")]
        print("still running after 12 s; windows left: %s" % left)
        p.kill()
        p.wait()
        return 1


if __name__ == "__main__":
    sys.exit(main())
