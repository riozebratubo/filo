// The places to browse from on Linux (src/places.h): the user's own folder,
// the tree's root, the volumes mounted beside it (a stick, another disk, a
// share) as src/bridge_os.h's roots() finds them, and then the folders the
// user has bookmarked in the desktop's own file manager -- GNOME's and its
// kin's list (GTK's "bookmarks" file) or, in a KDE session, Dolphin's places
// (user-places.xbel). (Desktop, Documents and their like are the first pins:
// src/session.cpp.)
//
// A bookmark is taken as it is written: nothing asks the disk whether its
// folder is there (one on a share that does not answer would hold the
// caller), so one whose folder is gone is a row that opens on nothing, as it
// is in the file manager it came from. Only folders of this computer's own
// tree are taken (a "file://" address): one that names a server ("sftp://",
// "smb://") is the desktop's own to open.
#include "src/places.h"

#include "src/bridge_os.h"

#include <cstdlib>
#include <cstring>

namespace fx {
namespace bridge {
namespace sys {
PathStr volume_name(const PathStr& root);   // src/linux/bridge_linux.cpp: a root's name for the lists
}
} // namespace bridge
namespace places {

namespace {

// The most bookmarks shown.
const size_t kMostBookmarks = 32;

struct Mark
{
    PathStr path, label;
};

int hex_of(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

// "file:///home/u/My%20files" -> "/home/u/My files"; "" for any other address.
PathStr path_of(const std::string& uri)
{
    if (uri.compare(0, 8, "file:///") != 0)
        return PathStr();
    PathStr out;
    for (size_t i = 7; i < uri.size(); ++i) {
        if (uri[i] == '%' && i + 2 < uri.size() && hex_of(uri[i + 1]) >= 0 && hex_of(uri[i + 2]) >= 0) {
            out += (char)(hex_of(uri[i + 1]) * 16 + hex_of(uri[i + 2]));
            i += 2;
        } else
            out += uri[i];
    }
    while (out.size() > 1 && out.back() == '/')
        out.pop_back();
    return out;
}

// "&amp;" and its four kin, as an XML file writes them.
std::string plain(const std::string& xml)
{
    static const char* const kFrom[] = { "&amp;", "&lt;", "&gt;", "&quot;", "&apos;" };
    static const char        kTo[]   = { '&', '<', '>', '"', '\'' };
    std::string              out;
    for (size_t i = 0; i < xml.size();) {
        bool was = false;
        for (int k = 0; k < 5 && !was; ++k) {
            const size_t n = strlen(kFrom[k]);
            if (xml.compare(i, n, kFrom[k]) == 0) {
                out += kTo[k];
                i += n;
                was = true;
            }
        }
        if (!was)
            out += xml[i++];
    }
    return out;
}

PathStr folder_from_env(const char* name, const PathStr& under_home)
{
    const char* at = ::getenv(name);
    if (at && at[0] == '/')
        return at;
    const PathStr home = os::known_folder(os::Folder::Home);
    return home.empty() ? PathStr() : home + under_home;
}

// GTK's: a line a bookmark, "address" or "address label".
void gtk_marks(std::vector<Mark>& out)
{
    const PathStr config = folder_from_env("XDG_CONFIG_HOME", "/.config");
    std::string   text;
    if (config.empty() || !os::read_file(config + "/gtk-3.0/bookmarks", text, 256 * 1024))
        return;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(at, end - at);
        at               = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        const size_t  space = line.find(' ');
        const PathStr path  = path_of(line.substr(0, space));
        if (path.empty())
            continue;
        out.push_back({ path, space == std::string::npos ? PathStr() : PathStr(line.substr(space + 1)) });
    }
}

// KDE's: <bookmark href="address"> <title>label</title> ... </bookmark>. The
// ones the desktop put there itself (Home, Root, Trash...: "isSystemItem")
// and the ones the user has hidden are left out.
void kde_marks(std::vector<Mark>& out)
{
    const PathStr data = folder_from_env("XDG_DATA_HOME", "/.local/share");
    std::string   text;
    if (data.empty() || !os::read_file(data + "/user-places.xbel", text, 1024 * 1024))
        return;
    for (size_t at = text.find("<bookmark "); at != std::string::npos; at = text.find("<bookmark ", at + 1)) {
        size_t end = text.find("</bookmark>", at);
        if (end == std::string::npos)
            end = text.size();
        const std::string one = text.substr(at, end - at);
        if (one.find("<isSystemItem>true</isSystemItem>") != std::string::npos ||
            one.find("<IsHidden>true</IsHidden>") != std::string::npos)
            continue;
        const size_t href = one.find("href=\"");
        if (href == std::string::npos)
            continue;
        const size_t  quote = one.find('"', href + 6);
        const PathStr path  = quote == std::string::npos ? PathStr() : path_of(plain(one.substr(href + 6, quote - href - 6)));
        if (path.empty())
            continue;
        PathStr      label;
        const size_t title = one.find("<title>");
        const size_t close = one.find("</title>");
        if (title != std::string::npos && close != std::string::npos && close > title)
            label = plain(one.substr(title + 7, close - title - 7));
        out.push_back({ path, label });
    }
}

} // namespace

const Char* heading() { return "Computer"; }

std::vector<Root> roots()
{
    std::vector<Root> out;
    auto leaf = [](const PathStr& p) { return p.substr(p.find_last_of('/') + 1); };
    auto add  = [&](const PathStr& path, const PathStr& label) {
        if (path.empty())
            return;
        for (const Root& r : out)
            if (r.path == path)
                return;
        out.push_back({ path, label });
    };
    add(os::known_folder(os::Folder::Home), "Home");
    for (const PathStr& v : bridge::sys::roots())
        add(v, bridge::sys::volume_name(v));
    // The desktop's bookmarks, each once and none that is a row already.
    std::vector<Mark> marks;
    const char* const desktop = ::getenv("XDG_CURRENT_DESKTOP");
    if (desktop && strstr(desktop, "KDE"))
        kde_marks(marks);
    else
        gtk_marks(marks);
    const size_t before = out.size();
    for (const Mark& m : marks) {
        if (out.size() - before >= kMostBookmarks)
            break;
        add(m.path, m.label.empty() ? (m.path == "/" ? PathStr("/") : leaf(m.path)) : m.label);
    }
    return out;
}

} // namespace places
} // namespace fx
