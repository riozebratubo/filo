# Review round 2, item 15 (2026-12-28): src/linux/bin_linux.cpp was the one
# file that used the C++ streams (<fstream>, <sstream>): read by the system's
# own calls instead, so the streams are not linked for it. The edit's record.
# Run from the filo folder.
import io

path = 'src/linux/bin_linux.cpp'
s = io.open(path, encoding='utf-8', newline='').read()

def rep(a, b):
    global s
    a = a.replace('\n', '\r\n')
    b = b.replace('\n', '\r\n')
    assert s.count(a) == 1, (s.count(a), a[:70])
    s = s.replace(a, b)

rep('''#include <fstream>
#include <mutex>
#include <sstream>
''', '''#include <mutex>
''')

rep('''PathStr info_of(const PathStr& entry)''', '''// A small file's text, read to its end (a /proc file says its size is 0, so
// not by its size). Empty when it cannot be opened.
std::string text_of(const PathStr& path)
{
    std::string text;
    const int   fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return text;
    char buf[16384];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0 || text.size() > (16u << 20))
            break;
        text.append(buf, (size_t)n);
    }
    ::close(fd);
    return text;
}

// `text`'s lines, one after another: fn(line) -- false ends it.
template <class F>
void each_line(const std::string& text, F&& fn)
{
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\\n', at);
        if (end == std::string::npos)
            end = text.size();
        if (!fn(text.substr(at, end - at)))
            return;
        at = end + 1;
    }
}

PathStr info_of(const PathStr& entry)''')

rep('''    std::ifstream in(info);
    std::string   line;
    while (std::getline(in, line)) {
        if (line.compare(0, 5, "Path=") != 0)
            continue;
        while (!line.empty() && (line.back() == '\\r' || line.back() == ' '))
            line.pop_back();
        PathStr path = decoded(line.substr(5));
        if (path.empty())
            return PathStr();
        if (path[0] == '/')
            return path;
        const PathStr top = top_of(trash);
        return top.empty() ? PathStr() : join(top, path);
    }
    return PathStr();
}
''', '''    PathStr out;
    each_line(text_of(info), [&](std::string line) {
        if (line.compare(0, 5, "Path=") != 0)
            return true;
        while (!line.empty() && (line.back() == '\\r' || line.back() == ' '))
            line.pop_back();
        const PathStr path = decoded(line.substr(5));
        if (!path.empty() && path[0] == '/')
            out = path;
        else if (!path.empty()) {
            const PathStr top = top_of(trash);
            if (!top.empty())
                out = join(top, path);
        }
        return false;
    });
    return out;
}
''')

rep('''    std::ifstream mounts("/proc/self/mountinfo");
    std::string   line;
    while (std::getline(mounts, line)) {
        std::istringstream       in(line);
        std::vector<std::string> f;
        std::string              word;
        while (in >> word)
            f.push_back(word);
        size_t dash = 6;
        while (dash < f.size() && f[dash] != "-")
            ++dash;
        if (f.size() < 7 || dash + 1 >= f.size())
            continue;
        bool skip = false;
        for (const char* t : kNot)
            skip = skip || f[dash + 1] == t;
        if (skip)
            continue;
''', '''    each_line(text_of("/proc/self/mountinfo"), [&](const std::string& line) {
        std::vector<std::string> f;
        for (size_t i = 0; i < line.size();) {
            while (i < line.size() && (line[i] == ' ' || line[i] == '\\t'))
                ++i;
            size_t e = i;
            while (e < line.size() && line[e] != ' ' && line[e] != '\\t')
                ++e;
            if (e > i)
                f.push_back(line.substr(i, e - i));
            i = e;
        }
        size_t dash = 6;
        while (dash < f.size() && f[dash] != "-")
            ++dash;
        if (f.size() < 7 || dash + 1 >= f.size())
            return true;
        bool skip = false;
        for (const char* t : kNot)
            skip = skip || f[dash + 1] == t;
        if (skip)
            return true;
''')

rep('''        if (!had)
            out.push_back(at);
    }
    return out;
}

// (For trash_for(): the list read again when three seconds have passed.''', '''        if (!had)
            out.push_back(at);
        return true;
    });
    return out;
}

// (For trash_for(): the list read again when three seconds have passed.''')
io.open(path, 'w', encoding='utf-8', newline='').write(s)
print('ok')
