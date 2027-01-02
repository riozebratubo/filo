"""Review round 3 (2027-01-01), part f: the new sources in the app's list, the
new tests in the tests' list and their README."""
from subst import sub

sub('CMakeLists.txt', [
    ('    src/commands.cpp\n', '    src/commands.cpp\n    src/cmdline.cpp\n'),
    ('    src/zip.cpp\n', '    src/zip.cpp\n    src/zipnames.cpp\n'),
    ('    src/batch.cpp\n', '    src/batch.cpp\n    src/batchname.cpp\n'),
])

sub('tests/CMakeLists.txt', [
    ('''# Work off the frame thread: started, counted''', '''# What every test of names links: the folding tables and the system's half
# under them (src/listing.cpp and what it asks for).
set(FILO_NAMES
    stubs.cpp
    "${FILO}/src/listing.cpp" "${FILO}/src/win/listing_win.cpp" "${FILO}/src/win/os_win.cpp"
    "${FILO}/src/win/sizes_win.cpp" "${FILO}/src/win/disks.cpp")
set(FILO_NAMES_LIBS shell32 ole32 mpr advapi32 user32 psapi)

# A command's parameters written out and quoted, and parted into arguments
# again: what goes in comes back as it was (src/cmdline.cpp).
dil_add_test(cmdline_test
    SOURCES  cmdline_test.cpp "${FILO}/src/cmdline.cpp" ${FILO_NAMES}
    INCLUDES "${FILO}"
    DEFINES  NOMINMAX WIN32_LEAN_AND_MEAN
    LIBS     ${FILO_NAMES_LIBS})

# Batch rename's tokens, counter, cases and refused names (src/batchname.cpp).
dil_add_test(batchname_test
    SOURCES  batchname_test.cpp "${FILO}/src/batchname.cpp" ${FILO_NAMES}
    INCLUDES "${FILO}"
    DEFINES  NOMINMAX WIN32_LEAN_AND_MEAN
    LIBS     ${FILO_NAMES_LIBS})

# A zip entry's name made safe to extract (src/zipnames.cpp).
dil_add_test(zipnames_test
    SOURCES  zipnames_test.cpp "${FILO}/src/zipnames.cpp" ${FILO_NAMES}
    INCLUDES "${FILO}"
    DEFINES  NOMINMAX WIN32_LEAN_AND_MEAN
    LIBS     ${FILO_NAMES_LIBS})

# The undo journal's dealing of steps (src/journal_steps.h).
dil_add_test(journal_steps_test
    SOURCES  journal_steps_test.cpp ${FILO_NAMES}
    INCLUDES "${FILO}"
    DEFINES  NOMINMAX WIN32_LEAN_AND_MEAN
    LIBS     ${FILO_NAMES_LIBS})

# Work off the frame thread: started, counted'''),
])

sub('tests/README.md', [
    ('''| `work_test` | work off the frame thread''', '''| `cmdline_test` | a command's parameters: a path quoted where it has to be, the placeholders written out, and the line parted into arguments again -- every name comes back as it was, a double quote or a last backslash in it too | `src/cmdline.cpp` |
| `batchname_test` | batch rename's naming: the tokens, the counter, find and replace as written, the cases, the names refused | `src/batchname.cpp` |
| `zipnames_test` | a zip entry's name made safe: nothing leaves the folder extracted into, nothing Windows cannot keep | `src/zipnames.cpp` |
| `journal_steps_test` | the undo journal's lists: an undo that worked in part dealt out, what a redo still owes, the oldest steps let go | `src/journal_steps.h` |
| `work_test` | work off the frame thread'''),
    ('''- **Batch rename's naming** (`src/batch.cpp`): the tokens, the counter, find
  and replace, the cases. It is written against the window's rows; the part
  that turns one name and a pattern into another is the piece to move out.
- **The journal** (`src/journal.cpp`): what undo and redo make of a list of
  steps.
''', '''- **The journal's lists themselves** (`src/journal.cpp`): the undo and redo
  lists across a whole undo, with the jobs and the windows stood in for (what
  `journal_steps_test` covers is the dealing, moved out of it).
- **Batch rename's preview** (`src/batch.cpp`): which rows clash -- two alike,
  one already there, a short name's owner -- over a made folder.
'''),
])
