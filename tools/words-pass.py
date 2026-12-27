"""The edit that put this system's words into the shared texts (M7: src/os.h Words), kept as
its record. Each text is replaced once, where it is; the script stops, having written
nothing, when a text is not there the number of times it was. Run from the repository's top:

    python tools/words-pass.py
"""
import io

W = 'os::worded('
EDITS = {
    'src/bridge.cpp': [
        ('note(pane, "Not everything could be deleted from the Recycle Bin (in use, or no access)", 6000);',
         'note(pane, ' + W + '"Not everything could be deleted from the {bin} (in use, or no access)"), 6000);'),
        ('note(pane, from_bin ? "Items in the Recycle Bin are not copied or moved: restore them first"',
         'note(pane, ' + W + 'from_bin ? "Items in the {bin} are not copied or moved: restore them first"'),
        (': "Nothing is copied or moved into the Recycle Bin: delete it instead", 5000);',
         ': "Nothing is copied or moved into the {bin}: delete it instead"), 5000);'),
        ('" left in the Recycle Bin: where it was deleted from is not known",',
         W + '" left in the {bin}: where it was deleted from is not known"),'),
        ('note(pane, "The Recycle Bin could not be emptied completely (an item in use, or no access)", 6000);',
         'note(pane, ' + W + '"The {bin} could not be emptied completely (an item in use, or no access)"), 6000);'),
        ('note(pane, "Nothing in the Recycle Bin is changed: restore it first", 4000);',
         'note(pane, ' + W + '"Nothing in the {bin} is changed: restore it first"), 4000);'),
    ],
    'src/jobs.cpp': [
        ('"Moving " + count_text(n, first) + " to the Recycle Bin";',
         '"Moving " + count_text(n, first) + " to the " + os::words().bin;'),
        ('"Restoring " + count_text(n, first) + " from the Recycle Bin"; break;',
         '"Restoring " + count_text(n, first) + " from the " + os::words().bin; break;'),
    ],
    'src/commands.cpp': [
        ('"\\" is not on in the Recycle Bin (Settings, Commands)"',
         W + '"\\" is not on in the {bin} (Settings, Commands)")'),
        ('" items make a command line longer than Windows takes. Select fewer, or set the "\n'
         '                                   "command to start once for each item.",',
         W + '" items make a command line longer than {system} takes. Select fewer, or set the "\n'
         '                                              "command to start once for each item."),'),
    ],
    'src/menuorder.cpp': [
        ('{ "emptyBin",      "Empty Recycle Bin",    nullptr,', '{ "emptyBin",      "Empty {bin}",          nullptr,'),
        ('return d.text ? std::string(d.text) : keys::label_of(d.key);',
         'return d.text ? os::worded(d.text) : keys::label_of(d.key);'),
        ('    if (d.rule & RBinTop)\n        return "only in the Recycle Bin";\n    if (d.rule & RBin)\n        return "only in the Recycle Bin";',
         '    if (d.rule & RBinTop)\n        return os::worded("only in the {bin}");\n    if (d.rule & RBin)\n        return os::worded("only in the {bin}");'),
    ],
    'src/batch.cpp': [
        ('why = "not a name Windows takes";', 'why = os::worded("not a name {system} takes");'),
    ],
    'src/about.cpp': [
        ('line + "\\nA fast, lean file explorer for Windows"', 'line + os::worded("\\nA fast, lean file explorer for {system}")'),
    ],
    'src/config.cpp': [
        ('|The folder below|This PC (drive tiles)" },', '|The folder below|{computer} ({drive} tiles)" },'),
        ('Follow Windows: as many rows as Windows\' mouse settings say (\\"lines to scroll at a time\\"; a page when set to one screen), as Explorer does.',
         'Follow {system}: as many rows as {system\'s} mouse settings say (\\"lines to scroll at a time\\"; a page when set to one screen), as {files} does.'),
        ('"Follow Windows|1x|1.5x|2x|3x|4x" },', '"Follow {system}|1x|1.5x|2x|3x|4x" },'),
        ('"Light, dark, or whatever Windows is set to.", Choice, 0, 0, 0, "As Windows|Light|Dark" },',
         '"Light, dark, or whatever {system} is set to.", Choice, 0, 0, 0, "As {system}|Light|Dark" },'),
        ('"As Windows|Blue|Teal|', '"As {system}|Blue|Teal|'),
        ('"Windows\' own icon for each kind of file,', '"{system\'s} own icon for each kind of file,'),
        ('"Windows icons|Plain glyphs" },', '"{system} icons|Plain glyphs" },'),
        ('|As Windows writes short dates" },', '|As {system} writes short dates" },'),
        ('"In the Icons view: Windows\' own thumbnails', '"In the Icons view: {system\'s} own thumbnails'),
        ('"This PC section", "The drives, each opening to its folders."', '"{computer} section", "The {drives}, each opening to its folders."'),
        ('"This PC drive tiles", "A \\"This PC\\" row first in the This PC section: every drive and how full it is, as tiles in the file list. Up from a drive goes there',
         '"{computer} {drive} tiles", "A \\"{computer}\\" row first in the {computer} section: every {drive} and how full it is, as tiles in the file list. Up from a {drive} goes there'),
        ('"Ask before moving to the Recycle Bin", "Filo asks before Delete moves the selected items to the Recycle Bin."',
         '"Ask before moving to the {bin}", "Filo asks before Delete moves the selected items to the {bin}."'),
        ('are deleted without the Recycle Bin (Shift+Delete)."', 'are deleted without the {bin} (Shift+Delete)."'),
        ('"Delete moves to the Recycle Bin",', '"Delete moves to the {bin}",'),
        # ...and where the table's texts are read.
        ('    r.label = d.label;\n    r.hint  = with_category ? std::string(d.category) + "  -  " + d.hint : std::string(d.hint);',
         '    // (The texts name this system\'s things by src/os.h\'s words: "{bin}".)\n'
         '    r.label = os::worded(d.label);\n    r.hint  = with_category ? std::string(d.category) + "  -  " + os::worded(d.hint) : os::worded(d.hint);'),
        ('        r.choices = split(d.text);', '        r.choices = split(os::worded(d.text));'),
        ('        const std::vector<std::string> names = split(d.text);', '        const std::vector<std::string> names = split(os::worded(d.text));'),
        (': holds(d.label, needle) || holds(d.hint, needle) || holds(d.category, needle))',
         ': holds(os::worded(d.label).c_str(), needle) || holds(os::worded(d.hint).c_str(), needle) || holds(d.category, needle))'),
    ],
}

done = {}
for path, pairs in EDITS.items():
    s = io.open(path, encoding='utf-8', newline='').read()
    crlf = '\r\n' in s
    if crlf:
        s = s.replace('\r\n', '\n')
    for old, new in pairs:
        if s.count(old) != 1:
            raise SystemExit('%s: %d of %r' % (path, s.count(old), old[:70]))
        s = s.replace(old, new)
    done[path] = s.replace('\n', '\r\n') if crlf else s
for path, s in done.items():
    io.open(path, 'w', encoding='utf-8', newline='').write(s)
    print('written', path)
