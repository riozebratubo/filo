"""Runs recycle_probe.exe over a fresh folder (three plain files and one sparse file larger than
the Recycle Bin takes) in each combination of flags and path form, and says which dialog came.

    python recycle-probe.py <recycle_probe.exe> <scratch folder> [<GB of the big file, default 60>]

A dialog is read (its title and texts) and the process ended: nothing is answered, nothing deleted
by a dialog. What the engine deleted without asking is said ("left").
"""
import ctypes
import ctypes.wintypes as wt
import os
import shutil
import subprocess
import sys
import time

user32 = ctypes.windll.user32
k32 = ctypes.windll.kernel32
Enum = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)


def text_of(h):
    n = user32.GetWindowTextLengthW(h)
    b = ctypes.create_unicode_buffer(n + 1)
    user32.GetWindowTextW(h, b, n + 1)
    return b.value


def dialogs(pid):
    out = []

    def top(h, _):
        p = wt.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(h):
            texts = []

            def child(c, _):
                t = text_of(c)
                if t:
                    texts.append(t)
                return True

            user32.EnumChildWindows(h, Enum(child), 0)
            out.append((text_of(h), texts))
        return True

    user32.EnumWindows(Enum(top), 0)
    return out


def sparse(path, size):
    h = k32.CreateFileW(path, 0x40000000, 0, None, 2, 0x80, None)
    got = ctypes.c_ulong()
    k32.DeviceIoControl(ctypes.c_void_p(h), 0x900C4, None, 0, None, 0, ctypes.byref(got), None)
    k32.SetFilePointerEx(ctypes.c_void_p(h), ctypes.c_longlong(size), None, 0)
    k32.SetEndOfFile(ctypes.c_void_p(h))
    k32.CloseHandle(ctypes.c_void_p(h))


def main():
    exe, root = sys.argv[1], os.path.abspath(sys.argv[2])
    gb = int(sys.argv[3]) if len(sys.argv) > 3 else 60
    NOCONFIRM, UNDO, RECORD, RECYCLE, NUKE, SILENT = 0x10, 0x40, 0x20000000, 0x80000, 0x4000, 0x4
    filo = NOCONFIRM | UNDO | RECORD | RECYCLE | NUKE
    cases = [("Filo's flags, long paths", filo, "long"), ("Filo's flags, plain paths", filo, "plain"),
             ("Filo's + silent, long", filo | SILENT, "long"), ("without the nuke warning, long", filo & ~NUKE, "long"),
             ("without no-confirm, long", filo & ~NOCONFIRM, "long"), ("without no-confirm, plain", filo & ~NOCONFIRM, "plain"),
             ("undo only, plain (as Explorer's Delete)", UNDO | NUKE, "plain"),
             ("without the undo record, long", filo & ~RECORD, "long"), ("without recycle-on-delete, long", filo & ~RECYCLE, "long")]
    for title, flags, form in cases:
        d = os.path.join(root, "probe")
        if os.path.exists(d):
            shutil.rmtree(d)
        os.makedirs(d)
        names = ["plain %d.txt" % i for i in range(3)] + ["big.bin"]
        for n in names[:3]:
            open(os.path.join(d, n), "w").write("x")
        sparse(os.path.join(d, "big.bin"), gb << 30)
        p = subprocess.Popen([exe, "%x" % flags, form] + [os.path.join(d, n) for n in names], stdout=subprocess.PIPE, text=True)
        seen = []
        for _ in range(40):
            time.sleep(0.1)
            if p.poll() is not None:
                break
            seen = dialogs(p.pid)
            if seen:
                time.sleep(0.4)
                seen = dialogs(p.pid)
                break
        ended = p.poll() is not None
        if not ended:
            p.kill()
        said = p.stdout.read().strip().replace("\n", "; ")
        left = sorted(os.listdir(d))
        print("%-42s flags %08x: %s | left %s" % (title, flags, said if ended else "(waits) " + said, left))
        for t, texts in seen:
            print("      dialog '%s': %s" % (t, " / ".join(x.replace("\n", " ") for x in texts)[:200]))


if __name__ == "__main__":
    main()
