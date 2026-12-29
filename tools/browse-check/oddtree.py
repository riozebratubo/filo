"""Makes a folder of awkward things to browse and to run file operations on.

    python oddtree.py <root> [--many 20000]

<root>\\odd      names and items a list, a sort and an operation can get wrong
<root>\\deep     a path past MAX_PATH, files at its end
<root>\\many     --many files and a tenth as many folders (0: not made)
<root>\\ops      a small tree to copy, move, delete and rename (and an empty "to")

Everything is made through "\\\\?\\" paths, so names Explorer cannot make are made.
Prints what could not be made (a link without the right to make one).
"""
import ctypes
import os
import sys

k32 = ctypes.windll.kernel32


def lp(p):
    p = os.path.abspath(p)
    return p if p.startswith("\\\\?\\") else "\\\\?\\" + p


def put(path, size=0, mtime=None, attrs=None, text=None):
    with open(lp(path), "wb") as f:
        if text is not None:
            f.write(text.encode("utf-8"))
        elif size:
            f.write(os.urandom(min(size, 1 << 16)) * (size // min(size, 1 << 16)))
            f.write(b"x" * (size % min(size, 1 << 16)))
    if mtime is not None:
        os.utime(lp(path), (mtime, mtime))
    if attrs:
        k32.SetFileAttributesW(lp(path), attrs)


def sparse(path, size):
    """A file of `size` bytes that takes no room."""
    h = k32.CreateFileW(lp(path), 0x40000000, 0, None, 2, 0x80, None)
    if h in (-1, 0xFFFFFFFFFFFFFFFF):
        return False
    got = ctypes.c_ulong()
    k32.DeviceIoControl(ctypes.c_void_p(h), 0x900C4, None, 0, None, 0, ctypes.byref(got), None)   # FSCTL_SET_SPARSE
    k32.SetFilePointerEx(ctypes.c_void_p(h), ctypes.c_longlong(size), None, 0)
    k32.SetEndOfFile(ctypes.c_void_p(h))
    k32.CloseHandle(ctypes.c_void_p(h))
    return True


def main():
    root = os.path.abspath(sys.argv[1])
    many = 20000
    if "--many" in sys.argv:
        many = int(sys.argv[sys.argv.index("--many") + 1])
    said = []

    odd = os.path.join(root, "odd")
    os.makedirs(lp(odd), exist_ok=True)
    # Natural order, case, accents.
    for n in ["file1.txt", "file2.txt", "file10.txt", "file010.txt", "File3.TXT", "file 1.txt", "file-1.txt", "file_1.txt",
              "a\u00e7\u00e3o.txt", "acao.txt", "ACAO2.txt", "\u00c9cole.txt", "ecole.txt", "zebra.txt", "\u00e5ngstr\u00f6m.txt",
              "10.txt", "9.txt", "0009.txt", "1e3.txt", "!bang.txt", "#hash.txt", "_under.txt", "~tilde.txt", "(paren).txt",
              "[bracket].txt", "{brace}.txt", "'quote'.txt", "100% sure.txt", "a+b=c.txt", "semi;colon.txt", "comma,name.txt",
              "at@name.txt", "dollar$.txt", "caret^.txt", "back`tick.txt"]:
        put(os.path.join(odd, n), text=n)
    # Dots, spaces, no extension, many extensions.
    for n in [".hidden-by-dot", ".gitignore", "..two-dots", "no extension", "ends with dot.", "ends with space ", " starts with space.txt",
              "many.dots.in.name.tar.gz", "UPPER.TXT", "MiXeD.Txt", "just.ext.", "...", "a", "b.c"]:
        try:
            put(os.path.join(odd, n), text="x")
        except OSError as e:
            said.append("not made: %r (%s)" % (n, e))
    # Ampersands, long names, other scripts, emoji (surrogate pairs), combining marks, right-to-left, zero width.
    for n in ["Tom & Jerry.txt", "R&D && more.txt", "x" * 251 + ".txt", "w" * 120 + " long name with words " + "W" * 100 + ".md",
              "\u65e5\u672c\u8a9e\u306e\u30d5\u30a1\u30a4\u30eb.txt", "\u0440\u0443\u0441\u0441\u043a\u0438\u0439.txt",
              "\u05e2\u05d1\u05e8\u05d9\u05ea \u05e9\u05dc\u05d5\u05dd.txt", "\u0627\u0644\u0639\u0631\u0628\u064a\u0629.txt",
              "\U0001F600 smile \U0001F4C1.txt", "family \U0001F468\u200D\U0001F469\u200D\U0001F467.txt",
              "e\u0301 combining.txt", "\u00e9 composed.txt", "zero\u200bwidth.txt", "\u202Egnp.exe", "tab\u00a0nbsp.txt",
              "\ud83d lone surrogate.txt", "ｆｕｌｌｗｉｄｔｈ.txt", "\u0e44\u0e17\u0e22.txt", "\ud55c\uad6d\uc5b4.txt"]:
        try:
            put(os.path.join(odd, n), text="x")
        except (OSError, UnicodeError) as e:
            said.append("not made: %r (%s)" % (n, e))
    # Device names.
    for n in ["con.txt", "NUL", "aux", "COM1.log", "lpt9"]:
        try:
            put(os.path.join(odd, n), text="x")
        except OSError as e:
            said.append("not made: %r (%s)" % (n, e))
    # Sizes.
    for n, s in [("empty.bin", 0), ("one byte.bin", 1), ("1023 bytes.bin", 1023), ("1024 bytes.bin", 1024), ("1 MB.bin", 1 << 20)]:
        put(os.path.join(odd, n), size=s)
    for n, s in [("sparse 4 GB.bin", 4 << 30), ("sparse 4 GB less 1.bin", (4 << 30) - 1), ("sparse 1 TB.bin", 1 << 40),
                 ("sparse 999 KB.bin", 999 * 1024), ("sparse 1000 KB.bin", 1000 * 1024)]:
        if not sparse(os.path.join(odd, n), s):
            said.append("not made: %s" % n)
    # Dates: 1601, 1970, a summer-time edge, far in the future.
    for n, t in [("date 1980.txt", 315532800), ("date 1970.txt", 86400), ("date 2038.txt", 2147483647), ("date 2100.txt", 4102444800),
                 ("date 2019 summer.txt", 1546300800), ("date now.txt", None)]:
        put(os.path.join(odd, n), text="x", mtime=t)
    # Attributes: read-only 1, hidden 2, system 4, archive 0x20, all.
    for n, a in [("attr readonly.txt", 1), ("attr hidden.txt", 2), ("attr system.txt", 4), ("attr hidden system.txt", 6),
                 ("attr all.txt", 0x27), ("attr none.txt", 0x80)]:
        put(os.path.join(odd, n), text="x", attrs=a)
    # Folders.
    for n in ["folder1", "folder2", "folder10", "Folder3", ".dotfolder", "folder.with.ext", "Tom & Jerry", "empty folder",
              "hidden folder", "readonly folder", "\u65e5\u672c\u8a9e folder", "y" * 200 + " long folder"]:
        os.makedirs(lp(os.path.join(odd, n)), exist_ok=True)
    k32.SetFileAttributesW(lp(os.path.join(odd, "hidden folder")), 0x12)
    k32.SetFileAttributesW(lp(os.path.join(odd, "readonly folder")), 0x11)
    put(os.path.join(odd, "folder1", "inside.txt"), size=5000)
    put(os.path.join(odd, "folder2", "inside 2.txt"), size=70000)
    put(os.path.join(odd, "readonly folder", "ro.txt"), text="x", attrs=1)
    # Links: a junction needs no right; a symbolic link does (developer mode or admin).
    import subprocess
    r = subprocess.run(["cmd", "/c", "mklink", "/J", os.path.join(odd, "junction to folder1"), os.path.join(odd, "folder1")],
                       capture_output=True)
    if r.returncode:
        said.append("no junction")
    for name, target, flag in [("symlink to file1.txt", "file1.txt", []), ("symlink to folder2", "folder2", ["/D"]),
                               ("broken symlink", "not there.txt", []), ("loop", ".", ["/D"])]:
        r = subprocess.run(["cmd", "/c", "mklink"] + flag + [os.path.join(odd, name), target], capture_output=True)
        if r.returncode:
            said.append("no symbolic link: %s" % name)
    try:
        os.link(lp(os.path.join(odd, "file1.txt")), lp(os.path.join(odd, "hardlink to file1.txt")))
    except OSError:
        said.append("no hard link")

    # A path past MAX_PATH.
    deep = os.path.join(root, "deep")
    at = deep
    for i in range(12):
        at = os.path.join(at, "level %02d with a fairly long folder name" % i)
    os.makedirs(lp(at), exist_ok=True)
    for i in range(5):
        put(os.path.join(at, "deep file %d.txt" % i), size=3000 * i)
    os.makedirs(lp(os.path.join(at, "deeper folder")), exist_ok=True)
    put(os.path.join(at, "deeper folder", "bottom.txt"), text="bottom")

    # Many.
    if many:
        m = os.path.join(root, "many")
        os.makedirs(lp(m), exist_ok=True)
        exts = [".txt", ".jpg", ".cpp", ".h", ".png", ".json", ".log", ""]
        for i in range(many):
            name = "%d-item %06x %d%s" % (i, (i * 2654435761) % 16777216, i % 97, exts[i % len(exts)])
            open(lp(os.path.join(m, name)), "wb").close()
        for i in range(many // 10):
            os.mkdir(lp(os.path.join(m, "dir %05d" % i)))

    # A small tree for operations.
    ops = os.path.join(root, "ops")
    for d in ["from", "from\\sub", "from\\sub\\deeper", "from\\empty", "from\\a\u00e7\u00e3o", "to"]:
        os.makedirs(lp(os.path.join(ops, d)), exist_ok=True)
    n = 0
    for d in ["from", "from\\sub", "from\\sub\\deeper", "from\\a\u00e7\u00e3o"]:
        for f in range(6):
            p = os.path.join(ops, d, "file %d.%s" % (f, ["txt", "bin", "JPG"][f % 3]))
            put(p, size=[0, 1, 5000, 70000, 300000][(n * 7 + f) % 5], mtime=1583298368 + 60 * n)
            if f == 3:
                k32.SetFileAttributesW(lp(p), 1)
            if f == 4 and d != "from":
                k32.SetFileAttributesW(lp(p), 2)
            n += 1

    for s in said:
        print(s)
    print("made", root)


if __name__ == "__main__":
    main()
