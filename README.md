# Filo

**Fi-lo because qui-lo. A fast, lean file explorer for Windows, Linux and macOS.**

Filo is one small `.exe` (one AppImage on Linux, one app on macOS), no need to install it and it needs no runtime. It opens a folder with half a million files in an instant, has undo for every file operation, a copy queue that knows your disks, batch rename, your own commands triggered by hotkeys and fast phone browsing that you can cancel. The last one alone may restore your love for Android.

Filo began on Windows, and Windows is where it is released and where everything below holds. It now builds and runs on Linux and macOS too, from the same code: see [On Linux and macOS](#on-linux-and-macos) for what is the same there and what is not.

## Download

Windows: get the latest release here: https://github.com/riozebratubo/filo/releases/latest/download/filo.exe.

Linux and macOS: there is no release yet. [Build it](#building-filo): it is one command.

---

## At a glance

|                                                              | **Filo** | Windows Explorer | The other lean and fast alternative |
| ------------------------------------------------------------ | :------: | :--------------: | :---------------------------------: |
| One small portable `.exe`                      | ✅ ~3 MB | ❌ part of Windows | ✅ |
| Huge folders opens with no lag                | ✅ | ❌ | ✅ |
| Folder sizes in the list, chosen per SSD / HDD     | ✅ | ❌ | ✅ |
| Type to filter with partial letters   | ✅ | ❌ | ✅ |
| Undo **and redo** of every file operation | ✅ | ⚠️ limited | ❌ |
| Batch rename: tokens, regex, case, live preview              | ✅ | ❌ | ✅ |
| Run your own programs on the selection by hotkey                | ✅ | ❌ | ❌ |
| Edit dates and attributes of files              | ✅ | ❌ | ❌ |
| Copies queued per physical disk with pause and reorder      | ✅ | ❌ | ❌ |
| Phones and cameras (MTP) working fast and you can cancel operations | ✅ | ❌ | ❌ |

---

## Why use Filo?

### Filo is really fast

- **Folders are read through the system's fastest call** (the NT directory API on Windows, `getdents64` and `statx` on Linux, `getattrlistbulk` on macOS) on a worker thread, Filo windows are responsive the whole time
- **Changes show up quickly** Each window watches its folder and applies new, removed and renamed items in place, not affecting your selection and scroll position
- **Folder sizes all the time (when we can)** in the background for the folder you're looking at. They stay up to date as things change and you can choose where it happens: SSDs, hard disks, network shares
- **One process for all the windows** A new window opens quickly when you need it

### Search just by typing

- **Just type** Typing in a folder filters it. Full matches come first, then partial ones, where the letters only have to appear in order. The matched letters are highlighted
- **Need better searching? Just `Ctrl+f`** You can now search subfolders and have more control

### File operations you can trust

- **Undo and redo everything.** Copy, move, rename, new, delete (restored from the Recycle Bin, or the Trash), batch rename and property edits. There's one journal for all windows, and it keeps the last 200 steps (fewer when they are huge: a million items in all).
- **A queue that knows your disks.** Jobs on the same physical disk (or the same server) take turns instead of thrashing it. Jobs on different disks run side by side. A waiting job can be cancelled, moved up or down, or started now.
- **One progress window for everything,** with pause and cancel. You can close the last window and let the jobs finish in the background.
- **A real conflict dialog:** replace, skip, keep both, or replace if newer, for one name or all of them. It shows sizes and dates, and folders are merged.
- On Windows, prefer its own progress and conflict dialogs? One setting each.

### Tools Explorer never had

- **Batch rename** (F2 on several items, or `Ctrl+Shift+R`): `[N]` name, `[E]` extension, `[C]` counter (start, step, digits), `[YMD]` and `[hms]` modified date and time, `[P]` parent folder. Find and replace, plain or regex, and case changes. A live preview marks clashes in red, and the whole rename is one undo step.
- **Your own commands.** Run any program on the selection with a hotkey, from the context menu or from the toolbar. Placeholders: `{items}` `{item}` `{folder}` `{name}` `{stem}` `{ext}`. A command can run once for all items or once per item, and can be limited to files, folders or extensions.
- **Edit files properties** (`Alt+Enter`): created, modified and accessed dates; Read-only, Hidden, System, Archive and Not indexed (three-state across a selection); NTFS compression and EFS encryption; cloud files pinned or unpinned. On Linux and macOS: the dates, the permission bits, the owner and the group. It works on many items at once, optionally including everything inside the selected folders, and the edit is one undo step.
- **Zip built in.** Compress to `.zip`, extract here, extract to a folder, extract to.
- **Marks.** `Space` marks the selected items with a dot that stays: it is kept with the folder, across restarts, until you take it off. `Alt+Space` goes to the next marked item; marked items can be selected together, sorted first, or shown in a Mark column.
- **Hashes.** A Hash column (CRC-32, MD5, SHA-1 or SHA-256) worked out in the background for the files in view, Copy hash for the selection, and a Hashes window with all four for one file.
- **Sessions.** Save the windows you have open, each with its folder and place, under a name, and load them again later; one session can follow your windows by itself and come back at the next start. Off until you switch it on (Settings, Sessions).

### Stellar phones and cameras handling

Windows' handling of phones (MTP) is slow, hangs, and can't really be cancelled. Filo talks to phones, tablets, cameras and players **itself** (on Linux and macOS too, where it is newly written and not yet tried on a real phone: see below):

- A **Devices** section in the tree, and a tile for each storage.
- Listings are cached and kept fresh by the device's own events. Thumbnails come from the device.
- **Every copy can be stopped.** A cancelled or failed copy doesn't leave a half-written file behind.
- Drag items out to any program, or copy and paste them, just like files on disk.
- Search a device's folders as fast as your own disks: the walk happens once and is kept in memory.

### Made to fit you

- **A settings window that covers everything:** fonts, text size, a zoom for everything (50 % to 250 %), row height, accent and background colours, zebra rows, date and size formats, tree sections (Pinned, Recent, This PC, Devices, Places, Storage), the search bar's position, where new windows open, and more. It has its own search, and changes apply immediately.
- **Every action can be rebound,** with a main and an alternative key for each: those with no key of their own too (Extract here, Open in a new window, Hashes, Restore, Empty the bin...). Clashes are shown, and you can reset one key or all of them. `Ctrl+Shift+P` finds any of them by name.
- **Windows remember their places.** Each numbered window comes back where you left it, with its tree width and columns, on the right monitor. The last session can reopen too.
- Light, dark or follow the system, with the system accent colour.

### Portable and plain by design

- Settings, keys and commands are readable JSON in a folder under `%APPDATA%\Filo` named after the folder `filo.exe` runs from (`%APPDATA%\Filo\D-apps-Filo` for `D:\apps\Filo\filo.exe`; `~/.config/filo` on Linux, `~/Library/Application Support/Filo` on macOS). Edit them by hand while Filo runs, and it picks the changes up. **Settings → About** says where they are.
- On Windows each copy of `filo.exe` so keeps its own settings: a test copy never writes the installed one's. Moved to another folder, Filo starts with the default settings; copy the files of the old folder under `%APPDATA%\Filo` into the new one to keep them.
- Put a `settings.json` next to `filo.exe` and Filo becomes **portable**. Everything stays in that folder. (On Linux: next to the program, or next to the `.AppImage` file. Not on macOS, where that would be inside the app's bundle.)

---

## New windows

Filo opens **new windows, not tabs**, and has **no split pane and no preview pane**. One folder per window, every window equal, all in one process. If you want two folders side by side, open two windows (`Ctrl+N`).

---

## From the command line

```
filo.exe D:\photos                       a window on that folder
filo.exe D:\photos\a.jpg                 its folder, with the file selected
filo.exe D:\music D:\photos\a.jpg D:\photos\b.jpg
filo.exe D:\music --min D:\photos        D:\photos opens minimized
filo.exe --all-min D:\music D:\photos    both open minimized
```

Given several, Filo opens one window per folder, and files from the same folder are selected together in its window. Paths that do not exist are skipped, and said in the window's status bar. For more than 10 folders it asks first (Settings, File operations, "Ask before opening more than"). If Filo is already running, it opens the windows.

`--min` is about the one path after it, and can be given several times; `--all-min` is about every path, wherever it stands. A folder named both with and without `--min` opens normally. With no path given they change nothing.

`--instance=<name>` starts a Filo of its own beside the one that runs, with windows of its own: a Filo started with the same name hands its folders to that one.

`--` ends the options: what follows is a path, whatever it begins with (`filo.exe -- --old`). A mistyped option (`--allmin`) is said in the window's status bar, with the one that was meant. `--help` lists all this and `--version` says the version, where Filo was started from, and no window opens.

---

## Keys (defaults)

| Action | Keys |
| --- | --- |
| Go to a folder / find an action | `Ctrl+P` / `Ctrl+Shift+P` |
| Back / forward / up | `Alt+Left` / `Alt+Right` / `Alt+Up`, `Backspace` |
| Type a path | `Ctrl+L`, `Alt+D` |
| Search this folder | type, or `Ctrl+F`, `F3` |
| New window / close window | `Ctrl+N` / `Ctrl+W` |
| New folder | `Ctrl+Shift+N` |
| Rename / batch rename | `F2` / `Ctrl+Shift+R` |
| Edit properties | `Alt+Enter` |
| Cut / copy / paste / copy path | `Ctrl+X` / `Ctrl+C` / `Ctrl+V` / `Ctrl+Shift+C` |
| Delete / delete for good | `Delete` / `Shift+Delete` |
| Undo / redo | `Ctrl+Z` / `Ctrl+Y`, `Ctrl+Shift+Z` |
| Mark or unmark / next marked / previous marked | `Space` / `Alt+Space` / `Alt+Shift+Space` |
| Views: details / list / icons | `Ctrl+Shift+1` / `2` / `3` |
| Bigger / smaller thumbnails | `Ctrl+=` / `Ctrl+-` |
| Show or hide hidden items | `Ctrl+H` |
| Refresh | `F5` |
| Settings | `Ctrl+,` |

All of them can be changed under **Settings → Keys**.

On macOS the defaults are the Mac's own where it has one, with Command for Ctrl: `Cmd+[` / `Cmd+]` back and forward, `Cmd+R` refresh, `Shift+Cmd+G` type a path, `Cmd+I` edit properties, `Cmd+Backspace` delete, `Option+Cmd+Backspace` delete for good, `Cmd+1` / `2` / `3` the views, `Shift+Cmd+.` hidden items. The key above stays as each action's second key.

---

## Getting started

1. Download `filo.exe` from [Releases](../../releases).
2. Run it. There's nothing to install.

**Requirements:** Windows 10 or 11, 64-bit. Built from source: Linux (x86_64 or arm64; checked on GNOME, Wayland), macOS 12 or later (Apple Silicon or Intel).

---

## On Linux and macOS

The same Filo, from the same code: the windows, the tree, type-to-filter and search, sorting and views, sessions, the settings window, keys, the palette, batch rename, your own commands, zip, the copy queue with pause and resume, undo and redo.

It is not a Windows program carried over. On each system Filo does things the way that system does them best:

- **One file to run.** An AppImage on Linux, one universal `Filo.app` on macOS (Apple Silicon and Intel). Nothing to install, and nothing else to bring.
- **Copies that take no time.** On a volume that can clone (APFS on a Mac; Btrfs and XFS on Linux) a copy on the same volume is done at once and takes no space until one of the two changes.
- **Delete is the Trash, and undo brings it back.** The desktop's own Trash, so what Filo deletes is where your other programs look for it.
- **It looks and feels at home.** Light or dark and the accent colour follow the desktop. On a Mac the keys are the Mac's (`Cmd+[`, `Cmd+I`, `Cmd+Backspace`) and are shown with the Mac's signs.
- **Your programs, your pictures.** "Open with" lists the applications the desktop knows for a file, and thumbnails are the ones the desktop already made (Quick Look on a Mac).
- **"Permission denied" is not the end.** "Try as administrator" asks through the system's own prompt.
- **Phones without extra software.** Filo speaks to a phone or a camera straight over USB. On a Mac, which has no way of its own to open an Android phone, nothing else is needed. (Newly written, and not yet tried on a real phone: see below.)

Each system does the system's part its own way:

| | Windows | Linux | macOS |
| --- | --- | --- | --- |
| Deleted items | Recycle Bin | the desktop's Trash (freedesktop.org), per volume | the system's Trash |
| Live folders | change notifications, the NTFS journal | inotify | FSEvents |
| Copies | `CopyFile2`, Windows' own engine behind Filo's | reflink where the volume can, `copy_file_range` | `clonefile` on APFS, `copyfile` |
| Properties | dates, attributes, compression, encryption, cloud pins | dates, permission bits, owner, group | the same as Linux |
| "Permission denied" | Windows' own prompt | "Try as administrator" (polkit) | "Try as administrator" (the system's prompt) |
| Icons and thumbnails | the shell's | the icon theme, the desktop's thumbnail cache | the workspace's, Quick Look |
| "Open with" | the shell's menu | Filo's own list, from the desktop's applications | Filo's own list, from Launch Services |
| Tree's first section | This PC: the drives | Computer: Home, File System, the mounts | Locations: Home, Applications, iCloud Drive, the volumes |
| Phones and cameras | through Windows' own driver, shared with Explorer | straight over USB: the phone is Filo's alone meanwhile (the desktop's phone folder is ejected for it, after asking) | straight over USB (macOS has no MTP of its own) |
| Mouse wheel "follow the system" | the mouse settings' lines | KDE's lines; 3 elsewhere | the system's scrolling speed |

**Settings → Permissions** lists what Filo needs the system to allow (on macOS: Full Disk Access, your folders, removable and network volumes, cloud folders; on Windows: Controlled folder access; on Linux: a phone's USB device), how each stands, and asks for one or for all. After an update Filo asks for all of them once, and not again until the next.

Not there (yet, or by nature):

- **Phones and cameras on Linux and macOS** are written and run against a simulated phone only; no real one has been plugged in yet. There a phone's items are copied, cut, pasted and dragged between Filo's windows, not out to other programs, and a device another program holds is shown with who holds it. Filo asks before it ejects a phone from the desktop's own phone folder, and with the Devices section switched off it leaves phones to the desktop.
- **The system's own context menu and Properties window**, This PC and Network as places, and the choice of Windows' copy engine and dialogs: those are the Windows shell's. Filo's own menu is the menu.
- **On macOS:** applications and other bundles show as one item and open as one; the Trash lists what Filo put there (everything, once Filo has Full Disk Access); Finder tags, Finder extensions and Spotlight are not used.
- **On Linux:** a volume where no trash can be made refuses Delete and says so (Shift+Delete deletes for good); hidden means a dot-name.

These two are young next to the Windows one: built and tried by scripts on one machine each, with less of the by-hand use the Windows build has had. Keep backups, as always.

---

## Built with

Filo is written in C++ on top of each system's own API (Win32 and NT, Linux's system calls, Cocoa and Darwin), with its UI built on [DIL](https://github.com/riozebratubo/dil), my own UI framework (MIT). Zip support uses [miniz](https://github.com/richgel999/miniz) (MIT). AppImage icons are read with [Zstandard](https://github.com/facebook/zstd)'s decoder (BSD). The full list of third-party code and licences is on the **About** page in Settings.

### Open source

Filo is **free and open source**, under the [MIT License](LICENSE): you may use it anywhere, at home or at work, and copy, modify and share it, as long as the copyright and licence notice stay with it.

There are no ads, no trial period, no sign-up and no telemetry. Filo never connects to the internet on its own, even for update checks; it only touches the network folders you open. Don't take my word for it: read the source, or watch it with your firewall or any network monitor.

To build it yourself, see [Building Filo](#building-filo).

**No warranty. This is important.** Filo is provided "as is", without warranty of any kind. It copies, moves and deletes files, so keep backups of anything that matters. The author is not liable for lost data or any other damage that comes from using it.

Third-party code built into Filo keeps its own licence. The full list is on **Settings → About**.

Copyright © 2026 riozebratubo.

## Building Filo

Filo is built with [DIL](https://github.com/riozebratubo/dil), and it is DIL's build script that builds it, on each system. So you set up DIL first, then point it at this folder.

### On Windows

**1. Get DIL and Filo, side by side.**

```powershell
git clone https://github.com/riozebratubo/dil
git clone https://github.com/riozebratubo/filo
```

**2. Set up the machine (once).** DIL has a script that installs what its Windows builds need: Visual Studio with the C++ workload, its Clang tools, CMake and a Windows 11 SDK. Run it from a normal PowerShell, then open a new terminal.

```powershell
cd dil
.\install-deps-windows.ps1 -NoAndroid     # add -DryRun to see what it would do first
```

`-NoAndroid` skips the JDK and the Android SDK, which Filo does not need. If you already have Visual Studio with the **Desktop development with C++** workload and the **C++ Clang tools for Windows** component, you can skip this step. To do it by hand, see DIL's [BUILD.md](https://github.com/riozebratubo/dil/blob/main/BUILD.md).

**3. Build Filo, from the DIL folder.**

```powershell
.\build.ps1 ..\filo -Platform windows -LocalDil
```

The result is `out\filo-win64\filo.exe` inside the DIL folder. Add `-Run` to start it once it is built, or `-Compiler msvc` to build with `cl.exe` instead of clang-cl.

`-LocalDil` builds against the DIL you just cloned. Filo's folder need not be beside DIL's: give `build.ps1` its path, wherever it is. To open Filo in an IDE or run `cmake` by hand instead, put a `dil-root.txt` in this folder whose first line is the path to your DIL checkout (it is in `.gitignore`); DIL's BUILD.md, "Which DIL builds an app", has the details.

### On Linux and macOS

The same three steps, with DIL's shell scripts:

```sh
git clone https://github.com/riozebratubo/dil
git clone https://github.com/riozebratubo/filo
cd dil
./install-deps-linux.sh --no-android      # Linux, once (--dry-run shows what it would do)
./install-deps-macos.sh                   # macOS, once (Xcode's command-line tools)
./build.sh ../filo --platform linux --local-dil
./build.sh ../filo --platform macos --local-dil
```

Linux gives an AppImage under `out/` (`--no-appimage` stops at the plain program in `out/filo-linux-<arch>/`). macOS gives `out/filo-macos/Filo.app` and its zip: universal, ad hoc signed. Add `--run` to start what was built.

On a Mac, Filo's own `./build.sh` (from Filo's folder, with DIL beside it or `DIL_ROOT` set) does the same build and then signs the app with a self-signed certificate named "Filo Local Signing", made at the first build in a keychain of its own (`sign.sh`). macOS keeps what you allowed Filo (Full Disk Access, your folders) by the app's signature, and an ad hoc signature is another one at every build: signed this way, what you allowed once holds for the builds after. It is for local builds only: the certificate never leaves your Mac.

### Tests and releases

`tests\` holds Filo's automated tests, a CMake project of its own built with DIL's test framework (DIL's `docs/TESTING.md`): names compared, folded and matched; a command's parameters and Filo's own command line; batch rename's names; a zip entry's name made safe; the undo journal's lists; the toolbar's order; and how work off the main thread is started. From the Filo folder, on Windows (`tools\run-tests.ps1` does the three with Visual Studio's own CMake):

```powershell
cmake -S tests -B build\tests -A x64
cmake --build build\tests --config Release
ctest --test-dir build\tests -C Release -L dil --output-on-failure
```

See `tests\README.md` for what is covered and what to add next. The harnesses in `tools\` check whole engines (copying, zip, phones) against real files.

`github_release.bat` makes a Windows release: it asks for the version, builds `filo.exe`, tags the current commit and drafts the GitHub release with the exe and the list of commits since the previous one. It needs the [GitHub CLI](https://cli.github.com), logged in. On a Mac, `./build.sh --dmg` (or `./package.sh` after a build) makes the disk image, `Filo-<version>.dmg`.

## Donations are welcome

If you like Filo and want to support its development, you can buy me a coffee. Any amount is fine and appreciated, and your support means a lot to me. Thank you!

[PayPal donation](https://www.paypal.com/donate/?business=NUHKNZCBCPCLQ&no_recurring=0&currency_code=USD)

![PayPal QR code](donations/paypal_qrcode.png)

## Check out my other projects

- [Winzee](https://github.com/riozebratubo/winzee): a lightweight taskbar replacement for Windows 11
- [Maczee](https://github.com/riozebratubo/maczee): a lightweight taskbar for macOS
- [Tilecopy](https://github.com/riozebratubo/tilecopy): a local delta file copy tool for Windows that supports folders and raw drives
