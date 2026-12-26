"""Makes res/fonts/FiloIcons.ttf: the icons Filo's bars use off Windows.

On Windows the bars are drawn with the system's Segoe Fluent Icons, which may
not be given out with a program. This takes the same pictures from Fluent UI
System Icons (Microsoft, MIT License: res/fonts/FiloIcons-LICENSE.txt) and
puts each at the code point Segoe has it at, so the .dil files name one glyph
for every system and only the font's family differs.

    python tools/iconfont.py <FluentSystemIcons-Regular.ttf> <FluentSystemIcons-Regular.json>

Both files are in the fonts folder of github.com/microsoft/fluentui-system-icons.
`tools/glyphs.ps1` lists the glyphs the .dil files use: one that is not in
MAP below is said, and the font is not written.

Needs fontTools (pip install fonttools).
"""

import json
import pathlib
import re
import sys

from fontTools import subset
from fontTools.ttLib import TTFont

# Segoe's code point -> the Fluent icon drawn for it (ic_fluent_<name>_regular).
MAP = {
    0xE700: "navigation_20",            # the menu
    0xE70D: "chevron_down_20",
    0xE70E: "chevron_up_20",
    0xE70F: "edit_20",                  # Edit buttons
    0xE711: "dismiss_20",               # cancel, close
    0xE712: "more_horizontal_20",       # what the bar had no room for
    0xE713: "settings_20",
    0xE718: "pin_20",
    0xE71D: "apps_list_20",             # the list view
    0xE721: "search_20",
    0xE72A: "arrow_right_20",           # forward
    0xE72B: "arrow_left_20",            # back
    0xE72C: "arrow_clockwise_20",       # refresh
    0xE73E: "checkmark_20",
    0xE74A: "arrow_up_20",              # up a folder
    0xE74D: "delete_20",
    0xE74E: "save_20",
    0xE756: "window_console_20",        # a command
    0xE768: "play_20",
    0xE769: "pause_20",
    0xE76B: "chevron_left_20",
    0xE76C: "chevron_right_20",
    0xE76F: "divider_tall_20",          # Insert divider
    0xE77A: "pin_off_20",               # unpin
    0xE77F: "clipboard_paste_20",
    0xE787: "calendar_ltr_20",
    0xE7A7: "arrow_undo_20",            # put back
    0xE7C3: "document_20",              # a new file
    0xE7E8: "power_20",                 # Exit Filo
    0xE894: "delete_dismiss_20",        # empty the bin
    0xE8A0: "panel_left_20",            # the tree
    0xE8AC: "rename_20",
    0xE8B7: "folder_20",
    0xE8C6: "cut_20",
    0xE8C8: "copy_20",
    0xE8CB: "arrow_sort_20",
    0xE8F4: "folder_add_20",            # a new folder
    0xE8FD: "text_bullet_list_ltr_20",  # the details view
    0xE945: "flash_20",                 # an action
    0xEDA2: "hard_drive_20",
    0xF0E2: "grid_20",                  # the icons view
}


def used_glyphs(ui: pathlib.Path) -> set:
    """The private-use code points the .dil files hold, written as themselves or as \\uXXXX."""
    found = set()
    for f in ui.glob("*.dil"):
        text = f.read_text(encoding="utf-8")
        found.update(ord(c) for c in re.findall("[\ue000-\uf8ff]", text))
        found.update(int(h, 16) for h in re.findall(r"\\u\{?([eEfF][0-9a-fA-F]{3})\}?", text))
    return found


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    root = pathlib.Path(__file__).resolve().parent.parent
    names = json.loads(pathlib.Path(sys.argv[2]).read_text(encoding="utf-8"))
    missing = sorted(used_glyphs(root / "ui") - set(MAP))
    if missing:
        print("in the .dil files and not in MAP: " + " ".join(f"U+{c:04X}" for c in missing))
        return 1
    source = {}
    for segoe, name in MAP.items():
        key = f"ic_fluent_{name}_regular"
        if key not in names:
            print(f"the font has no {key}")
            return 1
        source[segoe] = int(names[key])

    font = TTFont(sys.argv[1])
    options = subset.Options()
    options.layout_features = []
    options.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13]   # with the copyright and the licence
    options.notdef_outline = True
    options.glyph_names = False
    sub = subset.Subsetter(options)
    sub.populate(unicodes=list(source.values()))
    sub.subset(font)

    # Each picture at Segoe's code point, and nowhere else.
    best = font.getBestCmap()
    moved = {segoe: best[fluent] for segoe, fluent in source.items()}
    for table in font["cmap"].tables:
        table.cmap = dict(moved) if table.isUnicode() else {}
    for record in font["name"].names:
        if record.nameID in (1, 4, 6):
            record.string = "FiloIcons"
        elif record.nameID == 3:
            record.string = "FiloIcons: a subset of Fluent UI System Icons"

    out = root / "res" / "fonts"
    out.mkdir(parents=True, exist_ok=True)
    font.save(out / "FiloIcons.ttf")
    print(f"{len(moved)} glyphs -> {out / 'FiloIcons.ttf'} ({(out / 'FiloIcons.ttf').stat().st_size:,} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
