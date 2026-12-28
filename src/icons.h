// The system's own icons for the list and the tree, as pictures an Image
// names: "image://fxicon/<n>". A kind of file has one icon, asked for by its
// extension alone (the file is never touched); a program, a shortcut or
// anything in a shell folder has its own, read from the item when its row
// comes into view, on DIL's picture worker.
#pragma once

#include "src/os.h"

#include <cstdint>
#include <string>

namespace fx {
namespace icons {

// Once, at start: registers the picture provider.
void start();

// The picture's source for a kind of file: by extension (".png"; "" for none), or a folder.
std::string for_type(const fx::Char* ext, int len, bool folder);

// ...and for one item, by its path (a file's, or a shell item's parsing name).
// `stamp`: the item's date, where the caller has it. On macOS an item with another date is
// another picture, so an application replaced at its path shows its new icon; elsewhere unused.
std::string for_item(const fx::PathStr& path, uint64_t stamp = 0);

// The picture for the Icons view: the item's thumbnail as Windows makes it (a
// picture, a video frame, a document's first page), or with `thumbnail` false,
// or where it has none, its icon -- at whatever size the Image asks for.
// `stamp`: something that changes when the file does (its date and size), so a
// picture written over shows its new thumbnail, not the one kept for its path.
std::string for_thumb(const fx::PathStr& path, bool thumbnail, uint64_t stamp);

// Whether files of this extension each have an icon of their own (.exe, .lnk, .ico...;
// and, on every system, the other systems' programs: src/appicons.h). `len` 0: a
// name with no extension.
bool own_icon(const fx::Char* ext, int len);

// Whether a folder (FILE_ATTRIBUTE_* `attrs`) may have a look of its own: one
// with a desktop.ini is read-only or system (Downloads, Music, one given an icon).
bool own_folder_icon(uint32_t attrs);

} // namespace icons
} // namespace fx
