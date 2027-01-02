"""Review round 3 (2027-01-01), part c: the manifests (a description, a publisher,
an id under the author's own name) and the README (the undo list's limit, a
download link that follows the releases, marks, hashes, sessions, --instance)."""
from subst import sub

sub('Manifest.json', [('"description": "Filo",', '"description": "Filo file explorer",')])
sub('WindowsManifest.json', [('"description": "Filo",', '"description": "Filo file explorer",'),
                             ('"publisher": ""', '"publisher": "riozebratubo"')])
sub('LinuxManifest.json', [('"id": "com.dil.filo",', '"id": "io.github.riozebratubo.filo",')])
sub('MacManifest.json', [('"bundle_id": "com.dil.filo",', '"bundle_id": "io.github.riozebratubo.filo",')])
sub('src/mac/bridge_mac.mm', [('@"com.dil.filo.cut"', '@"io.github.riozebratubo.filo.cut"')])

sub('README.md', [
    ('Windows: get it here: https://github.com/riozebratubo/filo/releases/download/1.0.2/filo.exe.',
     'Windows: get the latest release here: https://github.com/riozebratubo/filo/releases/latest/download/filo.exe.'),
    ("There's one journal for all windows, with no limit on undo steps.",
     "There's one journal for all windows, and it keeps the last 200 steps (fewer when they are huge: a million items in all)."),
    ('''- **Zip built in.** Compress to `.zip`, extract here, extract to a folder, extract to.
''', '''- **Zip built in.** Compress to `.zip`, extract here, extract to a folder, extract to.
- **Marks.** `Space` marks the selected items with a dot that stays: it is kept with the folder, across restarts, until you take it off. `Alt+Space` goes to the next marked item; marked items can be selected together, sorted first, or shown in a Mark column.
- **Hashes.** A Hash column (CRC-32, MD5, SHA-1 or SHA-256) worked out in the background for the files in view, Copy hash for the selection, and a Hashes window with all four for one file.
- **Sessions.** Save the windows you have open, each with its folder and place, under a name, and load them again later; one session can follow your windows by itself and come back at the next start. Off until you switch it on (Settings, Sessions).
'''),
    ('''Given several, Filo opens one window per folder, and files from the same folder are selected together in its window. Paths that do not exist are skipped. For more than 10''',
     '''Given several, Filo opens one window per folder, and files from the same folder are selected together in its window. Paths that do not exist are skipped, and said in the window's status bar. For more than 10'''),
    ('''`--min` is about the one path after it, and can be given several times; `--all-min` is about every path, wherever it stands. A folder named both with and without `--min` opens normally. With no path given they change nothing.
''', '''`--min` is about the one path after it, and can be given several times; `--all-min` is about every path, wherever it stands. A folder named both with and without `--min` opens normally. With no path given they change nothing.

`--instance=<name>` starts a Filo of its own beside the one that runs, with windows of its own: a Filo started with the same name hands its folders to that one.
'''),
    ('''| Undo / redo | `Ctrl+Z` / `Ctrl+Y`, `Ctrl+Shift+Z` |
''', '''| Undo / redo | `Ctrl+Z` / `Ctrl+Y`, `Ctrl+Shift+Z` |
| Mark or unmark / next marked / previous marked | `Space` / `Alt+Space` / `Alt+Shift+Space` |
'''),
])
