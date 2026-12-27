"""The edit that made README.md speak of three systems (M7), kept as its record. Each text is
replaced once, where it is; nothing is written when one is not there exactly once. Run from
the repository's top:

    python tools/readme-platforms.py
"""
import io

EDITS = [
    ('**Fi-lo because qui-lo. A fast, lean file explorer for Windows.**',
     '**Fi-lo because qui-lo. A fast, lean file explorer for Windows, Linux and macOS.**'),

    ('The last one alone may restore your love for Android.\n',
     'The last one alone may restore your love for Android.\n\n'
     'Filo began on Windows, and Windows is where it is released and where everything below holds. '
     'It now builds and runs on Linux and macOS too, from the same code: '
     'see [On Linux and macOS](#on-linux-and-macos) for what is the same there and what is not.\n'),

    ('Get it here: https://github.com/riozebratubo/filo/releases/download/1.0.2/filo.exe.',
     'Windows: get it here: https://github.com/riozebratubo/filo/releases/download/1.0.2/filo.exe.\n\n'
     'Linux and macOS: there is no release yet. [Build it](#building-filo): it is one command.'),

    ('- **Folders are read through the NT directory API** on a worker thread, Filo windows are responsive the whole time',
     '- **Folders are read through the system\'s fastest call** (the NT directory API on Windows, `getdents64` and `statx` '
     'on Linux, `getattrlistbulk` on macOS) on a worker thread, Filo windows are responsive the whole time'),

    ('delete (restored from the Recycle Bin), batch rename', 'delete (restored from the Recycle Bin, or the Trash), batch rename'),

    ('- Prefer Windows\' own progress and conflict dialogs? One setting each.',
     '- On Windows, prefer its own progress and conflict dialogs? One setting each.'),

    ('cloud files pinned or unpinned. It works on many items at once',
     'cloud files pinned or unpinned. On Linux and macOS: the dates, the permission bits, the owner and the group. '
     'It works on many items at once'),

    ('Windows\' handling of phones (MTP) is slow, hangs, and can\'t really be cancelled. Filo talks to phones, tablets, cameras and players **itself**:',
     'Windows\' handling of phones (MTP) is slow, hangs, and can\'t really be cancelled. Filo talks to phones, tablets, cameras and players **itself** '
     '(on Windows only, for now):'),

    ('- Light, dark or follow Windows, with the system accent colour.',
     '- Light, dark or follow the system, with the system accent colour.'),

    ('- Settings, keys and commands are readable JSON in `%APPDATA%\\Filo`. Edit them by hand while Filo runs, and it picks the changes up.\n'
     '- Put a `settings.json` next to `filo.exe` and Filo becomes **portable**. Everything stays in that folder.',
     '- Settings, keys and commands are readable JSON in `%APPDATA%\\Filo` (`~/.config/filo` on Linux, '
     '`~/Library/Application Support/Filo` on macOS). Edit them by hand while Filo runs, and it picks the changes up.\n'
     '- Put a `settings.json` next to `filo.exe` and Filo becomes **portable**. Everything stays in that folder. '
     '(On Linux: next to the program, or next to the `.AppImage` file. Not on macOS, where that would be inside the app\'s bundle.)'),

    ('All of them can be changed under **Settings → Keys**.',
     'All of them can be changed under **Settings → Keys**.\n\n'
     'On macOS the defaults are the Mac\'s own where it has one, with Command for Ctrl: `Cmd+[` / `Cmd+]` back and forward, '
     '`Cmd+R` refresh, `Shift+Cmd+G` type a path, `Cmd+I` edit properties, `Cmd+Backspace` delete, `Option+Cmd+Backspace` delete for good, '
     '`Cmd+1` / `2` / `3` the views, `Shift+Cmd+.` hidden items. The key above stays as each action\'s second key.'),

    ('1. Download `filo.exe` from [Releases](../../releases).\n2. Run it. There\'s nothing to install.\n\n'
     '**Requirements:** Windows 10 or 11, 64-bit.',
     '1. Download `filo.exe` from [Releases](../../releases).\n2. Run it. There\'s nothing to install.\n\n'
     '**Requirements:** Windows 10 or 11, 64-bit. Built from source: Linux (x86_64 or arm64; checked on GNOME, Wayland), '
     'macOS 12 or later (Apple Silicon or Intel).\n\n'
     '---\n\n'
     '## On Linux and macOS\n\n'
     'The same Filo, from the same code: the windows, the tree, type-to-filter and search, sorting and views, sessions, '
     'the settings window, keys, the palette, batch rename, your own commands, zip, the copy queue with pause and resume, '
     'undo and redo. Each system does the system\'s part its own way:\n\n'
     '| | Windows | Linux | macOS |\n'
     '| --- | --- | --- | --- |\n'
     '| Deleted items | Recycle Bin | the desktop\'s Trash (freedesktop.org), per volume | the system\'s Trash |\n'
     '| Live folders | change notifications, the NTFS journal | inotify | FSEvents |\n'
     '| Copies | `CopyFile2`, Windows\' own engine behind Filo\'s | reflink where the volume can, `copy_file_range` | `clonefile` on APFS, `copyfile` |\n'
     '| Properties | dates, attributes, compression, encryption, cloud pins | dates, permission bits, owner, group | the same as Linux |\n'
     '| "Permission denied" | Windows\' own prompt | "Try as administrator" (polkit) | "Try as administrator" (the system\'s prompt) |\n'
     '| Icons and thumbnails | the shell\'s | the icon theme, the desktop\'s thumbnail cache | the workspace\'s, Quick Look |\n'
     '| "Open with" | the shell\'s menu | Filo\'s own list, from the desktop\'s applications | Filo\'s own list, from Launch Services |\n'
     '| Tree\'s first section | This PC: the drives | Computer: Home, File System, the mounts | Locations: Home, Applications, iCloud Drive, the volumes |\n'
     '| Mouse wheel "follow the system" | the mouse settings\' lines | KDE\'s lines; 3 elsewhere | the system\'s scrolling speed |\n\n'
     'Not there (yet, or by nature):\n\n'
     '- **Phones and cameras (MTP)** are Windows only for now.\n'
     '- **The system\'s own context menu and Properties window**, This PC and Network as places, and the choice of Windows\' '
     'copy engine and dialogs: those are the Windows shell\'s. Filo\'s own menu is the menu.\n'
     '- **On macOS:** applications and other bundles show as one item and open as one; the Trash lists what Filo put there '
     '(everything, once Filo has Full Disk Access); Finder tags, Finder extensions and Spotlight are not used.\n'
     '- **On Linux:** a volume where no trash can be made refuses Delete and says so (Shift+Delete deletes for good); '
     'hidden means a dot-name.\n\n'
     'These two are young next to the Windows one: built and tried by scripts on one machine each, '
     'with less of the by-hand use the Windows build has had. Keep backups, as always.'),

    ('Filo is written in C++ on top of the Windows API, with its UI built on',
     'Filo is written in C++ on top of each system\'s own API (Win32 and NT, Linux\'s system calls, Cocoa and Darwin), with its UI built on'),

    ('Filo is a Windows app built with [DIL](https://github.com/riozebratubo/dil), and it is DIL\'s build script that builds it.',
     'Filo is built with [DIL](https://github.com/riozebratubo/dil), and it is DIL\'s build script that builds it, on each system.'),

    ('**1. Get DIL and Filo, side by side.**', '### On Windows\n\n**1. Get DIL and Filo, side by side.**'),

    ('DIL\'s BUILD.md, "Which DIL builds an app", has the details.\n',
     'DIL\'s BUILD.md, "Which DIL builds an app", has the details.\n\n'
     '### On Linux and macOS\n\n'
     'The same three steps, with DIL\'s shell scripts:\n\n'
     '```sh\n'
     'git clone https://github.com/riozebratubo/dil\n'
     'git clone https://github.com/riozebratubo/filo\n'
     'cd dil\n'
     './install-deps-linux.sh --no-android      # Linux, once (--dry-run shows what it would do)\n'
     './install-deps-macos.sh                   # macOS, once (Xcode\'s command-line tools)\n'
     './build.sh ../filo --platform linux --local-dil\n'
     './build.sh ../filo --platform macos --local-dil\n'
     '```\n\n'
     'Linux gives an AppImage under `out/` (`--no-appimage` stops at the plain program in `out/filo-linux-<arch>/`). '
     'macOS gives `out/filo-macos/Filo.app` and its zip: universal, ad hoc signed. Add `--run` to start what was built.\n'),

]

s = io.open('README.md', encoding='utf-8', newline='').read()
for old, new in EDITS:
    if s.count(old) != 1:
        raise SystemExit('%d of %r' % (s.count(old), old[:70]))
    s = s.replace(old, new)
io.open('README.md', 'w', encoding='utf-8', newline='').write(s)
print('written README.md')
