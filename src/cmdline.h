// A command's line (src/commands.h), as plain text work: its parameters
// written out with each placeholder's value, quoted where a program's reading
// of its command line would take a value apart, and a line parted into its
// arguments the same way back. Nothing of the app here: tests/cmdline_test.cpp.
#pragma once

#include "src/os.h"

#include <string>
#include <vector>

namespace fx {
namespace cmdline {

// `text` as it stands between two double quotes: a double quote in it escaped
// (\"), the backslashes right before it doubled. `closing`: the closing quote
// comes right after, so the backslashes at its end are doubled too.
PathStr escaped(const PathStr& text, bool closing);

// `path` as one argument: as it is, or in quotes when it needs them.
PathStr quoted(const PathStr& path);

// `text` with its placeholders written out ({items} {item} {folder} {name}
// {stem} {ext}). `items`: the paths of this start; `folder`: the folder shown.
PathStr expand(PathStr text, const std::vector<PathStr>& items, const PathStr& folder);

// A line as its arguments: parted at blanks, what is between double quotes
// kept whole (the quotes go), \" a quote, \\ before a quote a backslash.
// What quoted() and expand() write comes back as it was.
std::vector<std::string> arguments(const std::string& line);

} // namespace cmdline
} // namespace fx
