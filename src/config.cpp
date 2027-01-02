// Filo's settings -- see config.h.

#include "src/config.h"

#include "src/commands.h"
#include "src/keys.h"
#include "src/listing.h"

// The app's name, from Manifest.json (dil_app() writes it into this header).
#if defined(__has_include)
#if __has_include("dil_windows_app.h")
#include "dil_windows_app.h"
#endif
#endif
#ifndef DIL_WIN_APP_NAME
#define DIL_WIN_APP_NAME "Filo"
#endif

#include "dil/json/dil_json.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fx {
namespace cfg {

namespace {

enum Kind { Bool = 1, Int = 2, Choice = 3, Text = 4 };

struct Def
{
    const char* key;
    const char* category;
    const char* label;
    const char* hint;
    Kind        kind;
    int         def;       // a bool's 0/1, an int, a choice's index
    int         min, max;  // an int's range
    const char* text;      // a text's default; a choice's names, '|' between them
    const char* parent = nullptr;   // a switch this one depends on: shown under it, only while it is on
    const char* palette = nullptr;  // a colour text: picked from this ColorPickerPalette preset (and its "+")
    bool        autoable = false;   // that colour may be empty, automatic: the row has an Auto button
    const char* lead = nullptr;     // that palette's own colours, before the preset's ("#AARRGGBB", '|' between)
    const char* colors = nullptr;   // that palette's colours instead of the preset's ('|' between)
    bool        theme = false;      // first, the theme's window fill: empty (the default) is it, following light and dark
    // A number with one decimal: kept (def, min, max, g_ints) in tenths, 165
    // for 16.5; settings.json holds the number itself, and cfg::f() reads it.
    bool        tenths = false;
};

// Every setting. The order is the window's.
const Def kDefs[] = {
    // ---- General
    // (Overview, the last choice, is offered while tree.overview is on: row_of.)
    // (Was win.restore, a switch under Windows, before sessions: parse_file.)
    // Shown while Sessions are off; on, sessions.start is When Filo starts (refresh_rows).
    { "start.windows", "General", "When Filo starts", "What opens when Filo starts. The windows closed last: those closed together when it last ended, each at its folder. Given a folder, Filo opens only that one. (While Sessions are on, the Sessions page has its own.)", Choice, 0, 0, 0,
      "One window at the Start folder|The windows closed last|The loaded session's windows" },
    // (Was start.folder, without "by window number": parse_file.)
    { "start.from", "General", "Start folder", "What a new Filo shows when it is not given a folder. By window number: the first window opens the folder the first window showed last, the second the second's, and so on.", Choice, 4, 0, 0,
      "Home folder|The folder shown last|The folder shown last by window number|The folder below|{computer} ({drive} tiles)" },
    { "start.custom", "General", "Custom start folder", "Used when Start folder is \"The folder below\".", Text, 0, 0, 0, "" },
    { "ui.jumpList", "General", "Pinned and recent folders in the taskbar button's menu", "A right click on Filo's taskbar button lists the pinned folders and the folders gone to last; picking one opens a window on it. Off: Filo's list is taken away.", Bool, 1, 0, 0, "" },
    { "nav.return", "General", "Coming back to a folder", "Backspace, Back and Forward: the item you were on, at the same height on screen as you left it (wherever the folder's order has moved it since), or the same scroll position as before.", Choice, 0, 0, 0,
      "The item at the same height|The same scroll position" },
    // (Follow Windows was a switch of its own, wheel.followWindows: parse_file.)
    { "wheel.speed", "General", "Mouse wheel speed", "How far a notch scrolls. Follow {system}: {wheel follows}. 1x is a seventh of the list's height.", Choice,
#if defined(__linux__)
      0,   // (as the desktop's other programs scroll: what a Linux user's hand expects)
#else
      3,
#endif
      0, 0,
      "Follow {system}|1x|1.5x|2x|3x|4x" },
    { "watch.mode", "General", "How folders are followed", "How a window hears what changes in the folder it shows. A handle of its own: the folder is kept open -- reliable everywhere, but while a window shows a folder no other program can rename or move the folders above it (Filo's own operations can). The drive's root: nothing is kept open inside folders; each drive is listened to once, for all its windows, and every file change on that drive passes through Filo. The change journal: nothing is kept open either; Windows' own record of changes is read (NTFS drives; one without it goes by its root). It gives no names, so Filo asks each changed file's name, and reads the folder again when a file is gone before it could. Shares always keep a handle of their own. The tree is not affected.", Choice, 0, 0, 0,
      "A handle of its own on each folder|The drive's root|The change journal (NTFS)" },
    { "nav.keysFromChild", "General", "Arrow keys go on from the folder you came from", "Coming back to a folder where the one you came from has moved (its size or date changed while you were inside): the arrow keys go on from it, wherever it went. Off: from the row above where the view came back to.", Bool, 0, 0, 0, "" },

    // ---- Appearance
    { "ui.fontSize", "Appearance", "Text size", "The size of the names in the file list; every other text follows it. One decimal: 16.5.", Int, 160, 90, 280, "",
      nullptr, nullptr, false, nullptr, nullptr, false, true },
    // (Its choices are 50 % and every 5 % up: the bridge's push_settings() reads the index.
    // Was ui.zoom, every 10 % up: parse_file.)
    { "ui.zoomStep", "Appearance", "Zoom", "How large Filo draws everything -- its windows' bars, lists, icons, texts, menus and these settings -- as a share of its usual size. The windows stay where they are on screen.", Choice, 10, 0, 0,
      "50 %|55 %|60 %|65 %|70 %|75 %|80 %|85 %|90 %|95 %|100 %|105 %|110 %|115 %|"
      "120 %|125 %|130 %|135 %|140 %|145 %|150 %|155 %|160 %|165 %|170 %|175 %|180 %|185 %|"
      "190 %|195 %|200 %|205 %|210 %|215 %|220 %|225 %|230 %|235 %|240 %|245 %|250 %" },
    { "theme", "Appearance", "Colours", "Light, dark, or whatever {system} is set to.", Choice, 0, 0, 0, "As {system}|Light|Dark" },
    { "ui.accent", "Appearance", "Accent colour", "The colour of the selection, of what is switched on and of what has the keyboard.", Choice, 0, 0, 0,
      "As {system}|Blue|Teal|Green|Olive|Orange|Red|Pink|Purple|Graphite|Another, given below" },
    { "ui.accentOther", "Appearance", "Another accent colour", "Picking one sets Accent colour to \"Another, given below\". + picks any colour.", Text, 0, 0, 0, "#2A7FD4",
      nullptr, "good" },
    { "ui.paneBackground", "Appearance", "File list and tree background", "Behind the file list and the tree. The first swatch is the theme's own, which follows light and dark; a colour picked is kept in both. + picks any colour.", Text, 0, 0, 0, "",
      nullptr, "own", false, nullptr,
      "#FFFFFF|#FAFAFA|#F5F5F5|#EDEDED|#EEEBE5|#E8ECF0|#2B2B2B|#1F1F1F|#181818|#101010|#2B2824|#22262B", true },
    { "ui.font", "Appearance", "Font", "The font of every text in Filo's windows, menus and settings.", Choice, 0, 0, 0,
      "{fonts}|Another, named below" },
    { "ui.textRender", "Appearance", "Text rendering", "How letters become pixels. " DIL_WIN_APP_NAME "'s own: smooth and slightly soft. DirectWrite: Windows' hinted letters, sharp, in grey. DirectWrite + ClearType: as Explorer draws them, with coloured edges for the screen's subpixels.", Choice, 2, 0, 0,
      DIL_WIN_APP_NAME "'s own (smooth)|DirectWrite|DirectWrite + ClearType" },
    { "ui.fontOther", "Appearance", "Another font", "Used when Font is \"Another, named below\": {font other}.", Text, 0, 0, 0, "" },
    { "ui.pathElide", "Appearance", "Long folder names in the path", "When the path does not fit its box, the longest folder names are cut short first: where a name is cut (the full name shows when the mouse is over it).", Choice, 2, 0, 0,
      "At the start|Between the start and the middle|In the middle|Between the middle and the end|At the end" },
    { "ui.scrollbarsAlways", "Appearance", "Keep scroll bars on screen", "Every scroll bar stays shown while there is something to scroll, without fading. Off: they fade after the time below.", Bool, 1, 0, 0, "" },
    { "ui.scrollbarSeconds", "Appearance", "Scroll bars stay for", "How many seconds a scroll bar stays after the list stops moving, when they are not kept on screen.", Int, 3, 0, 60, "" },

    // ---- File list
    { "list.rowHeight", "File list", "Row height", "The height of a row of the file list and the tree (never less than the text size needs).", Int, 28, 16, 64, "" },
    { "list.icons", "File list", "Icons", "{system's} own icon for each kind of file, or one plain glyph for files and one for folders (the leanest).", Choice, 0, 0, 0,
      "{system} icons|Plain glyphs" },
    { "list.ownIcons", "File list", "Programs and shortcuts show their own icon", "Read from each {own icons} when its row comes into view. Off: one icon a kind of file.", Bool, 1, 0, 0, "" },
    { "list.apkIcons", "File list", "Show Android APK icons", "An .apk shows the app's own icon, read from inside the file when its row comes into view.", Bool, 1, 0, 0, "" },
    { "list.linuxIcons", "File list", "Show Linux binary icons", "An AppImage shows the icon it carries; a Linux program with no extension, the icon a launcher (.desktop) in its folder names. Read when its row comes into view.", Bool,
#if defined(__linux__)
      1,
#else
      0,   // (another system's programs: asked for there, not assumed)
#endif
      0, 0, "" },
    { "list.linuxIconsMost", "File list", "Only in folders with at most this many files without an extension", "A folder with more of them than this (a system's folder of programs, a tree of sources) is left alone: none of its files without an extension is opened to see whether it is a program. An .AppImage is not counted.", Int, 10, 0, 100000, "", "list.linuxIcons" },
    { "list.clickRename", "File list", "A click on a selected name renames it", "In the details view: a second, slow click on the name of the selected item lets it be typed, as {keys:rename} does. A double click still opens it.", Bool, 1, 0, 0, "" },
    { "list.showHidden", "File list", "Show hidden items", "{hidden items}, drawn dimmed.", Bool, 1, 0, 0, "" },
    { "list.showSystem", "File list", "Show system items", "Protected operating system files, drawn dimmed.", Bool, 0, 0, 0, "" },
    { "list.showExtensions", "File list", "Show file extensions", "\"report.pdf\" rather than \"report\".", Bool, 1, 0, 0, "" },
    { "list.cursorBorder", "File list", "Border around the current item", "A thin border shows the item the keyboard is on: where the arrow keys move from. Ctrl+arrows move it without changing the selection.", Bool, 1, 0, 0, "" },
    { "list.cursorBorderOpacity", "File list", "Border opacity", "How strong the border is: 1.0 is the full accent colour, lower is fainter.", Int, 5, 1, 10, "", "list.cursorBorder",
      nullptr, false, nullptr, nullptr, false, true },
    { "list.zebra", "File list", "Zebra rows", "Every other row of the details view a shade apart, easier to follow across the columns. Its two colours are below.", Bool, 0, 0, 0, "" },
    { "list.zebraFirst", "File list", "Zebra first colour", "The first, third, fifth... row of the details view. Transparent: no colour. Auto: the list's own background.", Text, 0, 0, 0, "",
      "list.zebra", "pastelgood", true, "#00000000|#FFFFFF" },
    { "list.zebraSecond", "File list", "Zebra second colour", "The rows between them. Transparent: no colour. Auto: a very light grey (a faintly lighter band in dark colours).", Text, 0, 0, 0, "",
      "list.zebra", "pastelgood", true, "#00000000|#FFFFFF" },
    { "list.foldersFirst", "File list", "Folders first", "Folders above files, whatever the list is sorted by.", Bool, 1, 0, 0, "" },
    { "list.dateFormat", "File list", "Dates", "How the Modified and Created columns are written.", Choice, 0, 0, 0,
      "2026-11-16 14:02|As {system} writes short dates" },
    { "list.sizeFormat", "File list", "Sizes", "How the Size column is written.", Choice, 0, 0, 0,
      "Adaptive (1.20 MB)|Kilobytes (1,229 KB)|Bytes (1,258,291)" },
    { "sizes.calculate", "File list", "Calculate folder sizes", "Each folder's size is added up in the background when its parent is shown, and kept up to date while it is. The kinds of {drive} below say where.", Bool, 1, 0, 0, "" },
    { "sizes.ssd", "File list", "On SSDs", "Solid-state drives (and RAM disks): adding up a folder is quick.", Bool, 1, 0, 0, "", "sizes.calculate" },
    { "sizes.hdd", "File list", "On hard disks", "Spinning disks: adding up a large folder keeps the disk busy for a while.", Bool, 0, 0, 0, "", "sizes.calculate" },
    { "sizes.network", "File list", "On network locations", "{network places}: every folder is read over the network.", Bool, 0, 0, 0, "", "sizes.calculate" },
    { "sizes.threads", "File list", "Folder size threads", "How many folders are read at once while sizes are added up (one on a hard disk, where more are slower).", Int, 4, 1, 16, "", "sizes.calculate" },
    { "menu.hashes", "File list", "Hash entries in the items menu", "Copy hash (the Hash column's algorithm, of the selected files), Hashes... (one file's CRC-32, MD5, SHA-1 and SHA-256, worked out when its Compute button is pressed) and Compute hashes (the Hash column's, over its size limit too). The Menus page places them.", Bool, 1, 0, 0, "" },
    { "hashes.algorithm", "File list", "Hash column", "The algorithm of the Hash column when it is put in a folder's details view (the header's right-click menu; its Hash algorithm submenu changes a folder's own).", Choice, 0, 0, 0,
      "CRC-32|MD5|SHA-1|SHA-256" },
    { "hashes.maxMB", "File list", "Hash column: largest file (MB)", "Larger files show a dash in the Hash column; Hashes... works them out on request.", Int, 512, 1, 1048576, "" },
    { "hashes.hdd", "File list", "Hash column on hard disks", "Spinning disks: hashing keeps the disk busy while the column is shown. Off: a dash.", Bool, 0, 0, 0, "" },
    { "hashes.network", "File list", "Hash column on network locations", "{network places}: each file shown is read over the network. Off: a dash.", Bool, 0, 0, 0, "" },

    // ---- Views
    { "view.mode", "Views", "View of a folder not seen before", "Details: a row each, with columns. List: names in columns. Icons: a grid of thumbnails.", Choice, 0, 0, 0,
      "Details|List|Icons" },
    { "view.listMaxWidth", "Views", "List view: widest column", "The List view's columns are as wide as the longest name they show, up to this many pixels (at 100% scale).", Int, 400, 120, 1200, "" },
    { "view.size", "Views", "Thumbnail size", "The side of a thumbnail in the Icons view of a folder not seen before. {keys:thumbBigger} and {keys:thumbSmaller} change a folder's own.", Int, 96, 32, 256, "" },
    { "view.columns", "Views", "Columns of a folder not set up", "The fields after the name, in their order, with commas between: Modified, Type, Size, Created, Extension, Attributes, Mark, and one hash: CRC-32, MD5, SHA-1 or SHA-256. A width may follow a name, as Modified=170. A folder's header menu can also make its own columns the default.", Text, 0, 0, 0, "Modified, Type, Size" },
    { "list.sort", "Views", "Sorting of a folder not set up", "What a folder is sorted by until you sort it yourself.", Choice, 0, 0, 0, "Name|Modified|Type|Size|Created|Extension|Attributes" },
    { "list.sortDescending", "Views", "...descending", "Z to A, newest or largest first.", Bool, 0, 0, 0, "" },
    { "view.perFolder", "Views", "Remember the view of each folder", "Off: a window keeps its view as you browse.", Bool, 1, 0, 0, "" },
    { "view.thumbnails", "Views", "Thumbnails", "In the Icons view: {system's} own thumbnails (pictures, videos, documents...), or only icons.", Choice, 0, 0, 0,
      "Everywhere|On local disks only|Never: icons only" },
    { "view.deviceThumbnails", "Views", "Thumbnails on phones and cameras", "In the Icons view of a device's folder: the small pictures the device keeps of its photos and videos. They wait while a copy to or from that device runs, so it keeps its full speed.", Bool, 1, 0, 0, "" },

    // ---- Tree
    { "tree.show", "Tree", "Show the tree in new windows", "The tree can be shown or hidden in each window with the bar's first button.", Bool, 1, 0, 0, "" },
    { "tree.pinned", "Tree", "Pinned section", "Desktop, Documents, Downloads and the other pinned folders.", Bool, 1, 0, 0, "" },
    { "tree.thisPC", "Tree", "{computer} section", "The {drives}, each opening to its folders.{trash row}", Bool, 1, 0, 0, "" },
    { "tree.overview", "Tree", "{computer} {drive} tiles", "A \"{computer}\" row first in the {computer} section: every {drive} and how full it is, as tiles in the file list. Up from a {drive} goes there{up else}. Also a choice of Start folder.", Bool, 1, 0, 0, "" },
    { "tree.devices", "Tree", "Devices section", "Phones, tablets, cameras and players connected by USB, each opening to its storages and folders. Filo speaks to them itself (MTP): listings, copies and thumbnails do not wait for each other, and any copy can be stopped.{devices taken}", Bool, 1, 0, 0, "" },
    { "tree.recent", "Tree", "Recent section", "The folders gone to last, newest first. The palette ({keys:palette}) finds them too.", Bool, 1, 0, 0, "" },
    { "tree.recentCount", "Tree", "Recent folders shown", "How many the Recent section lists.", Int, 10, 1, 50, "", "tree.recent" },
    { "tree.places", "Tree", "Places section", "This PC (with phones and other devices), the network and the Recycle Bin.", Bool, 1, 0, 0, "" },
    { "tree.storage", "Tree", "Storage section", "The {drives} and how full they are, at the bottom.", Bool, 1, 0, 0, "" },
    { "tree.keepOpen", "Tree", "Keep opened folders between sessions", "Each numbered window opens the tree's {drives} and folders as it left them. Off: the tree starts closed, opened only down to the folder shown.", Bool, 0, 0, 0, "" },
    { "tree.follow", "Tree", "Follow the folder shown", "The tree opens down to the window's folder and keeps it in view.", Bool, 1, 0, 0, "" },
    { "tree.zebra", "Tree", "Zebra rows", "Every other row of the tree a shade apart. Its two colours are below.", Bool, 0, 0, 0, "" },
    { "tree.zebraFirst", "Tree", "Zebra first colour", "The first, third, fifth... row of the tree. Transparent: no colour. Auto: the tree's own background.", Text, 0, 0, 0, "",
      "tree.zebra", "pastelgood", true, "#00000000|#FFFFFF" },
    { "tree.zebraSecond", "Tree", "Zebra second colour", "The rows between them. Transparent: no colour. Auto: a very light grey (a faintly lighter band in dark colours).", Text, 0, 0, 0, "",
      "tree.zebra", "pastelgood", true, "#00000000|#FFFFFF" },
    { "tree.showHidden", "Tree", "Show hidden folders in the tree", "Hidden and system folders are left out of the tree otherwise.", Bool, 0, 0, 0, "" },

    // ---- Search
    { "search.typeToFilter", "Search", "Typing starts a search", "A letter typed in the file list filters it. Off: {keys:find} only.", Bool, 1, 0, 0, "" },
    { "search.partial", "Search", "Partial matches", "After the names that hold what was typed, those that hold its letters in order: \"dcmn\" finds \"documents\". Each window's search bar can switch it.", Bool, 1, 0, 0, "" },
    { "search.rank", "Search", "Best match first", "What the search finds is ordered by how well it matches -- the whole name, its start, a word's start, letters side by side -- instead of the folder's order. Full matches still come before partial ones. Each window's search bar can switch it.", Bool, 0, 0, 0, "" },
    { "search.deep", "Search", "Look in subfolders","A search covers the folder and everything under it. Each window's search bar can switch it.", Bool, 0, 0, 0, "" },
    { "search.position", "Search", "Search bar", "Where the search bar appears.", Choice, 0, 0, 0, "In the status bar|In the top bar" },
    { "search.threads", "Search", "Subfolder search threads", "How many folders are read at once when looking in subfolders (one on a hard disk, where more are slower).", Int, 4, 1, 16, "" },

    // ---- Windows
    { "win.placement", "Windows", "Where a new window opens", "Numbered places: the first window opens where the first window was last, the second where the second was, and so on.", Choice, 0, 0, 0,
      "Numbered places|Where a window was last closed|Stepped from the active window|Centre of the mouse's screen|Over the active window" },
    { "win.fallback", "Windows", "With no remembered place", "Used by \"Numbered places\" and \"Where a window was last closed\" when there is none to use.", Choice, 0, 0, 0,
      "Stepped from the active window|Centre of the mouse's screen|Over the active window" },
    { "win.cascadeStep", "Windows", "Step", "How far, right and down, a stepped window opens from the active one.", Int, 32, 8, 120, "" },
    { "win.width", "Windows", "Default width", "Of a window with no remembered size.", Int, 1100, 480, 4000, "" },
    { "win.height", "Windows", "Default height", "Of a window with no remembered size.", Int, 720, 320, 3000, "" },

    // ---- Sessions (src/sessions.h): the main switch; off, nothing of sessions is offered or done.
    { "sessions.enabled", "Sessions", "Sessions", "Saved sets of windows, each window's folder and place: the Sessions submenu of the ☰ menu, the loaded session, its auto-save, and When Filo starts' \"The loaded session's windows\". Off, all of that is gone (the saved sessions are kept for when it is on again).", Bool, 0, 0, 0, "" },
    { "sessions.start", "Sessions", "When Filo starts", "What opens when Filo starts while Sessions are on. The windows closed last: those closed together when it last ended, each at its folder. The loaded session: the one loaded when Filo last ended, its windows at their places (one with no windows opens one at the Start folder). With the other two, Default is the loaded session. Given a folder, Filo opens only that one -- with the loaded session's windows too while Auto save session is on.", Choice, 2, 0, 0,
      "One window at the Start folder|The windows closed last|The loaded session's windows", "sessions.enabled" },
    { "sessions.autoSave", "Sessions", "Auto save session", "The loaded session follows the windows: written a moment after one opens, moves or goes to another folder, or closes while others stay. The windows closed together at the end stay in it. Also in the Sessions menu.", Bool, 0, 0, 0, "", "sessions.enabled" },
    { "sessions.unsaved", "Sessions", "Loading a session after its windows changed", "With Auto save session off, \"Load this session\" when the windows open are not the loaded session's any more (another folder, moved, opened or closed): the changes are dropped, or Filo asks whether to save them into the loaded session first.", Choice, 0, 0, 0,
      "Drop the changes|Ask first", "sessions.enabled" },

    // ---- File operations
    { "ops.engine", "File operations", "Engine for copies, moves and deletes for good", "Filo's own: many files at once (more on SSDs, fewer on hard disks), big files first; a move to another drive deletes each original only once its copy checks out; a copy cut off when Filo was killed can be resumed at the next start. It works with Filo's own progress window and, for copies and moves, Filo's own dialog for names already taken. What it cannot do -- links and junctions inside, files in use or needing administrator rights -- goes to Windows' engine at the end. The Recycle Bin is always Windows'. Windows': Explorer's engine for everything.", Choice, 0, 0, 0,
      "Filo's own|Windows'" },
    { "ops.confirmDelete", "File operations", "Ask before moving to the {bin}", "Filo asks before Delete moves the selected items to the {bin}.", Bool, 1, 0, 0, "" },
    { "ops.confirmDeleteForever", "File operations", "Ask before deleting for good", "Filo asks before the selected items are deleted without the {bin} ({keys:deleteForever}).", Bool, 1, 0, 0, "" },
    { "ops.recycle", "File operations", "Delete moves to the {bin}", "Off: the Delete key deletes for good, as {keys:deleteForever} always does (Filo asks first, unless \"Ask before deleting for good\" is off).", Bool, 1, 0, 0, "" },
    { "ops.progress", "File operations", "Progress of copies, moves, deletes and zips", "Filo's own window: every operation in one window, with pause, cancel and the queue. Windows' window: the one Explorer shows.", Choice, 0, 0, 0,
      "Filo's own window|Windows' progress window" },
    { "ops.progressStays", "File operations", "Progress window stays after the last one ends", "How long Filo's own progress window stays once every operation in it has finished well, so the finished rows can be read. One that failed stays until it is dismissed.", Choice, 2, 0, 0,
      "Goes at once|0.5 seconds|1 second|2 seconds|3 seconds|4 seconds|5 seconds|10 seconds" },
    { "ops.taskbarProgress", "File operations", "Show progress on the {bar}", "{bar hint}", Bool, 1, 0, 0, "" },
    { "ops.conflicts", "File operations", "When a name is already taken", "Filo's own dialog: replace, skip, keep both or replace if newer, for one name or all of them; folders are merged. Windows' dialog: the one Explorer shows.", Choice, 0, 0, 0,
      "Filo's own dialog|Windows' dialog" },
    { "ops.queue", "File operations", "Queue operations that share a disk", "A copy, move, delete or zip waits while another one works on any of the same physical disks, then starts; those on other disks run at once. A move within one {drive} never waits.", Bool, 1, 0, 0, "" },
    { "ops.verify", "File operations", "Check copies", "After a copy or move by Filo's own engine. Quick: each copy's size and date are the original's. Full: each copy is read back from the disk and compared byte by byte (slower: everything is read twice). A move to another {drive} always checks quickly before it deletes an original.", Choice, 0, 0, 0,
      "Off|Quick: size and date|Full: every byte" },
    { "ops.speedLimit", "File operations", "Speed limit (MB/s)", "Copies and moves by Filo's own engine, all of them together, go no faster than this. A change applies to those already running. 0: no limit.", Int, 0, 0, 100000, "" },
    { "ops.commandWarn", "File operations", "Ask before a command gets many items", "A command of yours (Settings, Commands) started with more selected items than the number below asks first.", Bool, 1, 0, 0, "" },
    { "ops.commandWarnCount", "File operations", "\"Many items\" is more than", "How many selected items a command takes without asking.", Int, 20, 1, 100000, "" },
    { "ops.openAskCount", "File operations", "Ask before opening more than", "Enter or Open with several items selected opens every file, and every folder in a window of its own. With more items than this, Filo asks first; so it does when it is started on more folders than this. 0: never asks.", Int, 10, 0, 100000, "" },
    { "ops.zipLevel", "File operations", "Zip compression", "How hard \"Compress to zip\" works: Fast makes a larger archive sooner, Best a slightly smaller one much later.", Choice, 1, 0, 0,
      "Fast|Normal|Best" },
    { "ops.zipLegacyNames", "File operations", "Names in old zips", "A zip made by an old program does not say how its names are written. This computer's code page: as Explorer reads them (accented letters of zips made on a Windows like this one come out right). Code page 437: what the zip format itself says.", Choice, 0, 0, 0,
      "This computer's code page|Code page 437" },
    { "ops.newFolder", "File operations", "New folder name", "The name a new folder is given before you type its own.", Text, 0, 0, 0, "New folder" },
    { "ops.newFile", "File operations", "New file name", "The name, with its extension, a new file is given before you type its own.", Text, 0, 0, 0, "New file.txt" },

    // ---- Kept, never listed (an empty category): what the bar's edit mode saves
    // (src/barorder.h). The pieces in their order, with commas between, and
    // every piece that order was made against -- one of those missing from the
    // order was deleted; one not among them is new and goes to its place.
    // Empty: the default bar. "Reset all settings" leaves them alone (the bar's
    // menu has its own Reset to default).
    { "bar.order", "", "", "", Text, 0, 0, 0, "" },
    { "bar.known", "", "", "", Text, 0, 0, 0, "" },
    // The context menus' arrangement (src/menuorder.h), the items menu's and the
    // folder menu's: their entries in order, with commas between; empty for the
    // default menu. Edited on the Menus page, which has its own Reset to default.
    { "menu.items", "", "", "", Text, 0, 0, 0, "" },
    { "menu.folder", "", "", "", Text, 0, 0, 0, "" },
    // A saved items menu was given the hash entries (menus::migrate()), once.
    { "menu.hashKeys", "", "", "", Bool, 0, 0, 0, "" },
    // ...and the mark entries (Mark / Unmark; Unmark all here in the folder menu), once.
    { "menu.markKeys", "", "", "", Bool, 0, 0, 0, "" },
    // ...and "Open with", where Filo's menu lists the programs (os::Caps::openWith), once.
    { "menu.openWithKey", "", "", "", Bool, 0, 0, 0, "" },
    // The permissions (src/perms.cpp): the version that has asked for them all,
    // and which were asked for since, with '|' between them.
    { "perm.version", "", "", "", Text, 0, 0, 0, "" },
    { "perm.asked", "", "", "", Text, 0, 0, 0, "" },
};
const int kCount = (int)(sizeof kDefs / sizeof *kDefs);

using Ints  = std::unordered_map<std::string, int>;
using Texts = std::unordered_map<std::string, std::string>;

Ints                                         g_ints;
Texts                                        g_texts;
std::function<void(const std::string&)>      g_changed;
fx::PathStr                                  g_folder;
int64_t                                      g_file_time = 0;   // settings.json's, as last read or written
dil::TimerHandle                             g_watch, g_save;
// The keys changed since the file was last written: a read of the file
// (edited by hand meanwhile) keeps them over what it says.
std::unordered_set<std::string>              g_dirty;
// settings.json is there but is not settings (a hand edit's typo): the values
// in use are kept, and the file is put aside as settings.json.bad before it is
// written over.
bool                                         g_bad_file = false;
int64_t                                      g_bad_time = 0;    // the bad file's time, said once in the log
// settings.json has been read (or found missing, or not settings) at least
// once. Until then nothing is written: a file held by another program at
// start left Filo on the defaults, and the first change wrote them over every
// setting the user had.
bool                                         g_read_once = false;
unsigned long                                g_save_err  = 0;   // the last save's failure, said once in the change log
dil::VecModel<ui::SettingRow>                g_rows;
std::string                                  g_category = "General";
std::string                                  g_search;

const Def* def_of(const char* key)
{
    for (const Def& d : kDefs)
        if (strcmp(d.key, key) == 0)
            return &d;
    return nullptr;
}

std::vector<std::string> split(const char* text)
{
    std::vector<std::string> out;
    std::string              cur;
    for (const char* c = text; *c; ++c) {
        if (*c == '|') {
            out.push_back(cur);
            cur.clear();
        } else
            cur += *c;
    }
    out.push_back(cur);
    return out;
}

int clamp(const Def& d, int v)
{
    if (d.kind == Bool)
        return v ? 1 : 0;
    if (d.kind == Choice) {
        const int n = (int)split(os::worded(d.text).c_str()).size();   // ("{fonts}" is nine names)
        return v < 0 || v >= n ? d.def : v;
    }
    return v < d.min ? d.min : v > d.max ? d.max : v;
}

fx::PathStr folder_now();

fx::PathStr file() { return folder_now() + FX_SEP FX_T("settings.json"); }

// ---- where, and who --------------------------------------------------------------

// The running filo.exe, whole.
fx::PathStr exe_path() { return os::exe_path(); }

// A folder's path as one folder name: "D:\apps\Filo" -> "D-apps-Filo". Each
// Filo keeps its settings under the folder its exe runs from, so a test copy
// or a build elsewhere never writes the installed one's (two Filos shared
// %APPDATA%\Filo, and either one's settings could land on the other's).
// Names are compared ignoring case, as Windows does. A very long one keeps
// its start and ends in a hash of the whole path, so two stay apart.
fx::PathStr flat_name(fx::PathStr dir)
{
    if (dir.rfind(FX_T("\\\\?\\UNC\\"), 0) == 0)
        dir = FX_T("UNC\\") + dir.substr(8);
    else if (dir.rfind(FX_T("\\\\?\\"), 0) == 0)
        dir = dir.substr(4);
    else if (dir.rfind(FX_T("\\\\"), 0) == 0)
        dir = FX_T("UNC\\") + dir.substr(2);
    fx::PathStr out;
    for (fx::Char c : dir) {
        if (c == FX_T(':'))
            continue;
        if (c == fx::kSep || c == FX_T('/'))
            c = FX_T('-');
        else if ((unsigned)c < 32 || fx::tchr(FX_T("<>\"|?*"), c))
            c = FX_T('_');
        if (c == FX_T('-') && !out.empty() && out.back() == FX_T('-'))
            continue;
        out += c;
    }
    while (!out.empty() && (out.back() == FX_T('-') || out.back() == FX_T('.') || out.back() == FX_T(' ')))
        out.pop_back();
    while (!out.empty() && (out.front() == FX_T('-') || out.front() == FX_T(' ')))
        out.erase(0, 1);
    if (out.empty())
        return FX_T("Filo");
    const size_t kMax = 80;
    if (out.size() > kMax) {
        uint64_t h = 1469598103934665603ull;   // FNV-1a of the path, case folded
        for (fx::Char c : dir) {
            const fx::Char l = c >= FX_T('A') && c <= FX_T('Z') ? (fx::Char)(c - FX_T('A') + FX_T('a')) : c;
            h = (h ^ (uint64_t)l) * 1099511628211ull;
        }
        fx::Char tail[24];
        FX_SPRINTF(tail, 24, FX_T("-%016llx"), (unsigned long long)h);
        out.resize(kMax - 17);
        while (!out.empty() && (out.back() == FX_T('-') || out.back() == FX_T('.') || out.back() == FX_T(' ')))
            out.pop_back();
        out += tail;
    }
    return out;
}

// Beside the exe when a settings.json is there: a portable Filo. Otherwise
// %APPDATA%\Filo\<the exe's folder, flat> (~/.config/filo, ~/Library/Application
// Support/Filo: one folder a user there). Worked out on first use: what
// asked before load() (the device asides, at start) got "" and wrote at the
// drive's root.
fx::PathStr folder_now()
{
    if (!g_folder.empty())
        return g_folder;
    // (The longest path Windows has: in a folder past MAX_PATH the name came
    // back cut, and the portable settings beside it were not found.)
    fx::PathStr beside = exe_path();
    const size_t cut    = beside.find_last_of(fx::kSep);
    if (cut != fx::PathStr::npos)
        beside.erase(cut);
    // (Where a portable one's would be, and the folder's name otherwise, are
    // the system's to say: src/os.h portable_folder(), settings_leaf().)
    const fx::PathStr own = beside.empty() ? beside : os::portable_folder(beside);
    if (!own.empty() && os::attrs(long_path(own + FX_SEP FX_T("settings.json"))) != os::kAttrNone)
        g_folder = own;
    else {
        const fx::PathStr roaming = os::known_folder(os::Folder::Settings, os::Known::Made);
        if (!roaming.empty())
            g_folder = roaming + FX_SEP + os::settings_leaf(flat_name(beside));
        else
            g_folder = beside;
    }
    return g_folder;
}

// ---- the change log --------------------------------------------------------------
//
// settings-changes.log beside settings.json: a line when this Filo starts
// (its exe and process), and one for every setting that changes -- the key,
// what it was and is, and what changed it (the settings window's list pick,
// a switch, the toolbar's edit mode, a reset, the file changed on disk...).
// Settings that changed unasked are then found by reading it. Past 1 MB it
// goes to settings-changes.old.log and starts again.

void journal(const std::string& line)
{
    const fx::PathStr dir = folder_now();
    if (dir.empty())
        return;
    // (Through the long form, as every file of the settings folder: a portable
    // Filo's beside an exe past MAX_PATH were never read or written.)
    const fx::PathStr path = long_path(dir + FX_SEP FX_T("settings-changes.log"));
    os::Info   a;
    const bool there = os::stat(path, a);
    if (there && a.size > (1 << 20))
        os::replace_file(path, long_path(dir + FX_SEP FX_T("settings-changes.old.log")));
    // The folder made only when there is no log yet (a first run): it was
    // asked of the disk again at every line.
    if (!there)
        make_folders(dir);
    const os::DateTime t = os::local_now();
    char stamp[40];
    snprintf(stamp, sizeof stamp, "%04u-%02u-%02u %02u:%02u:%02u.%03u  ", (unsigned)t.year, (unsigned)t.month, (unsigned)t.day,
             (unsigned)t.hour, (unsigned)t.minute, (unsigned)t.second, (unsigned)t.ms);
    os::append_file(path, stamp + line + "\r\n");   // one write: whole lines, even from two Filos
}

std::string pid_text()
{
    return "pid " + std::to_string((unsigned long)os::pid());
}

// A setting's value as the log writes it: a choice with its name, a switch as
// on / off, a one-decimal number as 16.5, a text quoted (cut when long).
std::string value_text(const Def& d, int v, const std::string& text);

int64_t file_time()
{
    os::Info a;
    if (!os::stat(long_path(file()), a))
        return 0;
    return a.mtime;
}

void defaults_into(Ints& ints, Texts& texts)
{
    ints.clear();
    texts.clear();
    for (const Def& d : kDefs) {
        if (d.kind == Text)
            texts[d.key] = d.text;
        else
            ints[d.key] = d.def;
    }
}

void defaults() { defaults_into(g_ints, g_texts); }

std::string value_text(const Def& d, int v, const std::string& text)
{
    if (d.kind == Text) {
        std::string t = text.size() > 200 ? text.substr(0, 200) + "..." : text;
        return "\"" + t + "\"";
    }
    if (d.kind == Bool)
        return v ? "on" : "off";
    if (d.kind == Choice) {
        const std::vector<std::string> names = split(os::worded(d.text).c_str());
        return std::to_string(v) + (v >= 0 && v < (int)names.size() ? " (" + names[v] + ")" : std::string());
    }
    if (d.tenths) {
        char buf[32];
        snprintf(buf, sizeof buf, "%s%d.%d", v < 0 ? "-" : "", std::abs(v) / 10, std::abs(v) % 10);
        return buf;
    }
    return std::to_string(v);
}

// Every setting whose value differs between the two sets, one log line each.
void journal_diff(const Ints& was_i, const Texts& was_t, const Ints& now_i, const Texts& now_t, const char* why)
{
    for (const Def& d : kDefs) {
        if (d.kind == Text) {
            const auto a = was_t.find(d.key);
            const auto b = now_t.find(d.key);
            const std::string av = a == was_t.end() ? std::string() : a->second;
            const std::string bv = b == now_t.end() ? std::string() : b->second;
            if (av != bv)
                journal(std::string(d.key) + ": " + value_text(d, 0, av) + " -> " + value_text(d, 0, bv) + "  [" + why + "]");
        } else {
            const auto a  = was_i.find(d.key);
            const auto b  = now_i.find(d.key);
            const int  av = a == was_i.end() ? 0 : a->second;
            const int  bv = b == now_i.end() ? 0 : b->second;
            if (av != bv)
                journal(std::string(d.key) + ": " + value_text(d, av, std::string()) + " -> " +
                        value_text(d, bv, std::string()) + "  [" + why + "]");
        }
    }
}

enum class Read { Ok, Missing, Busy, Bad };

// The file over the defaults in `ints` / `texts`; a key it lacks, or a value of
// the wrong kind, keeps its default. Missing: there is none. Busy: it could not
// be opened or read just now (another program holds it). Bad: it is there but
// is not settings -- empty, too large, or not a JSON object.
Read parse_file(Ints& ints, Texts& texts)
{
    // Opened sharing everything, delete too: Filo's own save (and another
    // Filo's) replaces the file by renaming over it, which an open without
    // FILE_SHARE_DELETE refuses.
    std::string text;
    bool        opened = false, read_ok = false;
    for (int tries = 0; tries < 5 && !opened; ++tries) {
        uint32_t e = 0;
        opened     = os::read_file(long_path(file()), text, 1 << 20, 0, &e, &read_ok);
        if (opened)
            break;
        if (e == os::err::not_found || e == os::err::path_not_found)
            return Read::Missing;
        os::sleep_ms(20);
    }
    if (!opened)
        return Read::Busy;
    if (!read_ok)
        return Read::Busy;
    dil::json::Value root;
    if (text.empty() || !dil::json::parse(text, root) || !root.is_object())
        return Read::Bad;
    for (const Def& d : kDefs) {
        const dil::json::Value& v = root[d.key];
        if (d.kind == Text) {
            if (v.is_string())
                texts[d.key] = v.str();
        } else if (d.kind == Bool) {
            // true / false as Filo writes them, or 0 / 1 as a hand may.
            if (v.is_bool())
                ints[d.key] = v.to_bool() ? 1 : 0;
            else if (v.is_number())
                ints[d.key] = v.to_int() != 0 ? 1 : 0;
        } else if (v.is_number()) {
            // A tenths number is written as itself (16.5), a whole one as before.
            const double n = d.tenths ? v.to_double() * 10.0 : (double)v.to_int();
            if (std::isfinite(n) && n > -2e9 && n < 2e9)
                ints[d.key] = clamp(d, (int)std::lround(n));
        }
    }
    // The zebra colours were one pair under Appearance (ui.zebraFirst / Second)
    // before the list and the tree had a pair each: a file of then gives both.
    static const char* const kOldZebra[][3] = {
        { "ui.zebraFirst", "list.zebraFirst", "tree.zebraFirst" },
        { "ui.zebraSecond", "list.zebraSecond", "tree.zebraSecond" },
    };
    for (const auto& z : kOldZebra) {
        const dil::json::Value& old = root[z[0]];
        if (!old.is_string())
            continue;
        for (int k = 1; k < 3; ++k)
            if (!root[z[k]].is_string())
                texts[z[k]] = old.str();
    }
    // The wheel following Windows was a switch (wheel.followWindows) beside
    // the speed (then 0 = 1x .. 4 = 4x) before it was the speed's first choice.
    // Every file of then has that key: with it on, Follow Windows; off, its
    // speed one further down. (The next save leaves the old key out.)
    {
        const dil::json::Value& old = root["wheel.followWindows"];
        if (old.is_bool() || old.is_number()) {
            const bool              follow = old.is_bool() ? old.to_bool() : old.to_int() != 0;
            const dil::json::Value& speed  = root["wheel.speed"];
            const int               was    = speed.is_number() ? (int)speed.to_int() : 2;
            ints["wheel.speed"]            = follow ? 0 : was >= 0 && was <= 4 ? was + 1 : 3;
        }
    }
    // "Reopen the last windows" (win.restore) became When Filo starts' second choice.
    {
        const dil::json::Value& old = root["win.restore"];
        if ((old.is_bool() || old.is_number()) && !root["start.windows"].is_number())
            if (old.is_bool() ? old.to_bool() : old.to_int() != 0)
                ints["start.windows"] = 1;
    }
    // Start folder was start.folder (Home, shown last, below, This PC) before
    // "by window number" came third: a file of then has only the old key,
    // its last two choices one further down. (The next save leaves it out.)
    {
        const dil::json::Value& old = root["start.folder"];
        if (old.is_number() && !root["start.from"].is_number()) {
            const int was           = (int)old.to_int();
            ints["start.from"]      = was == 0 || was == 1 ? was : was == 2 || was == 3 ? was + 1 : 4;
        }
    }
    // Zoom was ui.zoom, 50 % and every 10 % up (0 .. 20), before its steps were
    // of 5 %: the same zoom is twice as far down. (The next save leaves it out.)
    {
        const dil::json::Value& old = root["ui.zoom"];
        if (old.is_number() && !root["ui.zoomStep"].is_number()) {
            const int was = (int)old.to_int();
            if (was >= 0 && was <= 20)
                ints["ui.zoomStep"] = was * 2;
        }
    }
    return Read::Ok;
}

// The file read again. Only a file that reads as settings replaces the values
// in use: a typo in a hand edit, or a read that loses a race with a save, used
// to leave every setting at its default -- and the next change wrote those over
// the whole file. A change not yet written stays over what the file says.
// Whether the values in use changed.
bool read_file()
{
    const int64_t t = file_time();
    Ints          ints;
    Texts         texts;
    defaults_into(ints, texts);
    const Read r = parse_file(ints, texts);
    if (r == Read::Busy) {
        // Not taken as read: the watch tries again in two seconds.
        static bool said = false;
        if (!g_read_once && !said) {
            said = true;
            journal("settings.json could not be opened (another program holds it): the defaults are in use until it can");
        }
        g_file_time = 0;
        return false;
    }
    const bool first = !g_read_once;
    g_read_once      = true;   // (missing and bad files count: there is nothing of the user's to lose)
    if (first)
        journal(r == Read::Missing ? "settings.json: none yet, the defaults"
                : r == Read::Bad   ? "settings.json: not settings, the defaults kept until it is fixed"
                                   : "settings.json read");
    if (r == Read::Bad) {
        if (t != g_bad_time) {
            dil::log_info("filo", "settings.json is not settings (a typo?): the settings in use are kept; "
                                   "it is put aside as settings.json.bad before the next save");
            if (!first)
                journal("settings.json changed on disk and is not settings: the settings in use are kept");
        }
        g_bad_time  = t;
        g_bad_file  = true;
        g_file_time = t;   // not read again until it changes
        return false;
    }
    g_bad_file  = false;
    g_file_time = t;
    for (const std::string& k : g_dirty) {
        const auto i = g_ints.find(k);
        if (i != g_ints.end())
            ints[k] = i->second;
        const auto s = g_texts.find(k);
        if (s != g_texts.end())
            texts[k] = s->second;
    }
    const bool same = ints == g_ints && texts == g_texts;
    // Read again while running: what the file brought is said, key by key --
    // a hand edit, or another Filo of the same folder writing its own.
    if (!first && !same)
        journal_diff(g_ints, g_texts, ints, texts, "settings.json changed on disk");
    g_ints.swap(ints);
    g_texts.swap(texts);
    return !same;
}

// Whether the file was written.
bool write_file()
{
    dil::json::Value root = dil::json::object();
    for (const Def& d : kDefs) {
        if (d.kind == Text)
            root.set(d.key, dil::json::Value(g_texts[d.key]));
        else if (d.kind == Bool)
            root.set(d.key, dil::json::Value(g_ints[d.key] != 0));
        else if (d.tenths && g_ints[d.key] % 10 != 0)
            root.set(d.key, dil::json::Value(g_ints[d.key] / 10.0));
        else if (d.tenths)
            root.set(d.key, dil::json::Value(g_ints[d.key] / 10));   // a whole size stays 16, not 16.0
        else
            root.set(d.key, dil::json::Value(g_ints[d.key]));
    }
    const std::string text = root.dump(2) + "\n";
    make_folders(g_folder);
    // A file that did not read as settings is kept for its owner to look at,
    // and only once it is kept is it written over: a copy refused (a
    // settings.json.bad held open in an editor) went on to the write, and
    // the hand edit was lost. Then a name with the time, and failing that no
    // save (tried again in a few seconds; the changes wait in g_dirty).
    if (g_bad_file) {
        const fx::PathStr here = long_path(file());
        const fx::PathStr  bad  = here + FX_T(".bad");
        fx::PathStr        kept;
        uint32_t           err = 0;
        if (os::copy_file(here, bad))
            kept = FX_T("settings.json.bad");
        else {
            const os::DateTime t = os::local_now();
            fx::Char stamp[40];
            FX_SPRINTF(stamp, 40, FX_T(".bad-%04u%02u%02u-%02u%02u%02u"), (unsigned)t.year, (unsigned)t.month, (unsigned)t.day,
                     (unsigned)t.hour, (unsigned)t.minute, (unsigned)t.second);
            if (os::copy_file(here, here + stamp))
                kept = fx::PathStr(FX_T("settings.json")) + stamp;
            else {
                err = os::last_error();
                // Gone meanwhile (deleted by hand): nothing left to keep.
                if (os::attrs(here) == os::kAttrNone)
                    kept = FX_T("-");
            }
        }
        if (kept.empty()) {
            dil::log_info("filo", "settings not saved: settings.json is not settings, and it could not be put aside "
                                   "(error %lu)", (unsigned long)err);
            journal("not saved: settings.json is not settings and could not be put aside (error " +
                    std::to_string((unsigned long)err) + ")");
            return false;
        }
        if (kept != FX_T("-")) {
            dil::log_info("filo", "settings.json put aside as %s", narrow(kept).c_str());
            journal("settings.json put aside as " + narrow(kept));
        }
        g_bad_file = false;
    }
    // Written beside and put in place, or over the old file when an editor
    // holds it (save_file): settings.json open in Zed refused every rename,
    // and every change -- the toolbar's arrangement -- was lost at exit.
    unsigned long err = 0;
    if (!save_file(file(), text, &err)) {
        dil::log_info("filo", "settings not saved: settings.json could not be written (error %lu)", err);
        // Said once until a save works again: it is retried every 3 s.
        // (An unknown error is kept as 1: compared as 0 against that 1, it was said again at every retry.)
        const unsigned long kept_err = err ? err : 1;
        if (kept_err != g_save_err)
            journal("not saved: settings.json could not be written (error " + std::to_string(err) + "), retried every 3 s");
        g_save_err = kept_err;
        return false;
    }
    if (g_save_err)
        journal("saved again");
    g_save_err = 0;
    g_dirty.clear();
    g_file_time = file_time();
    return true;
}

// Written now; a save that failed is tried again every few seconds, and the
// changes stay in g_dirty meanwhile (a read of the file keeps them).
void changed(const std::string& key);

void save_now()
{
    g_save.cancel();
    // Never read yet (busy at start): read first, so what is on disk stays
    // under the changes made since (g_dirty); still busy, tried again later.
    if (!g_read_once) {
        if (read_file())
            changed(std::string());
        if (!g_read_once) {
            g_save = dil::after(3000, [] { save_now(); });
            return;
        }
    } else {
        // Changed since it was last read (a hand edit saved less than the
        // watch's two seconds ago): read first, so the edit stays under the
        // changes made here -- the whole file was written from the values in
        // use, and the edit was lost. (Busy: written anyway, as before.)
        const int64_t t = file_time();
        if (t != 0 && t != g_file_time && read_file())
            changed(std::string());
    }
    if (!write_file())
        g_save = dil::after(3000, [] { save_now(); });
}

void save_soon()
{
    g_save.cancel();
    g_save = dil::after(400, [] { save_now(); });
}

// ---- the window's list ---------------------------------------------------------

bool holds(const char* text, const std::string& lower_needle)
{
    std::string t = text;
    for (char& c : t)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return t.find(lower_needle) != std::string::npos;
}

// The search names a page ("keys", "comm"): the start of its name, three
// letters at least. As any part of it, "e", "s" or "and" listed every action
// or every command.
bool names_page(const char* page, const std::string& lower_needle)
{
    const size_t n = lower_needle.size();
    return n >= 3 && strncmp(page, lower_needle.c_str(), n) == 0 && strlen(page) >= n;
}

// A hint as it is read: this system's words (os::worded), and for
// "{keys:find}" the keys that action has now, as the Keys page shows them
// ("Ctrl+F or F3"; a Mac's signs). The hints named the default keys as
// letters: wrong once a key was changed, and never a Mac's.
std::string hint_of(const Def& d)
{
    std::string text = os::worded(d.hint);
    const char  mark[] = "{keys:";
    for (size_t at = 0; (at = text.find(mark, at)) != std::string::npos;) {
        const size_t end = text.find('}', at);
        if (end == std::string::npos)
            break;
        const std::string id = text.substr(at + sizeof mark - 1, end - at - (sizeof mark - 1));
        std::string       said;
        for (const std::string& k : keys::of(id))
            said += (said.empty() ? "" : " or ") + keys::shown(k);
        if (said.empty())
            said = "the key given to \"" + keys::label_of(id) + "\" on the Keys page";
        text.replace(at, end - at + 1, said);
        at += said.size();
    }
    return text;
}

ui::SettingRow row_of(const Def& d, bool with_category)
{
    ui::SettingRow r;
    r.key   = d.key;
    // (The texts name this system's things by src/os.h's words: "{bin}".)
    r.label = os::worded(d.label);
    r.hint  = with_category ? std::string(d.category) + "  -  " + hint_of(d) : hint_of(d);
    r.kind  = (int)d.kind;
    if (d.kind == Text)
        r.text = g_texts[d.key];
    else {
        r.num = g_ints[d.key];
        r.on  = r.num != 0;
    }
    r.min = d.min;
    r.max = d.max;
    r.sub = d.parent != nullptr;
    if (d.palette)
        r.palette = d.palette;
    r.autoable = d.autoable;
    if (d.lead)
        r.paletteLead = split(d.lead);
    if (d.colors)
        r.paletteColors = split(d.colors);
    r.themeFirst = d.theme;
    r.tenths     = d.tenths;
    // The texts picked rather than typed: a Browse button beside the field.
    if (strcmp(d.key, "start.custom") == 0)
        r.browse = 1;   // a folder
#ifndef __APPLE__   // (a Mac's is typed: src/posix/commands_posix.cpp pick())
    else if (strcmp(d.key, "ui.fontOther") == 0)
        r.browse = 2;   // a font
#endif
    if (d.kind == Choice)
        r.choices = split(os::worded(d.text).c_str());
    // Start folder's last choice, Overview, only while Overview is on; set to
    // it meanwhile, the home folder is what starts (default_folder()) and shows.
    // When Filo starts' last choice, the loaded session, only while Sessions are
    // on; set to it meanwhile, one window at the Start folder starts and shows.
    if (strcmp(d.key, "start.windows") == 0 && g_ints["sessions.enabled"] == 0) {
        r.choices.pop_back();
        if (r.num >= (int)r.choices.size()) {
            r.num = 0;
            r.on  = false;
        }
    }
    if (strcmp(d.key, "start.from") == 0 && g_ints["tree.overview"] == 0) {
        r.choices.pop_back();
        if (r.num >= (int)r.choices.size()) {
            r.num = 0;
            r.on  = false;
        }
    }
    return r;
}

// Whether a setting is offered on this system: one that only makes sense with
// something the system has (src/os.h Caps) is left out of the window without
// it -- not greyed, and a search does not find it. Its value stays what the
// file says: the code that reads it asks the capability too.
bool offered(const Def& d)
{
    static const struct
    {
        const char* key;
        bool os::Caps::* cap;
    } kNeeds[] = {
        // The system's own copy engine behind Filo's, its progress window and its dialogs.
        { "ops.engine", &os::Caps::shellEngine },
        { "ops.progress", &os::Caps::shellEngine },
        { "ops.conflicts", &os::Caps::shellEngine },
        // Deleted items kept to be put back.
        { "ops.recycle", &os::Caps::trash },
        { "ops.confirmDelete", &os::Caps::trash },
        // Phones and cameras.
        { "tree.devices", &os::Caps::devices },
        { "view.deviceThumbnails", &os::Caps::devices },
        // The places only the system's shell shows.
        { "tree.places", &os::Caps::shellPlaces },
        // The taskbar button's own menu.
        { "ui.jumpList", &os::Caps::jumpList },
        // Choices only one system gives.
        { "ui.textRender", &os::Caps::textRender },
        { "watch.mode", &os::Caps::watchModes },
        // This computer's own code page against the zip format's.
        { "ops.zipLegacyNames", &os::Caps::codePages },
        // Items that are the system's own.
        { "list.showSystem", &os::Caps::systemItems },
    };
    for (const auto& n : kNeeds)
        if (strcmp(d.key, n.key) == 0)
            return os::caps().*n.cap;
    return true;
}

void refresh_rows()
{
    std::string needle = g_search;
    for (char& c : needle)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    std::vector<ui::SettingRow> rows;
    for (const Def& d : kDefs) {
        if (!*d.category)   // kept, never listed
            continue;
        if (!offered(d))    // nothing of the kind on this system
            continue;
        // One that depends on a switch shows while it is on (a search finds it either way).
        if (needle.empty() && d.parent && g_ints[d.parent] == 0)
            continue;
        // General's When Filo starts only while Sessions are off (on, the Sessions page's is).
        if (needle.empty() && strcmp(d.key, "start.windows") == 0 && g_ints["sessions.enabled"] != 0)
            continue;
        if (needle.empty() ? g_category == d.category
                           : holds(os::worded(d.label).c_str(), needle) || holds(hint_of(d).c_str(), needle) || holds(d.category, needle))
            rows.push_back(row_of(d, !needle.empty()));
    }
    // A search finds the Keys page's actions and the user's commands too (it
    // said "No setting matches" for "copy"): each a row (kind 5) whose Show
    // button opens its page. `text` is the page's name.
    if (!needle.empty()) {
        for (const keys::Action& a : keys::actions())
            if (holds(a.label.c_str(), needle) || holds(a.keys.c_str(), needle) || names_page("keys", needle)) {
                ui::SettingRow r;
                r.key   = "keys:" + a.id;
                r.label = a.label;
                r.hint  = "Keys  -  " + (a.keys.empty() ? std::string("no key") : keys::shown(a.keys));
                r.kind  = 5;
                r.text  = "Keys";
                rows.push_back(r);
            }
        const std::vector<std::string> names = commands::names();
        for (size_t i = 0; i < names.size(); ++i)
            if (!names[i].empty() && (holds(names[i].c_str(), needle) || names_page("commands", needle))) {
                ui::SettingRow r;
                r.key   = "command:" + std::to_string(i);
                r.label = names[i];
                r.hint  = "Commands  -  your command";
                r.kind  = 5;
                r.text  = "Commands";
                rows.push_back(r);
            }
        // The Menus page: what it is about.
        // (What is typed as part of those words, three letters at least, as
        // names_page: "e", "t" or "on" listed this row too.)
        if (names_page("menus", needle) ||
            (needle.size() >= 3 &&
             (holds("context menu", needle) || holds("popup menu", needle) || holds("right-click menu", needle)))) {
            ui::SettingRow r;
            r.key   = "menus:";
            r.label = "Context menus";
            r.hint  = "Menus  -  the items menu and the folder menu, arranged";
            r.kind  = 5;
            r.text  = "Menus";
            rows.push_back(r);
        }
        // The Permissions page: the same way.
        if (names_page("permissions", needle) ||
            (needle.size() >= 3 && (holds("full disk access", needle) || holds("privacy", needle) || holds("administrator rights", needle)))) {
            ui::SettingRow r;
            r.key   = "permissions:";
            r.label = "Permissions";
            r.hint  = "Permissions  -  what Filo needs the system's leave for, and asking for it";
            r.kind  = 5;
            r.text  = "Permissions";
            rows.push_back(r);
        }
    }
    // Only what changed is said, so a field being typed in keeps its cursor and
    // the page keeps its scroll: the settings the old and new lists start and
    // end with (by key) stay, and only those between go or come -- a switch's
    // sub-settings shown or hidden under it. Another page, or another search,
    // shares neither end: replaced whole, the page back at its top.
    const std::vector<ui::SettingRow>& old = g_rows.rows();
    size_t head = 0;
    while (head < rows.size() && head < old.size() && rows[head].key == old[head].key)
        ++head;
    size_t tail = 0;
    while (tail < rows.size() - head && tail < old.size() - head &&
           rows[rows.size() - 1 - tail].key == old[old.size() - 1 - tail].key)
        ++tail;
    if (head + tail == 0 && !(rows.empty() && old.empty())) {
        g_rows.assign(std::move(rows));
        return;
    }
    const size_t gone = old.size() - head - tail;
    if (gone > 0)
        g_rows.remove((int)head, (int)gone);
    for (size_t k = head; k < rows.size() - tail; ++k)
        g_rows.insert((int)k, rows[k]);
    for (size_t k = 0; k < rows.size(); ++k)
        if (!(rows[k] == g_rows.rows()[k]))
            g_rows.set((int)k, rows[k]);
}

void changed(const std::string& key)
{
    refresh_rows();
    if (g_changed)
        g_changed(key);
}

} // namespace

fx::PathStr folder() { return folder_now(); }

bool was_read() { return g_read_once; }

void keys_changed()
{
    if (!g_ints.empty())   // (before load(): nothing to show yet)
        refresh_rows();
}

void load()
{
    folder_now();
    journal("---- Filo started: " + pid_text() + ", exe " + narrow(exe_path()) + ", settings in " + narrow(g_folder));
    defaults();
    read_file();
    refresh_rows();
    // Edited by hand while Filo runs: read again. One stat every two seconds.
    // (g_file_time 0: the last read found the file busy, and it is tried again.)
    g_watch = dil::every(2000, [] {
        const int64_t t = file_time();
        if (t != 0 && t != g_file_time && read_file())
            changed(std::string());
    });
}

void flush()
{
    if (!g_dirty.empty())
        save_now();
}

bool b(const char* key) { return i(key) != 0; }

int i(const char* key)
{
    const auto it = g_ints.find(key);
    return it == g_ints.end() ? 0 : it->second;
}

double f(const char* key)
{
    const Def* d = def_of(key);
    const int  v = i(key);
    return d && d->tenths ? v / 10.0 : (double)v;
}

std::string tenths_text(int v)
{
    char buf[32];
    snprintf(buf, sizeof buf, "%s%d.%d", v < 0 ? "-" : "", std::abs(v) / 10, std::abs(v) % 10);
    return buf;
}

int parse_tenths(const std::string& text)
{
    // "16", "16.5", "16,5" (a comma for the decimal, as many keyboards
    // write it), spaces round it; a second decimal is rounded. Anything
    // else: the lowest int, which the SpinBox takes as no number.
    const int none = std::numeric_limits<int>::min();
    size_t    a = 0, b = text.size();
    while (a < b && text[a] == ' ')
        ++a;
    while (b > a && text[b - 1] == ' ')
        --b;
    std::string t = text.substr(a, b - a);
    for (char& c : t)
        if (c == ',')
            c = '.';
    if (t.empty() || t == "." || t == "-" || t == "+")
        return none;
    bool dot = false;
    for (size_t k = 0; k < t.size(); ++k) {
        const char c = t[k];
        if (c == '.' && !dot)
            dot = true;
        else if (!(c >= '0' && c <= '9') && !(k == 0 && (c == '-' || c == '+')))
            return none;
    }
    const double v = strtod(t.c_str(), nullptr) * 10.0;
    if (!std::isfinite(v))
        return none;
    if (v >= 2e9)
        return std::numeric_limits<int>::max();
    if (v <= -2e9)
        return none + 1;
    return (int)std::lround(v);
}

std::string s(const char* key)
{
    const auto it = g_texts.find(key);
    return it == g_texts.end() ? std::string() : it->second;
}

void set_int(const std::string& key_given, int v, const std::string& why)
{
    // (A copy: the key may be a settings row's own text, and what a change
    // sets off can make the rows again while the key is still being read.)
    const std::string key = key_given;
    const Def* d = def_of(key.c_str());
    if (!d || d->kind == Text)
        return;
    const int asked = v;
    v = clamp(*d, v);
    if (g_ints[key] == v)
        return;
    // (A value out of range is said too: a choice's -1 lands on its default.)
    journal(key + ": " + value_text(*d, g_ints[key], std::string()) + " -> " + value_text(*d, v, std::string()) +
            (asked != v ? " (asked " + std::to_string(asked) + ")" : std::string()) + "  [" +
            (why.empty() ? std::string("?") : why) + "]");
    g_ints[key] = v;
    g_dirty.insert(key);
    save_soon();
    changed(key);
}

void set_bool(const std::string& key, bool v, const std::string& why) { set_int(key, v ? 1 : 0, why); }

void set_text(const std::string& key_given, const std::string& v_given, const std::string& why)
{
    const std::string key = key_given, v = v_given;   // (copies: see set_int())
    const Def* d = def_of(key.c_str());
    if (!d || d->kind != Text || g_texts[key] == v)
        return;
    journal(key + ": " + value_text(*d, 0, g_texts[key]) + " -> " + value_text(*d, 0, v) + "  [" +
            (why.empty() ? std::string("?") : why) + "]");
    g_texts[key] = v;
    g_dirty.insert(key);
    save_soon();
    changed(key);
}

void reset_all()
{
    // What is kept but never listed (the bar's order, the menus' and what was
    // added to them once) is not a setting to reset. The switches among them
    // too: only the texts were kept, so the menus' "added once" marks went
    // back to off, and the next start put into a saved menu the entries its
    // owner had taken out of it (menus::migrate()).
    Texts kept;
    Ints  kept_ints;
    for (const Def& d : kDefs)
        if (!*d.category) {
            if (d.kind == Text)
                kept[d.key] = g_texts[d.key];
            else
                kept_ints[d.key] = g_ints[d.key];
        }
    const Ints  was_i = g_ints;
    const Texts was_t = g_texts;
    journal("Reset every setting");
    defaults();
    for (const auto& k : kept)
        g_texts[k.first] = k.second;
    for (const auto& k : kept_ints)
        g_ints[k.first] = k.second;
    journal_diff(was_i, was_t, g_ints, g_texts, "reset");
    for (const Def& d : kDefs)
        g_dirty.insert(d.key);
    save_soon();
    changed(std::string());
}

void on_change(std::function<void(const std::string& key)> fn) { g_changed = std::move(fn); }

dil::Model<ui::SettingRow>* rows() { return &g_rows; }

std::vector<std::string> categories()
{
    std::vector<std::string> out;
    for (const Def& d : kDefs)
        if (*d.category && (out.empty() || out.back() != d.category))
            out.push_back(d.category);
    out.push_back("Keys");       // a page of its own: Filo's actions and their keys (src/keys.h)
    out.push_back("Commands");   // a page of its own in the settings window (src/commands.h)
    out.push_back("Menus");      // a page of its own: the two context menus arranged (src/menuorder.h)
    out.push_back("Permissions");   // a page of its own: what the system must allow, and asking for it (src/perms.h)
    out.push_back("Reset");      // a page of its own: every setting back to the start (it was a button under
                                 // the categories, which read as resetting the page in view)
    out.push_back("About");      // a page of its own: version, where things are kept, licences (src/about.h)
    return out;
}

void show_category(const std::string& name)
{
    g_category = name;
    refresh_rows();
}

void search(const std::string& text)
{
    g_search = text;
    refresh_rows();
}

} // namespace cfg
} // namespace fx
