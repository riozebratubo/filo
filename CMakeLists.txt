#
# Filo -- a file explorer, built to be the fastest and leanest it can be:
# folders are read straight through the system's directory call on a worker
# (the NT directory API on Windows), the list is a lazy model over compact
# records, and every window is one more Window of the same process. Windows,
# Linux and macOS: one backend a system behind the shared half (below).
#
# From a DIL checkout beside this folder (the exe goes to its out\filo-win64\filo.exe):
#
#     .\build.ps1 ..\filo -Platform windows -LocalDil
#     ./build.sh ../filo --platform linux --local-dil
#     ./build.sh ../filo --platform macos --local-dil     (out/filo-macos/Filo.app)
#
cmake_minimum_required(VERSION 3.22)
# Which DIL: find-dil.cmake (a copy of DIL's) finds the checkout -- -DDIL_ROOT, DIL_ROOT,
# a dil-root.txt at or above the app, else a DIL checkout above it or a dil/ beside it -- and
# includes its dil-use.cmake, which reads Manifest.json's "dil". Before project(): it picks the
# toolchain file too. It sets DIL_DIR, included below.
include(${CMAKE_CURRENT_SOURCE_DIR}/find-dil.cmake)
project(filo LANGUAGES CXX C)

include(${DIL_DIR}/CMakeLists.txt)

if(ANDROID OR IOS OR NOT (WIN32 OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    message(FATAL_ERROR "Filo builds for Windows (build.ps1 ..\\filo -Platform windows), Linux (build.sh ../filo --platform linux) and macOS (build.sh ../filo --platform macos)")
endif()

# The shared half, and behind its headers one backend a system: src/win/ (Windows),
# src/posix/ (what Linux and macOS share), src/linux/, src/mac/. (One list, in the order
# Windows has always linked it; the other systems take src/win/ out of it.)
set(FILO_SOURCES
    main.cpp
    src/about.cpp
    src/listing.cpp
    src/marks.cpp
    src/bridge.cpp
    src/bridge_open.cpp
    src/bridge_marks.cpp
    src/bridge_zip.cpp
    src/bridge_columns.cpp
    src/bridge_items.cpp
    src/barorder.cpp
    src/barkeys.cpp
    src/menuorder.cpp
    src/commands.cpp
    src/cmdline.cpp
    src/config.cpp
    src/win/icons.cpp
    src/appicons.cpp
    src/session.cpp
    src/work.cpp
    src/ownfile.cpp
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
    src/zipnames.cpp
    src/keys.cpp
    src/palette.cpp
    src/batch.cpp
    src/batchname.cpp
    src/props.cpp
    src/perms.cpp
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
    src/win/places_win.cpp
    src/win/perms_win.cpp
    src/win/jumplist.cpp
    third_party/miniz/miniz.c
    third_party/zstd/zstddeclib.c
)
if(WIN32)
    set(FILO_SYSTEM_OPTIONS
        # The bar's Segoe Fluent Icons (no hinting) smoothed both ways under
        # DirectWrite, not in GDI-classic's rows (font::set_smoothing). GASP: every
        # face at the sizes its 'gasp' table asks for that.
        GLYPH_SMOOTHING UNHINTED
        # The C library from Windows' ucrtbase.dll (Windows 10+), not a copy in
        # filo.exe: about 180 KB less.
        HYBRID_CRT)
else()
    list(FILTER FILO_SOURCES EXCLUDE REGEX "^src/win/")
    list(APPEND FILO_SOURCES
        src/posix/os_posix.cpp
        src/posix/listing_posix.cpp
        src/posix/disks_posix.cpp
        src/posix/absent.cpp
        src/posix/ask_posix.cpp
        src/posix/commands_posix.cpp
        src/posix/fastops_posix.cpp
        src/posix/fileops_posix.cpp
        src/posix/jobs_posix.cpp
        src/posix/ops_posix.cpp
        src/posix/dnd_posix.cpp
        src/posix/drive_posix.cpp
        src/posix/mtp_usb.cpp
        src/posix/devclip_posix.cpp
        src/posix/windows_posix.cpp
    )
    if(APPLE)
        list(APPEND FILO_SOURCES
            src/mac/os_mac.mm
            src/mac/bridge_mac.mm
            src/mac/bin_mac.mm
            src/mac/apps_mac.mm
            src/mac/places_mac.cpp
            src/mac/disks_mac.cpp
            src/mac/keys_mac.cpp
            src/mac/icons_mac.mm
            src/mac/watch_mac.cpp
            src/mac/usb_mac.cpp
            src/mac/perms_mac.mm
        )
    else()
        list(APPEND FILO_SOURCES
            src/linux/bridge_linux.cpp
            src/linux/bin_linux.cpp
            src/linux/thumbs_linux.cpp
            src/linux/apps_linux.cpp
            src/linux/places_linux.cpp
            src/linux/mime_linux.cpp
            src/linux/icons_linux.cpp
            src/linux/watch_linux.cpp
            src/linux/usb_linux.cpp
            src/linux/perms_linux.cpp
        )
    endif()
    # The bars' and menus' pictures: Segoe Fluent Icons is Windows' own font.
    # Elsewhere res/fonts/FiloIcons.ttf (Fluent UI System Icons, MIT: the
    # licence beside it) has the same pictures at the same code points, and is
    # packed under the name the .dil files ask for.
    set(FILO_SYSTEM_OPTIONS
        FONTS ${CMAKE_CURRENT_SOURCE_DIR}/res/fonts/FiloIcons.ttf=SegoeIcons)
endif()

dil_app(
    SOURCES
        ${FILO_SOURCES}
    # Batch rename's find/replace: a regular expression typed while running.
    REGEX
    # An APK's launcher icon is often a WebP (src/appicons.cpp).
    IMAGE_WEBP
    # The jobs' progress on the taskbar buttons (src/jobs.cpp show_bars()).
    TASKBAR_PROGRESS
    ${FILO_SYSTEM_OPTIONS}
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

# Filo's version, from Manifest.json: what asks for the permissions once a
# version, and the About page (whose dil_windows_app.h only Windows has).
set_source_files_properties(src/perms.cpp src/about.cpp PROPERTIES
    COMPILE_DEFINITIONS "FILO_VERSION=\"${DIL_APP_VERSION}\"")

# miniz (third_party/miniz, vendored 3.0.2): Filo's zips go through files of
# its own (os::File, src/os.h), so none of miniz's stdio is linked; its
# zlib-style names are left out so nothing else's zlib can clash with them.
target_compile_definitions(main PRIVATE MINIZ_NO_STDIO MINIZ_NO_ZLIB_COMPATIBLE_NAMES)

# zstd's decoder (third_party/zstd, for an AppImage's icon: src/appicons.cpp)
# unpacks a few small blocks a file, so it is built for its size, not its
# speed: one Huffman decoder and one sequence decoder in place of two each
# picked by the data, nothing forced inline, no words for its errors.
set_source_files_properties(third_party/zstd/zstddeclib.c PROPERTIES
    COMPILE_DEFINITIONS "HUF_FORCE_DECOMPRESS_X1;ZSTD_FORCE_DECOMPRESS_SEQUENCES_SHORT;ZSTD_NO_INLINE;ZSTD_STRIP_ERROR_STRINGS")

if(APPLE)
    # FSEvents (src/mac/watch_mac.cpp); the disks under the volumes
    # (src/mac/disks_mac.cpp); thumbnails as Quick Look makes them, and the
    # kinds of files by their uniform types (src/mac/icons_mac.mm, apps_mac.mm);
    # a phone's USB interface (src/mac/usb_mac.cpp: IOKit).
    target_link_libraries(main PRIVATE
        "-framework CoreServices" "-framework DiskArbitration" "-framework IOKit"
        "-framework QuickLookThumbnailing" "-framework UniformTypeIdentifiers")
endif()
if(WIN32)
    # ShellExecuteW (open a file), SHGetFileInfoW (type names), known folders;
    # mpr: WNetGetConnectionW (the server behind a mapped drive, for the queue);
    # netapi32: NetShareEnum (a typed \\server lists its shares).
    target_link_libraries(main PRIVATE shell32 ole32 comctl32 gdi32 comdlg32 mpr propsys netapi32)
    # Phones and cameras (src/mtp.*): Windows Portable Devices' keys and classes;
    # WIC decodes the thumbnails the devices keep.
    target_link_libraries(main PRIVATE PortableDeviceGuids windowscodecs)
endif()
