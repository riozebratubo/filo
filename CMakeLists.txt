#
# Filo -- a file explorer for Windows, built to be the fastest and leanest it
# can be: folders are read straight through the NT directory API on a worker,
# the list is a lazy model over compact records, and every window is one more
# Window of the same process. Windows only.
#
# From a DIL checkout beside this folder (the exe goes to its out\filo-win64\filo.exe):
#
#     .\build.ps1 ..\filo -Platform windows -LocalDil
#
cmake_minimum_required(VERSION 3.22)
# Which DIL: find-dil.cmake (a copy of DIL's) finds the checkout -- -DDIL_ROOT, DIL_ROOT,
# a dil-root.txt at or above the app, else a DIL checkout above it or a dil/ beside it -- and
# includes its dil-use.cmake, which reads Manifest.json's "dil". Before project(): it picks the
# toolchain file too. It sets DIL_DIR, included below.
include(${CMAKE_CURRENT_SOURCE_DIR}/find-dil.cmake)
project(filo LANGUAGES CXX C)

include(${DIL_DIR}/CMakeLists.txt)

if(NOT WIN32 OR ANDROID)
    message(FATAL_ERROR "Filo is a Windows app: build.ps1 ..\\filo -Platform windows")
endif()

dil_app(
    SOURCES
        main.cpp
        src/about.cpp
        src/listing.cpp
        src/marks.cpp
        src/bridge.cpp
        src/barorder.cpp
        src/menuorder.cpp
        src/commands.cpp
        src/config.cpp
        src/win/icons.cpp
        src/session.cpp
        src/sessions.cpp
        src/win/shellfolder.cpp
        src/win/bin.cpp
        src/win/shellmenu.cpp
        src/win/ops.cpp
        src/tree.cpp
        src/walk.cpp
        src/win/watch.cpp
        src/win/dnd.cpp
        src/sizes.cpp
        src/win/disks.cpp
        src/jobs.cpp
        src/fastops.cpp
        src/journal.cpp
        src/zip.cpp
        src/keys.cpp
        src/palette.cpp
        src/batch.cpp
        src/props.cpp
        src/hashes.cpp
        src/mtp.cpp
        src/win/devclip.cpp
        src/win/commands_win.cpp
        src/win/listing_win.cpp
        src/win/fastops_win.cpp
        src/win/os_win.cpp
        src/win/sizes_win.cpp
        src/win/jobs_shell.cpp
        src/win/bridge_win.cpp
        src/win/mtp_wpd.cpp
        third_party/miniz/miniz.c
    # Batch rename's find/replace: a regular expression typed while running.
    REGEX
    # The jobs' progress on the taskbar buttons (src/jobs.cpp show_bars()).
    TASKBAR_PROGRESS
    # The bar's Segoe Fluent Icons (no hinting) smoothed both ways under
    # DirectWrite, not in GDI-classic's rows (font::set_smoothing). GASP: every
    # face at the sizes its 'gasp' table asks for that.
    GLYPH_SMOOTHING UNHINTED
    # The C library from Windows' ucrtbase.dll (Windows 10+), not a copy in
    # filo.exe: about 180 KB less.
    HYBRID_CRT
    STYLE     fluent
    DIL       ${CMAKE_CURRENT_SOURCE_DIR}/ui/main.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/browser.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/settings.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/progress.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/tools.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/sessions.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/globals.dil
    NAMESPACE ui
    INCLUDES  ${CMAKE_CURRENT_SOURCE_DIR})

# miniz (third_party/miniz, vendored 3.0.2): Filo's zips go through Win32
# handles of its own, so none of miniz's stdio is linked; its zlib-style names
# are left out so nothing else's zlib can clash with them.
target_compile_definitions(main PRIVATE MINIZ_NO_STDIO MINIZ_NO_ZLIB_COMPATIBLE_NAMES)

# ShellExecuteW (open a file), SHGetFileInfoW (type names), known folders;
# mpr: WNetGetConnectionW (the server behind a mapped drive, for the queue);
# netapi32: NetShareEnum (a typed \\server lists its shares).
target_link_libraries(main PRIVATE shell32 ole32 comctl32 gdi32 comdlg32 mpr propsys netapi32)
# Phones and cameras (src/mtp.*): Windows Portable Devices' keys and classes;
# WIC decodes the thumbnails the devices keep.
target_link_libraries(main PRIVATE PortableDeviceGuids windowscodecs)
