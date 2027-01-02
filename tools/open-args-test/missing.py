"""A path on the command line that is not there: said in the window, with a picture of it.

    python tools/open-args-test/missing.py <filo.exe> <scratch folder>

Three starts, each a portable copy under an instance name of its own (as
run.py: another Filo that runs is not touched, no real mouse or keys):

  first     filo <missing> <alpha>      one window on alpha, the note in it
  alone     filo <missing>              the Start folder, the note in it
  running   filo <alpha>, then a second  filo <missing> <beta>
                                        a window on beta in the first Filo,
                                        the note in the window in front

The windows' titles are checked here; the note is read in the pictures
(<scratch folder>/missing-<case>-<n>.png). About 15 seconds.
"""
import json
import os
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "jobs-drive"))
import drive as d   # noqa: E402

EXE, ROOT = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
T = os.path.join(ROOT, "tree")
for folder in ["alpha", "beta"]:
    os.makedirs(os.path.join(T, folder), exist_ok=True)
    open(os.path.join(T, folder, "f1.txt"), "w").close()


def start(name):
    app = os.path.join(ROOT, "app-missing-" + name)
    shutil.rmtree(app, ignore_errors=True)   # (this script's own)
    os.makedirs(app)
    shutil.copy(EXE, os.path.join(app, "filo.exe"))
    with open(os.path.join(app, "settings.json"), "w") as f:
        json.dump({"start.from": 3, "start.custom": os.path.join(T, "alpha")}, f)
    return [os.path.join(app, "filo.exe"), "--instance=openargs-missing-" + name]


def titles(pid):
    return sorted(d.title(w) for w in d.windows_of(pid) if d.title(w))


CASES = {
    "first": ([os.path.join(T, "nowhere"), os.path.join(T, "alpha")], None, ["alpha"]),
    "alone": ([os.path.join(T, "nowhere")], None, ["alpha"]),
    "running": ([os.path.join(T, "alpha")], [os.path.join(T, "nowhere"), os.path.join(T, "beta")], ["alpha", "beta"]),
}

bad = 0
for name, (first, later, want) in CASES.items():
    cmd = start(name)
    proc = subprocess.Popen(cmd + first, cwd=T)
    try:
        time.sleep(2.5)
        if later:
            subprocess.run(cmd + later, cwd=T, timeout=20)
            time.sleep(2.0)
        got = titles(proc.pid)
        for i, h in enumerate(w for w in d.windows_of(proc.pid) if d.title(w)):
            d.shot(h, os.path.join(ROOT, "missing-%s-%d.png" % (name, i)))
        ok = got == want
        bad += 0 if ok else 1
        print("%s %-8s %s" % ("ok  " if ok else "BAD ", name, got))
    finally:
        proc.terminate()   # (its own process, by its handle)
        proc.wait(timeout=10)
sys.exit(1 if bad else 0)
