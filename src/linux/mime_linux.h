// The desktop's kinds of files (the shared MIME database: share/mime under
// the XDG data folders): which kind a name is, what a kind is called in the
// user's language, and which pictures of an icon theme stand for it. A file
// is never opened for it: the name alone says. Read once, on whichever thread
// asks first; any thread after that.
#pragma once

#include <string>
#include <vector>

namespace fx {
namespace mime {

// The kind of a file by its extension as Filo keeps one (".png", from the
// name's last dot, in lower case); "" when no kind has it.
std::string of_ext(const std::string& ext);

// ...and by its whole name ("Makefile", "notes.tar.gz"): a name of its own
// first, then the longest ending. "" when none has it.
std::string of_name(const std::string& name);

// What the kind is called ("PNG image"), in the user's language where the
// database has it; "" when it says nothing of the kind.
std::string comment(const std::string& type);

// The icon names that stand for a kind, the nearest first: its own, the
// kind's written as a name ("image-png"), the general one ("image-x-generic").
void icon_names(const std::string& type, std::vector<std::string>& out);

// The XDG data folders, the user's own first ("~/.local/share", then
// "/usr/local/share", "/usr/share").
const std::vector<std::string>& data_dirs();

} // namespace mime
} // namespace fx
