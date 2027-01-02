"""Review round 6, part e: the README and tests/README.md said as the code is."""
from subst import sub

sub('README.md', [
    ("""- Settings, keys and commands are readable JSON in `%APPDATA%\\Filo` (`~/.config/filo` on Linux, `~/Library/Application Support/Filo` on macOS). Edit them by hand while Filo runs, and it picks the changes up.
""",
     """- Settings, keys and commands are readable JSON in a folder under `%APPDATA%\\Filo` named after the folder `filo.exe` runs from (`%APPDATA%\\Filo\\D-apps-Filo` for `D:\\apps\\Filo\\filo.exe`; `~/.config/filo` on Linux, `~/Library/Application Support/Filo` on macOS). Edit them by hand while Filo runs, and it picks the changes up. **Settings → About** says where they are.
- On Windows each copy of `filo.exe` so keeps its own settings: a test copy never writes the installed one's. Moved to another folder, Filo starts with the default settings; copy the files of the old folder under `%APPDATA%\\Filo` into the new one to keep them.
"""),
    ("""- **Every action can be rebound,** with a main and an alternative key for each. Clashes are shown, and you can reset one key or all of them.
""",
     """- **Every action can be rebound,** with a main and an alternative key for each: those with no key of their own too (Extract here, Open in a new window, Hashes, Restore, Empty the bin...). Clashes are shown, and you can reset one key or all of them. `Ctrl+Shift+P` finds any of them by name.
"""),
    ("""`--instance=<name>` starts a Filo of its own beside the one that runs, with windows of its own: a Filo started with the same name hands its folders to that one.
""",
     """`--instance=<name>` starts a Filo of its own beside the one that runs, with windows of its own: a Filo started with the same name hands its folders to that one.

`--` ends the options: what follows is a path, whatever it begins with (`filo.exe -- --old`). A mistyped option (`--allmin`) is said in the window's status bar, with the one that was meant. `--help` lists all this and `--version` says the version, where Filo was started from, and no window opens.
"""),
    ("""`tests\\` holds Filo's automated tests, a CMake project of its own built with DIL's test framework (DIL's `docs/TESTING.md`): names compared, folded and matched, and how work off the main thread is started. From the Filo folder, on Windows:
""",
     """`tests\\` holds Filo's automated tests, a CMake project of its own built with DIL's test framework (DIL's `docs/TESTING.md`): names compared, folded and matched; a command's parameters and Filo's own command line; batch rename's names; a zip entry's name made safe; the undo journal's lists; the toolbar's order; and how work off the main thread is started. From the Filo folder, on Windows (`tools\\run-tests.ps1` does the three with Visual Studio's own CMake):
"""),
])

sub('tests/README.md', [
    ("""| `cmdline_test` | a command's parameters: a path quoted where it has to be, the placeholders written out, and the line parted into arguments again -- every name comes back as it was, a double quote or a last backslash in it too | `src/cmdline.cpp` |
""",
     """| `cmdline_test` | a command's parameters: a path quoted where it has to be, the placeholders written out, and the line parted into arguments again -- every name comes back as it was, a double quote or a last backslash in it too. Filo's own command line: its options told, a slip of one said with what was meant, another program's passed over | `src/cmdline.cpp` |
"""),
    ("""| `work_test` |""",
     """| `barkeys_test` | the top bar's order: the default, a saved order brought up to the pieces there are now (one deleted stays deleted, a new one goes after its neighbour, the path and the search always come back), the edits of an order | `src/barkeys.cpp` |
| `work_test` |"""),
    ("""Each test is an executable and a complete runner:""",
     """`pwsh tools\\run-tests.ps1` does the three, finding Visual Studio's CMake itself.

Each test is an executable and a complete runner:"""),
    ("""- **The orders of the bar and the menus** (`src/barorder.cpp`,
  `src/menuorder.cpp`): a saved order brought up to the items there are.
""",
     """- **The order of the menus** (`src/menuorder.cpp`): a saved order brought up
  to the entries there are -- as `barkeys_test` does for the bar, once the
  plain part of it is moved out of what asks the settings, the keys and the
  commands (as `src/barkeys.cpp` was out of `src/barorder.cpp`).
- **On Linux and macOS**: these tests list `src/win/` sources and run on
  Windows only. The other systems' halves of the same logic (a name's units
  from UTF-8 and the places matched in it, `os::name_key` by volume, a
  command's line parted) have none yet; the sources to list instead are
  `src/posix/os_posix.cpp` and `src/posix/listing_posix.cpp` and what they ask for.
"""),
])
