"""Times the two things tools/baseline.ps1 leaves to the hand: a copy of a tree, and a search of a folder's subfolders.

    python timing.py copy   <filo.exe> <folder to copy from> <folder to copy into> [own|shell]
    python timing.py search <filo.exe> <folder> <text to search for>

A portable copy of the exe (its own settings: nothing of the user's Filo is read or written) is started under
--instance=timing without being brought forward, and driven by posted keys, as tools/jobs-drive/drive.py does.

copy:   everything in the first folder is selected, copied, and pasted into the second (which must be empty). The
        time runs from the paste to the moment the second folder holds as many files and bytes as the first.
        It takes the CLIPBOARD (the files are put on it). own / shell: the engine (ops.engine 0 / 1; default: Filo's).
search: with "Look in subfolders" on, the text is typed into the list. The time runs from the last letter to the
        moment the program goes quiet (no processor time used for half a second): nothing in a window says "done"
        to a script, and a search is the only work there is. Good to about 0.05 s.

One line is printed: the seconds, and what was counted.
"""
import ctypes
import ctypes.wintypes as wt
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import drive  # noqa: E402  (windows_of, title)

user32 = ctypes.windll.user32
kernel32 = ctypes.windll.kernel32
WM_KEYDOWN, WM_KEYUP, WM_CHAR = 0x0100, 0x0101, 0x0102
VK = {"all": 0x73, "copy": 0x75, "paste": 0x76, "path": 0x70, "enter": 0x0D}   # F4, F6, F7, F1 (keys.json below)


def key(h, name):
    user32.PostMessageW(h, WM_KEYDOWN, VK[name], 0)
    user32.PostMessageW(h, WM_KEYUP, VK[name], 0)
    time.sleep(0.05)


def text(h, s):
    for ch in s:
        user32.PostMessageW(h, WM_CHAR, ord(ch), 0)
        time.sleep(0.02)


def cpu_seconds(pid):
    h = kernel32.OpenProcess(0x1000, False, pid)   # PROCESS_QUERY_LIMITED_INFORMATION
    if not h:
        return 0.0
    c, e, k, u = wt.FILETIME(), wt.FILETIME(), wt.FILETIME(), wt.FILETIME()
    kernel32.GetProcessTimes(h, ctypes.byref(c), ctypes.byref(e), ctypes.byref(k), ctypes.byref(u))
    kernel32.CloseHandle(h)
    ticks = lambda f: (f.dwHighDateTime << 32) | f.dwLowDateTime
    return (ticks(k) + ticks(u)) / 1e7


def quiet_at(pid, since, limit=600.0):
    """When the process last used the processor in earnest: it then stayed under 30 ms for half a second."""
    last_busy, mark, mark_cpu = since, time.perf_counter(), cpu_seconds(pid)
    while time.perf_counter() - since < limit:
        time.sleep(0.05)
        now, cpu = time.perf_counter(), cpu_seconds(pid)
        if cpu - mark_cpu > 0.006:   # (more than a blinking cursor: 6 ms in 50)
            last_busy = now
        mark, mark_cpu = now, cpu
        if now - last_busy >= 0.5:
            return last_busy
    return None


def shape(folder):
    files = size = 0
    stack = [folder]
    while stack:
        try:
            with os.scandir(stack.pop()) as it:
                for e in it:
                    if e.is_dir(follow_symlinks=False):
                        stack.append(e.path)
                    else:
                        files += 1
                        size += e.stat(follow_symlinks=False).st_size
        except OSError:
            pass
    return files, size


def start(exe, folder, settings):
    app = os.path.join(tempfile.gettempdir(), "filo-timing-app")
    shutil.rmtree(app, ignore_errors=True)
    os.makedirs(app)
    shutil.copy2(exe, os.path.join(app, "filo.exe"))
    with open(os.path.join(app, "settings.json"), "w") as f:
        json.dump(settings, f)
    with open(os.path.join(app, "keys.json"), "w") as f:
        json.dump({"selectAll": ["F4", ""], "copy": ["F6", ""], "paste": ["F7", ""], "editPath": ["F1", ""]}, f)
    si = subprocess.STARTUPINFO()
    si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    si.wShowWindow = 4   # shown, not brought forward
    proc = subprocess.Popen([os.path.join(app, "filo.exe"), "--instance=timing", folder], cwd=app, startupinfo=si,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(150):
        ws = [w for w in drive.windows_of(proc.pid) if drive.title(w)]
        if ws:
            return proc, ws[0]
        time.sleep(0.1)
    proc.terminate()
    raise SystemExit("no window")


def main():
    what, exe, folder = sys.argv[1], sys.argv[2], os.path.abspath(sys.argv[3])
    if what == "copy":
        dest = sys.argv[4]
        engine = 1 if len(sys.argv) > 5 and sys.argv[5] == "shell" else 0
        if os.listdir(dest):
            raise SystemExit("the folder to copy into is not empty: " + dest)
        want = shape(folder)
        proc, h = start(exe, folder, {"ops.engine": engine, "ops.progressStays": 0})
        try:
            time.sleep(4)
            quiet_at(proc.pid, time.perf_counter(), 30)
            key(h, "all"); time.sleep(0.4)
            key(h, "copy"); time.sleep(0.8)
            key(h, "path"); time.sleep(0.4)
            text(h, dest); key(h, "enter"); time.sleep(1.5)
            key(h, "paste")
            t0 = time.perf_counter()
            got = (0, 0)
            while time.perf_counter() - t0 < 3600:
                time.sleep(0.25)
                got = shape(dest)
                if got == want:
                    break
            t1 = time.perf_counter()
            done = got == want
            print("%.1f s  copy of %d files, %.2f GB, engine %s%s" % (t1 - t0, want[0], want[1] / 2**30, "shell" if engine else "own",
                                                                      "" if done else "  (NOT WHOLE: %d files, %d bytes)" % got))
            time.sleep(1.5)   # (the job's own end: the journal, the window)
        finally:
            proc.terminate()
    elif what == "search":
        proc, h = start(exe, folder, {"search.deep": True, "search.typeToFilter": True})
        try:
            time.sleep(3)
            quiet_at(proc.pid, time.perf_counter(), 60)   # the folder itself read and shown
            text(h, sys.argv[4])
            t0 = time.perf_counter()
            t1 = quiet_at(proc.pid, t0)
            print("%s  search of %s for '%s'" % ("%.2f s" % (t1 - t0) if t1 else "never quiet", folder, sys.argv[4]))
        finally:
            proc.terminate()
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
