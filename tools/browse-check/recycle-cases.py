"""Which kind of item stops "everything to the Recycle Bin"? One folder a case, each with three
plain files and one awkward item; a portable Filo is started on each, selects all and deletes
(F4 and Delete: keys.json puts selectAll on F4), and what is left and which windows are up is said.

    python recycle-cases.py <folder with filo.exe> <scratch root> [--settings '<json>'] [case ...]
"""
import ctypes
import os
import shutil
import subprocess
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))
k32 = ctypes.windll.kernel32


def lp(p):
    return "\\\\?\\" + os.path.abspath(p) if not p.startswith("\\\\?\\") else p


def raw(dir_, name):
    """A path the name is kept in as it is (abspath would cut a dot or a space at its end)."""
    return "\\\\?\\" + os.path.abspath(dir_) + "\\" + name


def put(dir_, name, text="x"):
    with open(raw(dir_, name), "w") as f:
        f.write(text)


def sparse(path, size):
    h = k32.CreateFileW(path, 0x40000000, 0, None, 2, 0x80, None)
    got = ctypes.c_ulong()
    k32.DeviceIoControl(ctypes.c_void_p(h), 0x900C4, None, 0, None, 0, ctypes.byref(got), None)
    k32.SetFilePointerEx(ctypes.c_void_p(h), ctypes.c_longlong(size), None, 0)
    k32.SetEndOfFile(ctypes.c_void_p(h))
    k32.CloseHandle(ctypes.c_void_p(h))


CASES = {
    "plain": lambda d: None,
    "dotfolder": lambda d: os.mkdir(raw(d, ".dotfolder")),
    "empty-folder": lambda d: os.mkdir(raw(d, "empty folder")),
    "device-aux": lambda d: put(d, "aux"),
    "device-con-txt": lambda d: put(d, "con.txt"),
    "lone-surrogate": lambda d: put(d, "\ud83d lone.txt"),
    "space-at-end": lambda d: put(d, "ends with space "),
    "dot-at-end": lambda d: put(d, "ends with dot."),
    "sparse-1tb": lambda d: sparse(raw(d, "sparse 1 TB.bin"), 1 << 40),
    "sparse-4gb": lambda d: sparse(raw(d, "sparse 4 GB.bin"), 4 << 30),
    "sparse-60gb": lambda d: sparse(raw(d, "sparse 60 GB.bin"), 60 << 30),
    "sparse-60gb-alone": lambda d: (sparse(raw(d, "sparse 60 GB.bin"), 60 << 30), [os.remove(raw(d, "plain %d.txt" % i)) for i in range(3)]),
    "sparse-2x30gb": lambda d: (sparse(raw(d, "sparse 30 GB a.bin"), 30 << 30), sparse(raw(d, "sparse 30 GB b.bin"), 30 << 30)),
    "long-name": lambda d: put(d, "x" * 251 + ".txt"),
    "long-folder": lambda d: os.mkdir(raw(d, "y" * 200 + " long folder")),
    "junction": lambda d: (os.mkdir(raw(d, "target")), subprocess.run(["cmd", "/c", "mklink", "/J", os.path.join(d, "junction"),
                                                                       os.path.join(d, "target")], capture_output=True)),
    "hidden-system": lambda d: (put(d, "hs.txt"), k32.SetFileAttributesW(raw(d, "hs.txt"), 6)),
    "readonly-folder": lambda d: (os.mkdir(raw(d, "ro")), put(os.path.join(d, "ro"), "in.txt"), k32.SetFileAttributesW(raw(d, "ro"), 0x11)),
    "rlo": lambda d: put(d, "\u202egnp.exe"),
    "emoji": lambda d: put(d, "\U0001F600 smile.txt"),
}


def main():
    app, root = sys.argv[1], os.path.abspath(sys.argv[2])
    rest = sys.argv[3:]
    settings = '{ "ops.confirmDelete": false }'
    if rest and rest[0] == "--settings":
        settings = rest[1]
        rest = rest[2:]
    which = rest or list(CASES)
    for name in which:
        d = os.path.join(root, name)
        if os.path.exists(lp(d)):
            shutil.rmtree(lp(d))
        os.makedirs(lp(d))
        for i in range(3):
            put(d, "plain %d.txt" % i)
        CASES[name](d)
        before = sorted(os.listdir(lp(d)))
        steps = tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False, encoding="utf-8")
        steps.write("{f4}\nwait:400\n{del}\nwait:3500\ncount\nshots:%s\n" % os.path.join(root, "shot-" + name))
        steps.close()
        r = subprocess.run(["pwsh", "-NoProfile", "-File", os.path.join(here, "bgo.ps1"), "-App", app, "-Start", d, "-StepsFile", steps.name,
                            "-Keys", '{ "selectAll": ["F4",""] }', "-Settings", '{ "ops.confirmDelete": false }'],
                           capture_output=True, text=True)
        os.unlink(steps.name)
        left = sorted(os.listdir(lp(d)))
        said = [l for l in r.stdout.splitlines() if l.startswith("windows:")]
        print("%-16s had %d, left %d %s  %s" % (name, len(before), len(left), [ascii(x)[:40] for x in left], " ".join(said)))


if __name__ == "__main__":
    main()
