# Filo's tests

A CMake project of its own, built with DIL's test framework (`dil/test`; the
guide is DIL's `docs/TESTING.md`). Nothing here is part of the app. Windows
only for now: the sources under test are listed with `src/win/`.

## Running them

From Filo's folder (the DIL checkout is found as the app's is: `-DDIL_ROOT`,
`DIL_ROOT`, or `dil-root.txt`), with a CMake on the path or Visual Studio's
own (`Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin` under its
install folder):

```powershell
cmake -S tests -B build\tests -A x64
cmake --build build\tests --config Release
ctest --test-dir build\tests -C Release -L dil --output-on-failure
```

Each test is an executable and a complete runner: `build\tests\Release\listing_test.exe Match/*`
runs one suite, `-functions` lists the tests.

## What is covered

| test | what it checks | code under test |
| --- | --- | --- |
| `listing_test` | names: numbers ordered as numbers, folding for comparing and for searching, what a disk refuses as a name, a typed needle matched (as written, letters in order, `*` and `?`) and scored | `src/listing.cpp` |
| `search_golden_test` | every result of the search (scores, kinds, places, the letters matched) over a made corpus of 160,000 names and needles, as one number: a change of any of them moves it (the matching is DIL's `dil/search`, shared with other apps) | `src/listing.cpp`, DIL's `dil/search/dil_search.h` |
| `cmdline_test` | a command's parameters: a path quoted where it has to be, the placeholders written out, and the line parted into arguments again -- every name comes back as it was, a double quote or a last backslash in it too | `src/cmdline.cpp` |
| `batchname_test` | batch rename's naming: the tokens, the counter, find and replace as written, the cases, the names refused | `src/batchname.cpp` |
| `zipnames_test` | a zip entry's name made safe: nothing leaves the folder extracted into, nothing Windows cannot keep | `src/zipnames.cpp` |
| `journal_steps_test` | the undo journal's lists: an undo that worked in part dealt out, what a redo still owes, the oldest steps let go | `src/journal_steps.h` |
| `work_test` | work off the frame thread: started and counted, the kept kind waited for at the end, none started after it | `src/work.cpp` |

These sit beside the harnesses in `tools/` (the copy engine, zip, the phone
engine, the driven passes), which check whole engines against real files;
the tests here are for plain functions.

## Adding a test

1. Put the logic where a test can reach it: a file that needs no window and
   reads no global of the app's. `src/listing.cpp` needs `listing_init()`
   first (the tables names are folded by): see `listing_test.cpp`.
2. Add `<name>_test.cpp` here with `DIL_TEST(Suite, name) { ... }` and the
   checks (`COMPARE`, `VERIFY`), and a `dil_add_test(...)` in `CMakeLists.txt`.
   What the file asks of the rest of the app goes in `stubs.cpp`.

## What to cover next

In the order that would catch the most:

- **The journal's lists themselves** (`src/journal.cpp`): the undo and redo
  lists across a whole undo, with the jobs and the windows stood in for (what
  `journal_steps_test` covers is the dealing, moved out of it).
- **Batch rename's preview** (`src/batch.cpp`): which rows clash -- two alike,
  one already there, a short name's owner -- over a made folder.
- **Keys** (`src/keys.cpp`): a key's text parsed and written, clashes told.
- **The orders of the bar and the menus** (`src/barorder.cpp`,
  `src/menuorder.cpp`): a saved order brought up to the items there are.
