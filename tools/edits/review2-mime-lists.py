# Review round 2, item 16 (2026-12-28): the lists of programs (mimeapps.list,
# mimeinfo.cache) are parsed once for a file as it is, and a kind's line looked
# up -- not gone through line by line for every kind an item is, at every menu.
# The edit's record. Run from the filo folder.
import io

path = 'src/linux/apps_linux.cpp'
s = io.open(path, encoding='utf-8', newline='').read()

def rep(a, b):
    global s
    a = a.replace('\n', '\r\n')
    b = b.replace('\n', '\r\n')
    assert s.count(a) == 1, (s.count(a), a[:70])
    s = s.replace(a, b)

rep('''// The desktops this session is ("ubuntu:GNOME"), as written and in lower case.
''', '''// One value of a list of programs (a mimeapps.list, a mimeinfo.cache): `key`'s
// in `section`. The file is parsed once for the file as it is (its date and
// size) and the value looked up: a menu opened on an item asks every such file
// for each kind the item is, on the frame thread, and each asking went through
// the whole file line by line -- a mimeinfo.cache is thousands of lines. (A
// key written twice: the last one, as the files' own readers take it.)
bool ini_value(const std::string& path, const char* section, const std::string& key, std::string& value)
{
    struct Parsed
    {
        int64_t                                      mtime = 0, size = -1;
        std::unordered_map<std::string, std::string> by;   // "section\\nkey" -> value
    };
    static std::mutex                    m;
    static std::map<std::string, Parsed> files;
    struct stat                          st;
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    const int64_t               mtime = (int64_t)st.st_mtim.tv_sec * 1000000000LL + (int64_t)st.st_mtim.tv_nsec;
    std::lock_guard<std::mutex> g(m);
    Parsed&                     p = files[path];
    if (p.size != (int64_t)st.st_size || p.mtime != mtime) {
        p.by.clear();
        p.mtime = mtime;
        p.size  = (int64_t)st.st_size;
        std::string text;
        if (os::read_file(path, text, 16 << 20)) {
            std::string at_section;
            size_t      at = 0;
            while (at < text.size()) {
                size_t end = text.find('\\n', at);
                if (end == std::string::npos)
                    end = text.size();
                const std::string line = trimmed(text.substr(at, end - at));
                at                     = end + 1;
                if (line.empty() || line[0] == '#')
                    continue;
                if (line[0] == '[') {
                    const size_t close = line.find(']');
                    at_section         = line.substr(1, close == std::string::npos ? std::string::npos : close - 1);
                    continue;
                }
                const size_t eq = line.find('=');
                if (eq != std::string::npos)
                    p.by[at_section + "\\n" + trimmed(line.substr(0, eq))] = trimmed(line.substr(eq + 1));
            }
        }
    }
    const auto it = p.by.find(std::string(section) + "\\n" + key);
    if (it == p.by.end())
        return false;
    value = it->second;
    return true;
}

// The desktops this session is ("ubuntu:GNOME"), as written and in lower case.
''')

rep('''            std::string added, removed;
            each_ini(f, [&](const std::string& section, const std::string& key, const std::string& value) {
                if (key != type)
                    return;
                if (section == "Default Applications")
                    split(value, ';', defaults);
                else if (section == "Added Associations")
                    added = value;
                else if (section == "Removed Associations")
                    removed = value;
            });
''', '''            std::string added, removed, first_of;
            if (ini_value(f, "Default Applications", type, first_of))
                split(first_of, ';', defaults);
            ini_value(f, "Added Associations", type, added);
            ini_value(f, "Removed Associations", type, removed);
''')

rep('''            std::string cached;
            each_ini(p.dir + "/mimeinfo.cache", [&](const std::string& section, const std::string& key, const std::string& value) {
                if (section == "MIME Cache" && key == type)
                    cached = value;
            });
''', '''            std::string cached;
            ini_value(p.dir + "/mimeinfo.cache", "MIME Cache", type, cached);
''')

rep('''#include <mutex>
#include <thread>
#include <unordered_set>
''', '''#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
''')
io.open(path, 'w', encoding='utf-8', newline='').write(s)
print('ok')
