// See src/cmdline.h. (Moved here as they were: from src/commands.cpp, and
// arguments() from src/posix/commands_posix.cpp.)
#include "src/cmdline.h"

namespace fx {
namespace cmdline {

namespace {

fx::PathStr leaf(const fx::PathStr& path)
{
    const size_t cut = path.find_last_of(fx::kSep);
    return cut == fx::PathStr::npos || cut + 1 >= path.size() ? path : path.substr(cut + 1);
}

} // namespace

// `text` as it stands between two double quotes of a command line: a double
// quote in it escaped (\"), with the backslashes right before it doubled --
// as a program's own reading of its command line takes them, and as
// src/posix/commands_posix.cpp parts a line. `closing`: the closing quote
// comes right after it, so the backslashes at its end are doubled too (they
// would escape that quote). No name on Windows has a double quote; on Linux
// and macOS one does ('a"b.txt'), and it was put in as it is: the quote ended
// the argument there, and what followed joined the next one.
fx::PathStr escaped(const fx::PathStr& text, bool closing)
{
    fx::PathStr out;
    size_t      slashes = 0;
    for (const fx::Char ch : text) {
        if (ch == FX_T('\\')) {
            ++slashes;
            out += ch;
            continue;
        }
        if (ch == FX_T('"')) {
            out.append(slashes, FX_T('\\'));
            out += FX_T('\\');
        }
        slashes = 0;
        out += ch;
    }
    if (closing)
        out.append(slashes, FX_T('\\'));
    return out;
}

fx::PathStr quoted(const fx::PathStr& path)
{
    // Quoted for a space, and for what a .bat's command line would take apart
    // ("R&D.txt", "a,b", "100%"), and for a double quote of its own; the
    // backslashes at its end are doubled, or they would escape the closing quote.
    if (!path.empty() && path.find_first_of(FX_T(" \t&()[]{}^=;!'+,`~%<>|\"")) == fx::PathStr::npos)
        return path;
    return FX_T("\"") + escaped(path, true) + FX_T("\"");
}

// `text` with its placeholders written out. `items`: the paths of this start.
fx::PathStr expand(fx::PathStr text, const std::vector<fx::PathStr>& items, const fx::PathStr& folder)
{
    const fx::PathStr item = items.empty() ? folder : items[0];
    const fx::PathStr  name = leaf(item);
    const size_t       dot  = name.find_last_of(FX_T('.'));
    const bool         has  = dot != fx::PathStr::npos && dot > 0;
    fx::PathStr        all, all_raw;
    for (const fx::PathStr& p : items) {
        if (!all.empty()) {
            all += FX_T(' ');
            all_raw += FX_T(' ');
        }
        all += quoted(p);
        all_raw += escaped(p, false);   // (between the user's quotes: escaped() there)
    }
    // Each placeholder's value as it is put in bare (quoted when it needs it),
    // and as it is inside quotes the user wrote ("{item}", "{folder}\out.txt"):
    // as it is, a last backslash doubled only when the user's closing quote
    // comes right after it (it would escape that quote). {items} in quotes of
    // its own ("{items}") is a list -- it takes its own quotes and the user's go.
    const fx::PathStr stem = has ? name.substr(0, dot) : name;
    struct Sub
    {
        const fx::Char* key;
        fx::PathStr    value;    // as put in bare
        fx::PathStr    inside;   // as put in between the user's quotes
        bool           list;     // {items}: the user's quotes are dropped
    };
    const fx::PathStr ext = has ? name.substr(dot + 1) : fx::PathStr();
    const Sub subs[] = {
        { FX_T("{items}"), all, all_raw, true },
        { FX_T("{item}"), quoted(item), item, false },
        { FX_T("{folder}"), quoted(folder), folder, false },
        { FX_T("{name}"), quoted(name), name, false },
        { FX_T("{stem}"), quoted(stem), stem, false },
        // (Quoted bare too: a name may hold & | ^ < > or a space after its
        // last dot -- "photo.jpg&calc" through a .bat ran calc.)
        // (No extension: nothing, as before -- not an empty "" argument.)
        { FX_T("{ext}"), ext.empty() ? ext : quoted(ext), ext, false },
    };
    // One pass over the text as it was written: what a placeholder stood for
    // is never read again (a file named "{folder}.txt" stays that name). The
    // user's quotes are followed: a placeholder anywhere inside a quoted
    // argument is put in without quotes of its own (they were only seen when
    // the placeholder was the whole argument, and "{folder}\out.txt" came out
    // as ""C:\My Docs"\out.txt").
    fx::PathStr  out;
    bool         in_q = false;
    for (size_t at = 0; at < text.size();) {
        if (text[at] == FX_T('"')) {
            in_q = !in_q;
            out += text[at++];
            continue;
        }
        bool put = false;
        if (text[at] == FX_T('{'))
            for (const Sub& s : subs) {
                const size_t len = fx::tlen(s.key);
                if (text.compare(at, len, s.key) == 0) {
                    const bool next_q = at + len < text.size() && text[at + len] == FX_T('"');
                    const bool whole  = in_q && at > 0 && text[at - 1] == FX_T('"') && next_q;
                    if (whole && s.list) {
                        out.pop_back();   // the user's opening quote
                        out += s.value;
                        at += len + 1;    // ...and the closing one
                        in_q = false;
                    } else if (in_q) {
                        // (The list is escaped item by item already; only its end is left.)
                        fx::PathStr v = s.list ? s.inside : escaped(s.inside, false);
                        if (next_q) {
                            size_t n = 0;
                            while (n < v.size() && v[v.size() - 1 - n] == FX_T('\\'))
                                ++n;
                            v.append(n, FX_T('\\'));
                        }
                        out += v;
                        at += len;
                    } else {
                        out += s.value;
                        at += len;
                    }
                    put = true;
                    break;
                }
            }
        if (!put)
            out += text[at++];
    }
    return out;
}

// A line of parameters as its arguments: parted at blanks, what is between
// double quotes kept whole (the quotes go), \" a quote, \\ before a quote a
// backslash -- as the line was written by src/commands.cpp's expand().
std::vector<std::string> arguments(const std::string& line)
{
    std::vector<std::string> out;
    std::string              cur;
    bool                     in_q = false, any = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\\') {
            size_t n = 0;
            while (i + n < line.size() && line[i + n] == '\\')
                ++n;
            if (i + n < line.size() && line[i + n] == '"') {
                cur.append(n / 2, '\\');
                if (n % 2) {
                    cur += '"';
                    i += n;
                } else
                    i += n - 1;
            } else {
                cur.append(n, '\\');
                i += n - 1;
            }
            any = true;
        } else if (c == '"') {
            in_q = !in_q;
            any  = true;
        } else if (!in_q && (c == ' ' || c == '\t')) {
            if (any)
                out.push_back(cur);
            cur.clear();
            any = false;
        } else {
            cur += c;
            any = true;
        }
    }
    if (any)
        out.push_back(cur);
    return out;
}

namespace {

// An option's letters: what follows "--" up to a '=', the dashes out, small.
std::string letters_of(const std::string& a)
{
    std::string out;
    for (size_t i = 2; i < a.size() && a[i] != '='; ++i)
        if (a[i] != '-')
            out += a[i] >= 'A' && a[i] <= 'Z' ? (char)(a[i] - 'A' + 'a') : a[i];
    return out;
}

// The same, or one letter changed, left out or put in.
bool near(const std::string& a, const std::string& b)
{
    const size_t n = a.size(), m = b.size();
    if ((n > m ? n - m : m - n) > 1)
        return false;
    size_t i = 0, j = 0;
    bool   edited = false;
    while (i < n && j < m) {
        if (a[i] == b[j]) {
            ++i;
            ++j;
            continue;
        }
        if (edited)
            return false;
        edited = true;
        if (n > m)
            ++i;
        else if (m > n)
            ++j;
        else {
            ++i;
            ++j;
        }
    }
    return !edited || (i == n && j == m);
}

} // namespace

Option option_of(const std::string& a)
{
    Option o;
    if (a.compare(0, 2, "--") != 0)
        return o;
    if (a == "--")
        o.kind = Arg::End;
    else if (a == "--min")
        o.kind = Arg::Min;
    else if (a == "--all-min")
        o.kind = Arg::AllMin;
    else if (a == "--help")
        o.kind = Arg::Help;
    else if (a == "--version")
        o.kind = Arg::Version;
    else if (a.compare(0, 11, "--instance=") == 0 && a.size() > 11)
        o.kind = Arg::Instance;
    else {
        static const struct
        {
            const char* letters;
            const char* meant;
        } kOwn[] = { { "min", "--min" },
                     { "allmin", "--all-min" },
                     { "instance", "--instance=<name>" },
                     { "help", "--help" },
                     { "version", "--version" } };
        o.kind = Arg::Other;
        const std::string letters = letters_of(a);
        for (const auto& own : kOwn)
            if (near(letters, own.letters)) {
                o.kind  = Arg::Mistyped;
                o.meant = own.meant;
                break;
            }
    }
    return o;
}

std::string help_text(const std::string& version)
{
    return "Filo " + version + ", a file explorer.\n"
           "\n"
           "  filo [options] [--] [folder or file]...\n"
           "\n"
           "  <folder>             a window on it (several: a window each)\n"
           "  <file>               its folder, with the file selected\n"
           "  --min <path>         that one opens minimized\n"
           "  --all-min            every one opens minimized\n"
           "  --instance=<name>    a Filo of its own beside the one that runs\n"
           "  --                   what follows are paths, whatever they begin with\n"
           "  --help, --version    this text, the version\n";
}

} // namespace cmdline
} // namespace fx
