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

// ---- Filo's own command line (main.cpp) ---------------------------------------
//
// What one of its arguments is. Other: an option that is not Filo's -- DIL's
// own (--log, --hidden...) or the system's -- passed over without a word, as
// ever. Mistyped: not an option, but one edit from one of Filo's, dashes and
// case aside ("--allmin", "--mins", "--instance" with no name): `meant` is the
// option as it is written. It was passed over like the others, and the
// windows opened as if it had not been there.
enum class Arg { Path, Min, AllMin, Instance, End, Help, Version, Other, Mistyped };
struct Option
{
    Arg         kind  = Arg::Path;
    const char* meant = "";
};
Option option_of(const std::string& argument);

// What --help says (`version`: Filo's, on its first line).
std::string help_text(const std::string& version);

} // namespace cmdline
} // namespace fx
