# Filo's tests: a desktop CMake project of its own, never part of the app
# (DIL's docs/TESTING.md). Each dil_add_test() is one executable, a complete
# runner; ctest runs them all under the label "dil".
#
# From Filo's folder (the DIL checkout found as the app's is: -DDIL_ROOT,
# DIL_ROOT, dil-root.txt), with a CMake on the path or Visual Studio's own:
#
#   cmake -S tests -B build/tests -A x64
#   cmake --build build/tests --config Release
#   ctest --test-dir build/tests -C Release -L dil --output-on-failure
#
# What is tested so far is Filo's logic that needs no window and none of
# DIL's runtime around it: names compared, folded and matched; a command's
# line and Filo's own; batch rename's names; a zip entry's name made safe; the
# undo journal's lists; the top bar's order; and how work off the frame thread
# is started. tests/README.md has the table, and what to add next.
# Windows only for now: the sources under test are listed with src/win/.
cmake_minimum_required(VERSION 3.22)

# Only the checkout: a test suite includes DIL's dil/CMakeLists.txt itself
# and always builds against that working tree (find-dil.cmake).
set(FIND_DIL_NO_USE ON)
include(${CMAKE_CURRENT_SOURCE_DIR}/../find-dil.cmake)
project(filo_tests LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# dilc and dil_add_test(), as any app has them.
include("${DIL_ROOT}/dil/CMakeLists.txt")

get_filename_component(FILO "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# Names: their order, their folding, what a disk refuses, and the search's
# matching (src/listing.cpp), with what is under it and no more.
dil_add_test(listing_test
    SOURCES  listing_test.cpp stubs.cpp
             "${FILO}/src/listing.cpp" "${FILO}/src/win/listing_win.cpp" "${FILO}/src/win/os_win.cpp"
             "${FILO}/src/win/sizes_win.cpp" "${FILO}/src/win/disks.cpp"
    INCLUDES "${FILO}"
    DEFINES  NOMINMAX WIN32_LEAN_AND_MEAN
    LIBS     shell32 ole32 mpr advapi32 user32 psapi)

# The search's every result over a made corpus, held to what it was.
dil_add_test(search_golden_test
    SOURCES  search_golden_test.cpp stubs.cpp
             "${FILO}/src/listing.cpp" "${FILO}/src/win/listing_win.cpp" "${FILO}/src/win/os_win.cpp"
             "${FILO}/src/win/sizes_win.cpp" "${FILO}/src/win/disks.cpp"
    INCLUDES "${FILO}"
    DEFINES  NOMINMAX WIN32_LEAN_AND_MEAN
    LIBS     shell32 ole32 mpr advapi32 user32 psapi)

# What every test of names links: the folding tables and the system's half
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

# The top bar's order: the default, a saved order brought up to the pieces
# there are, the edits of one (src/barkeys.cpp).
dil_add_test(barkeys_test
    SOURCES  barkeys_test.cpp "${FILO}/src/barkeys.cpp"
    INCLUDES "${FILO}")

# Work off the frame thread: started, counted, the kept kind waited for at the
# end, none started after it (src/work.cpp).
dil_add_test(work_test
    SOURCES  work_test.cpp "${FILO}/src/work.cpp"
    INCLUDES "${FILO}")
