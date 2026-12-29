"""drive.py's steps read from a file (one a line, '#' for a comment), with more kinds:

    python bdrive.py <steps file> <exe> [args...]

    run:<command line>   run through the shell and waited for, between two steps
                         (an outside change to the folder the window shows)
    py:<python code>     the same, as Python (os, shutil, time, pathlib.Path at hand)
    keys:<name> <n>      a key `n` times (names as in go.ps1: down, up, enter, f2...)
    title                prints the current window's title
    count                prints how many visible windows the process has, and their titles
    cpu:<ms>             prints the process's CPU time used over that long (an idle window uses none)
    mem                  prints the process's working set and private bytes

Everything else is drive.py's (wait, size, key, text, click, rclick, win, need, shot, shots).
{name} in a step is the key of that name. The program is ended when the steps are done.
"""
import ctypes
import ctypes.wintypes as wt
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "jobs-drive"))
import drive as d   # noqa: E402

user32 = d.user32
k32 = ctypes.windll.kernel32
psapi = ctypes.windll.psapi

VK = {"f1": 0x70, "f2": 0x71, "f3": 0x72, "f4": 0x73, "f5": 0x74, "f6": 0x75, "f7": 0x76, "f8": 0x77, "f9": 0x78, "f11": 0x7A,
      "f12": 0x7B, "del": 0x2E, "enter": 0x0D, "menu": 0x5D, "down": 0x28, "up": 0x26, "left": 0x25, "right": 0x27, "end": 0x23,
      "home": 0x24, "esc": 0x1B, "back": 0x08, "tab": 0x09, "pgdn": 0x22, "pgup": 0x21, "space": 0x20}


class FT(ctypes.Structure):
    _fields_ = [("lo", wt.DWORD), ("hi", wt.DWORD)]


def cpu_ms(handle):
    c, e, k, u = FT(), FT(), FT(), FT()
    k32.GetProcessTimes(wt.HANDLE(handle), ctypes.byref(c), ctypes.byref(e), ctypes.byref(k), ctypes.byref(u))
    return (((k.hi << 32) | k.lo) + ((u.hi << 32) | u.lo)) / 10000.0


class PMC(ctypes.Structure):
    _fields_ = [("cb", wt.DWORD), ("faults", wt.DWORD), ("peak_ws", ctypes.c_size_t), ("ws", ctypes.c_size_t),
                ("qpp", ctypes.c_size_t), ("qp", ctypes.c_size_t), ("qnpp", ctypes.c_size_t), ("qnp", ctypes.c_size_t),
                ("pagefile", ctypes.c_size_t), ("peak_pagefile", ctypes.c_size_t), ("private", ctypes.c_size_t)]


def mem(handle):
    m = PMC()
    m.cb = ctypes.sizeof(PMC)
    psapi.GetProcessMemoryInfo(wt.HANDLE(handle), ctypes.byref(m), m.cb)
    return m.ws, m.private


def key(h, vk):
    user32.PostMessageW(h, d.WM_KEYDOWN, vk, 0)
    user32.PostMessageW(h, d.WM_KEYUP, vk, 0)
    time.sleep(0.03)


def main():
    steps_file, exe, args = sys.argv[1], sys.argv[2], sys.argv[3:]
    steps = [s.rstrip("\n") for s in open(steps_file, encoding="utf-8")]
    si = subprocess.STARTUPINFO()
    si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    si.wShowWindow = d.SW_SHOWNOACTIVATE
    proc = subprocess.Popen([exe] + args, cwd=os.path.dirname(exe), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                            startupinfo=si)
    handle = int(proc._handle)
    try:
        main_window = None
        for _ in range(150):
            ws = [w for w in d.windows_of(proc.pid) if d.title(w)]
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
        for step in steps:
            step = step.strip()
            if not step or step.startswith("#"):
                continue
            if proc.poll() is not None:
                print("the program ended by itself before '%s', code %s" % (step, proc.returncode))
                return 1
            kind, _, arg = step.partition(":")
            if kind.startswith("{") and kind.endswith("}") and kind[1:-1] in VK:
                key(h, VK[kind[1:-1]])
            elif kind == "wait":
                time.sleep(int(arg) / 1000)
            elif kind == "size":
                w, ht = map(int, arg.split(","))
                user32.SetWindowPos(h, 0, 0, 0, w, ht, 0x0002 | 0x0004 | 0x0010)
            elif kind == "key":
                key(h, int(arg, 0))
            elif kind == "keys":
                name, n = arg.split()
                for _ in range(int(n)):
                    key(h, VK[name])
            elif kind == "seq":
                # seq:<key names...> <times> [<ms between keys>]: the keys in a row, over and over
                parts = arg.split()
                gap = 0.0
                if len(parts) >= 3 and parts[-1].isdigit() and parts[-2].isdigit():
                    gap = int(parts.pop()) / 1000
                n = int(parts.pop())
                for _ in range(n):
                    for name in parts:
                        user32.PostMessageW(h, d.WM_KEYDOWN, VK[name], 0)
                        user32.PostMessageW(h, d.WM_KEYUP, VK[name], 0)
                        if gap:
                            time.sleep(gap)
                    if proc.poll() is not None:
                        break
            elif kind == "text":
                for ch in arg:
                    user32.PostMessageW(h, d.WM_CHAR, ord(ch), 0)
                    time.sleep(0.02)
            elif kind in ("click", "rclick"):
                x, y = map(int, arg.split(","))
                down, up, flag = (d.WM_LBUTTONDOWN, d.WM_LBUTTONUP, 1) if kind == "click" else (0x0204, 0x0205, 2)
                user32.PostMessageW(h, d.WM_MOUSEMOVE, 0, d.lparam(x, y))
                time.sleep(0.05)
                user32.PostMessageW(h, down, flag, d.lparam(x, y))
                time.sleep(0.08)
                user32.PostMessageW(h, up, 0, d.lparam(x, y))
            elif kind == "wheel":
                x, y, delta = map(int, arg.split(","))
                pt = wt.POINT(x, y)
                user32.ClientToScreen(h, ctypes.byref(pt))
                user32.PostMessageW(h, 0x020A, (delta & 0xFFFF) << 16, d.lparam(pt.x, pt.y))
            elif kind == "win":
                if not arg:
                    h = main_window
                    continue
                found = None
                for _ in range(100):
                    found = next((w for w in d.windows_of(proc.pid) if d.title(w).startswith(arg)), None)
                    if found or proc.poll() is not None:
                        break
                    time.sleep(0.1)
                if not found:
                    print("no window titled '%s' (there: %s)" % (arg, ", ".join("'%s'" % d.title(w) for w in d.windows_of(proc.pid))))
                    return 1
                h = found
            elif kind == "need":
                for _ in range(30):
                    if len(d.windows_of(proc.pid)) >= int(arg) or proc.poll() is not None:
                        break
                    time.sleep(0.1)
                if len(d.windows_of(proc.pid)) < int(arg):
                    print("%s windows were to be there" % arg)
                    return 1
            elif kind == "shot":
                d.shot(h, arg)
            elif kind == "shots":
                for n, w in enumerate(d.windows_of(proc.pid)):
                    d.shot(w, "%s-%d.png" % (arg, n))
                    print("shots %s-%d '%s'" % (arg, n, d.title(w)))
            elif kind == "run":
                r = subprocess.run(arg, shell=True, capture_output=True, text=True)
                if r.returncode:
                    print("run failed (%d): %s\n%s" % (r.returncode, arg, r.stderr.strip()))
            elif kind == "py":
                exec(arg, {"os": os, "shutil": shutil, "time": time, "Path": Path, "subprocess": subprocess})
            elif kind == "title":
                print("title: '%s'" % d.title(h))
            elif kind == "count":
                print("windows: %s" % ", ".join("'%s'" % d.title(w) for w in d.windows_of(proc.pid)))
            elif kind == "cpu":
                a = cpu_ms(handle)
                time.sleep(int(arg) / 1000)
                print("cpu: %.0f ms over %s ms" % (cpu_ms(handle) - a, arg))
            elif kind == "mem":
                ws, priv = mem(handle)
                print("mem: working set %.1f MB, private %.1f MB" % (ws / 1048576, priv / 1048576))
            elif kind == "say":
                print(arg)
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
