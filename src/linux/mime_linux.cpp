// The shared MIME database, read as its text files are written
// (shared-mime-info: globs2, icons, generic-icons, aliases, <kind>.xml).
#include "src/linux/mime_linux.h"

#include "src/os.h"

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace fx {
namespace mime {

namespace {

struct Glob
{
    std::string type;
    int         weight = 0;
};

struct Base
{
    std::vector<std::string>                     dirs;       // .../share/mime, the user's first
    std::unordered_map<std::string, Glob>        by_ext;     // ".png" (lower case), also ".tar.gz"
    std::unordered_map<std::string, Glob>        by_name;    // "makefile" (lower case)
    std::unordered_map<std::string, std::string> icons;      // a kind's own icon
    std::unordered_map<std::string, std::string> generic;    // ...and its general one
    std::unordered_map<std::string, std::string> aliases;
    std::unordered_map<std::string, std::string> comments;   // asked so far
    std::vector<std::string>                     langs;      // "pt-BR", "pt"
    size_t                                       longest_ext = 0;
};

std::once_flag g_once;
Base*          g_base = nullptr;
std::mutex     g_comments;

void lower(std::string& s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
}

// Each line of a text file of the database.
template <class F>
void each_line(const std::string& path, F&& fn)
{
    std::string text;
    if (!os::read_file(path, text, 8 << 20))
        return;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        if (end > at && text[at] != '#')
            fn(text.substr(at, end - at));
        at = end + 1;
    }
}

// "type:name" lines (icons, generic-icons) and "type type" ones (aliases).
void read_pairs(const std::string& path, char sep, std::unordered_map<std::string, std::string>& into)
{
    each_line(path, [&](const std::string& line) {
        const size_t s = line.find(sep);
        if (s != std::string::npos && s > 0 && s + 1 < line.size())
            into.emplace(line.substr(0, s), line.substr(s + 1));   // (the first folder's word stays)
    });
}

bool plain(const std::string& s)
{
    return s.find_first_of("*?[") == std::string::npos;
}

void read_globs(const std::string& path, Base& b)
{
    each_line(path, [&](const std::string& line) {
        // weight:type:pattern[:flags]
        const size_t a = line.find(':');
        const size_t c = a == std::string::npos ? a : line.find(':', a + 1);
        if (c == std::string::npos)
            return;
        Glob g;
        g.weight = atoi(line.c_str());
        g.type   = line.substr(a + 1, c - a - 1);
        size_t      e       = line.find(':', c + 1);
        std::string pattern = line.substr(c + 1, e == std::string::npos ? e : e - c - 1);
        // A pattern that tells by the letters' case ("*.C") is asked with the
        // case gone here: left out unless it is all small letters anyway.
        if (e != std::string::npos && line.find("cs", e) != std::string::npos) {
            std::string low = pattern;
            lower(low);
            if (low != pattern)
                return;
        }
        lower(pattern);
        auto put = [&](std::unordered_map<std::string, Glob>& map, const std::string& key) {
            const auto it = map.find(key);
            if (it == map.end())
                map.emplace(key, g);
            else if (g.weight > it->second.weight)
                it->second = g;
        };
        if (pattern.size() > 2 && pattern[0] == '*' && pattern[1] == '.' && plain(pattern.substr(1))) {
            put(b.by_ext, pattern.substr(1));
            if (pattern.size() - 1 > b.longest_ext)
                b.longest_ext = pattern.size() - 1;
        } else if (plain(pattern))
            put(b.by_name, pattern);
        // (The few patterns of another shape -- "*.so.[0-9]*" -- are not read.)
    });
}

// The user's language as the database writes it: LC_ALL, LC_MESSAGES, LANG --
// "pt_BR.UTF-8" is "pt-BR", then "pt".
void read_langs(Base& b)
{
    std::string l;
    for (const char* name : { "LC_ALL", "LC_MESSAGES", "LANG" }) {
        const char* v = getenv(name);
        if (v && *v) {
            l = v;
            break;
        }
    }
    l = l.substr(0, l.find_first_of(".@"));
    if (l.empty() || l == "C" || l == "POSIX")
        return;
    for (char& c : l)
        if (c == '_')
            c = '-';
    b.langs.push_back(l);
    const size_t dash = l.find('-');
    if (dash != std::string::npos)
        b.langs.push_back(l.substr(0, dash));
}

Base& base()
{
    std::call_once(g_once, [] {
        Base* b = new Base;
        for (const std::string& d : data_dirs())
            b->dirs.push_back(d + "/mime");
        for (const std::string& d : b->dirs) {
            read_globs(d + "/globs2", *b);
            read_pairs(d + "/icons", ':', b->icons);
            read_pairs(d + "/generic-icons", ':', b->generic);
            read_pairs(d + "/aliases", ' ', b->aliases);
        }
        read_langs(*b);
        g_base = b;
    });
    return *g_base;
}

// The text of the <comment> written for `lang` ("" : the one with no language).
bool comment_in(const std::string& xml, const std::string& lang, std::string& out)
{
    size_t at = 0;
    while ((at = xml.find("<comment", at)) != std::string::npos) {
        const size_t close = xml.find('>', at);
        if (close == std::string::npos)
            return false;
        const std::string tag = xml.substr(at, close - at);
        const size_t      end = xml.find("</comment>", close);
        if (end == std::string::npos)
            return false;
        const size_t l    = tag.find("xml:lang=");
        bool         mine = false;
        if (l == std::string::npos)
            mine = lang.empty();
        else if (!lang.empty() && l + 10 < tag.size()) {
            const char   q = tag[l + 9];
            const size_t e = tag.find(q, l + 10);
            mine           = e != std::string::npos && tag.compare(l + 10, e - l - 10, lang) == 0;
        }
        if (mine) {
            out = xml.substr(close + 1, end - close - 1);
            // The five entities XML has of its own.
            static const char* const from[] = { "&amp;", "&lt;", "&gt;", "&quot;", "&apos;" };
            static const char        to[]   = { '&', '<', '>', '"', '\'' };
            for (int i = 4; i >= 0; --i)
                for (size_t p = 0; (p = out.find(from[i], p)) != std::string::npos; ++p)
                    out.replace(p, strlen(from[i]), 1, to[i]);
            return !out.empty();
        }
        at = end;
    }
    return false;
}

} // namespace

const std::vector<std::string>& data_dirs()
{
    static const std::vector<std::string>* const dirs = [] {
        auto*       out  = new std::vector<std::string>;
        const char* home = getenv("XDG_DATA_HOME");
        if (home && *home == '/')
            out->push_back(home);
        else if (const char* h = getenv("HOME"))
            out->push_back(std::string(h) + "/.local/share");
        const char*       sys  = getenv("XDG_DATA_DIRS");
        const std::string list = sys && *sys ? sys : "/usr/local/share:/usr/share";
        size_t            at   = 0;
        while (at <= list.size()) {
            size_t end = list.find(':', at);
            if (end == std::string::npos)
                end = list.size();
            std::string d = list.substr(at, end - at);
            while (d.size() > 1 && d.back() == '/')
                d.pop_back();
            bool had = d.empty() || d[0] != '/';
            for (const std::string& o : *out)
                had = had || o == d;
            if (!had)
                out->push_back(d);
            at = end + 1;
        }
        return out;
    }();
    return *dirs;
}

std::string of_ext(const std::string& ext)
{
    const Base& b  = base();
    const auto  it = b.by_ext.find(ext);
    return it == b.by_ext.end() ? std::string() : it->second.type;
}

std::string of_name(const std::string& name)
{
    const Base& b   = base();
    std::string low = name;
    lower(low);
    const auto whole = b.by_name.find(low);
    if (whole != b.by_name.end())
        return whole->second.type;
    // The longest ending first: ".tar.gz" before ".gz".
    for (size_t dot = low.find('.'); dot != std::string::npos; dot = low.find('.', dot + 1)) {
        if (low.size() - dot > b.longest_ext)
            continue;
        const auto it = b.by_ext.find(low.substr(dot));
        if (it != b.by_ext.end())
            return it->second.type;
    }
    return std::string();
}

std::string comment(const std::string& type)
{
    Base& b = base();
    if (type.empty() || type.find("..") != std::string::npos)
        return std::string();
    {
        std::lock_guard<std::mutex> lock(g_comments);
        const auto                  it = b.comments.find(type);
        if (it != b.comments.end())
            return it->second;
    }
    std::string out;
    for (const std::string& d : b.dirs) {
        std::string xml;
        if (!os::read_file(d + "/" + type + ".xml", xml, 4 << 20))
            continue;
        bool found = false;
        for (const std::string& l : b.langs)
            if ((found = comment_in(xml, l, out)))
                break;
        if (found || comment_in(xml, std::string(), out))
            break;
    }
    std::lock_guard<std::mutex> lock(g_comments);
    b.comments.emplace(type, out);
    return out;
}

void icon_names(const std::string& type_in, std::vector<std::string>& out)
{
    const Base& b = base();
    std::string type = type_in;
    const auto  al   = b.aliases.find(type);
    if (al != b.aliases.end())
        type = al->second;
    const size_t slash = type.find('/');
    if (slash == std::string::npos)
        return;
    const auto own = b.icons.find(type);
    if (own != b.icons.end())
        out.push_back(own->second);
    std::string as_name = type;
    as_name[slash]      = '-';
    out.push_back(as_name);
    const auto gen = b.generic.find(type);
    if (gen != b.generic.end())
        out.push_back(gen->second);
    out.push_back(type.substr(0, slash) + "-x-generic");
}

} // namespace mime
} // namespace fx
