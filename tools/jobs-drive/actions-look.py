"""The actions that were the menus' alone, run by a key, and a setting's hint that names an
action's keys after the key was changed -- pictured, nothing brought forward.

    python tools/jobs-drive/actions-look.py <filo.exe> <scratch folder>

A portable copy whose keys.json gives F-keys to the actions (posted keys carry no Ctrl or Alt):

  one       a tree of one folder: select all (F4), "Open the selected folder in a new window" (F6)
            -> a second window on that folder
  refused   the same tree: "Empty the bin" (F8) outside the bin, then "Extract here" (F7) on a folder
            -> each says why in the status bar (actions-refused-*.png)
  hint      "Search this folder" given F11 alone; Settings (F9), its Search page
            -> "Typing starts a search" says "Off: F11 only." (actions-hint-*.png)

The windows' titles are printed; the notes and the hint are read in the pictures. About 40 seconds.
"""
import json
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
EXE, ROOT = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
TREE = os.path.join(ROOT, "tree")
os.makedirs(os.path.join(TREE, "a folder"), exist_ok=True)

KEYS = {"selectAll": ["F4", ""], "openNewWindow": ["F6", ""], "extractHere": ["F7", ""], "emptyBin": ["F8", ""],
        "settings": ["F9", ""], "find": ["F11", ""]}
F4, F6, F7, F8, F9 = "0x73", "0x75", "0x76", "0x77", "0x78"


def run(name, steps):
    app = os.path.join(ROOT, "app-actions-" + name)
    shutil.rmtree(app, ignore_errors=True)   # (this script's own)
    os.makedirs(app)
    shutil.copy(EXE, os.path.join(app, "filo.exe"))
    with open(os.path.join(app, "settings.json"), "w") as f:
        f.write("{}")
    with open(os.path.join(app, "keys.json"), "w") as f:
        json.dump(KEYS, f)
    out = subprocess.run([sys.executable, os.path.join(HERE, "drive.py"), steps, os.path.join(app, "filo.exe"),
                          "--instance=actionslook-" + name, TREE], capture_output=True, text=True, stdin=subprocess.DEVNULL)
    print("[%s] exit %d\n%s%s" % (name, out.returncode, out.stdout, out.stderr))


shot = lambda name: os.path.join(ROOT, "actions-" + name)
run("one", "wait:4000;size:1100,700;wait:2500;key:%s;wait:600;key:%s;wait:3000;shots:%s" % (F4, F6, shot("one")))
run("refused", "wait:4000;size:1100,700;wait:2500;key:%s;wait:1200;shot:%s-bin.png;key:%s;wait:800;key:%s;wait:2500;shot:%s-zip.png"
    % (F8, shot("refused"), F4, F7, shot("refused")))
run("hint", "wait:4000;size:1100,700;wait:2500;key:%s;wait:3000;win:Filo settings;click:60,306;wait:1500;shots:%s" % (F9, shot("hint")))
