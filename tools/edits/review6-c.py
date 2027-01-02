"""Review round 6, part c: Filo's own command line -- "--" ends the options, a mistyped option
is said, --help and --version answer and end."""
from subst import sub

sub('src/cmdline.h', [
    ("""std::vector<std::string> arguments(const std::string& line);
""",
     """std::vector<std::string> arguments(const std::string& line);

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
"""),
])

sub('src/cmdline.cpp', [
    ("""} // namespace cmdline
} // namespace fx
""",
     """namespace {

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
    return "Filo " + version + ", a file explorer.\\n"
           "\\n"
           "  filo [options] [--] [folder or file]...\\n"
           "\\n"
           "  <folder>             a window on it (several: a window each)\\n"
           "  <file>               its folder, with the file selected\\n"
           "  --min <path>         that one opens minimized\\n"
           "  --all-min            every one opens minimized\\n"
           "  --instance=<name>    a Filo of its own beside the one that runs\\n"
           "  --                   what follows are paths, whatever they begin with\\n"
           "  --help, --version    this text, the version\\n";
}

} // namespace cmdline
} // namespace fx
"""),
])

sub('src/bridge_open.cpp', [
    ("""// The paths named on the command line that are not there, said in the window
// in front once the windows asked for are up: they were left out without a
// word, and "filo D:\\typo" opened the Start folder as if that had been asked.
void say_missing(const std::vector<std::string>& missing)
{
    if (missing.empty())
        return;
    std::string text = missing.size() == 1 ? "Not found: " + missing[0]
                                           : "Not found: " + missing[0] + " and " + std::to_string(missing.size() - 1) +
                                                 (missing.size() == 2 ? " other path" : " other paths");
    dil::after(kFirstShowHoldMs + 600, [text] { note(-1, text, 10000); });
}
""",
     """// Before a mistyped option among the paths that are not there (window_requests()):
// a control character, which is in no path anyone names.
const char kOptionMark = '\\x01';

// The paths named on the command line that are not there, said in the window
// in front once the windows asked for are up: they were left out without a
// word, and "filo D:\\typo" opened the Start folder as if that had been asked.
// A mistyped option among them (behind kOptionMark) is said the same way:
// "--allmin" was passed over, and the windows opened as if it had not been there.
void say_missing(const std::vector<std::string>& all)
{
    std::vector<std::string> missing, options;
    for (const std::string& m : all)
        if (!m.empty() && m[0] == kOptionMark)
            options.push_back(m.substr(1));
        else
            missing.push_back(m);
    std::string text;
    if (!missing.empty())
        text = missing.size() == 1 ? "Not found: " + missing[0]
                                   : "Not found: " + missing[0] + " and " + std::to_string(missing.size() - 1) +
                                         (missing.size() == 2 ? " other path" : " other paths");
    for (const std::string& o : options)
        text += (text.empty() ? "" : ". ") + ("Not an option: " + o);
    if (text.empty())
        return;
    dil::after(kFirstShowHoldMs + 600, [text] { note(-1, text, 10000); });
}
"""),
    ("""// "--min" has the path after it open minimised, "--all-min" every one; a folder
// named both with and without "--min" opens as usual.
// `missing`: gets each path that is not there, as it was asked for (say_missing()).
""",
     """// "--min" has the path after it open minimised, "--all-min" every one; a folder
// named both with and without "--min" opens as usual. "--" ends the options:
// what follows is a path, whatever it begins with (a folder called "--x"
// could not be named). Any other option is not Filo's (DIL's own, the
// system's) and is passed over; one that is a slip of Filo's own is said.
// `missing`: gets each path that is not there, as it was asked for, and each
// mistyped option (say_missing()).
"""),
    ("""    const bool        all_min  = std::find(paths.begin(), paths.end(), "--all-min") != paths.end();
    bool              next_min = false;
""",
     """    // (Up to a "--": after it "--all-min" is a path's name.)
    const auto        options_end = std::find(paths.begin(), paths.end(), "--");
    const bool        all_min     = std::find(paths.begin(), options_end, "--all-min") != options_end;
    bool              next_min = false, ended = false;
"""),
    ("""    for (const std::string& a : paths) {
        if (a == "--min")
            next_min = true;
        if (a.empty() || a.compare(0, 2, "--") == 0)
            continue;
""",
     """    for (const std::string& a : paths) {
        if (a.empty())
            continue;
        if (!ended) {
            const cmdline::Option o = cmdline::option_of(a);
            if (o.kind == cmdline::Arg::End)
                ended = true;
            else if (o.kind == cmdline::Arg::Min)
                next_min = true;
            else if (o.kind == cmdline::Arg::Mistyped && missing)
                missing->push_back(kOptionMark + a + " (" + o.meant + "?)");
            if (o.kind != cmdline::Arg::Path)
                continue;
        }
"""),
])

sub('src/bridge.cpp', [
    ("""    // --instance=<name>: a Filo of its own beside the one in use.
    for (const std::string& a : dil::platform::arguments())
        if (a.compare(0, 11, "--instance=") == 0 && a.size() > 11) {
            sys::name_instance(widen(a.substr(11)));
            g_named_instance = true;
        }
""",
     """    // --instance=<name>: a Filo of its own beside the one in use. --help and
    // --version answer where Filo was started from and end, with no window
    // (they were passed over, and a window opened). Up to a "--": what follows
    // it are paths (src/cmdline.h).
    for (const std::string& a : dil::platform::arguments()) {
        const cmdline::Option o = cmdline::option_of(a);
        if (o.kind == cmdline::Arg::End)
            break;
        if (o.kind == cmdline::Arg::Help || o.kind == cmdline::Arg::Version) {
            os::say_out(o.kind == cmdline::Arg::Help ? cmdline::help_text(about::version())
                                                     : "Filo " + about::version() + "\\n");
            return false;
        }
        if (o.kind == cmdline::Arg::Instance) {
            sys::name_instance(widen(a.substr(11)));
            g_named_instance = true;
        }
    }
"""),
])

sub('src/about.h', [
    ("""// Reads the live facts again; only the rows that changed are said.
void refresh();
""",
     """// Reads the live facts again; only the rows that changed are said.
void refresh();

// Filo's version, as Manifest.json has it ("1.1.0").
std::string version();
"""),
])

sub('src/os.h', [
    ("""bool append_file(const PathStr& path, const std::string& text);
""",
     """bool append_file(const PathStr& path, const std::string& text);
// `text` (UTF-8) said where the program was started from: its standard output,
// or -- a program with windows has none on Windows -- the console of the
// program that started it, when there is one. Nowhere to say it: not said.
void say_out(const std::string& text);
"""),
])

sub('src/win/os_win.cpp', [
    ("""bool append_file(const PathStr& path, const std::string& text)
{
""",
     """void say_out(const std::string& text)
{
    // Handed a file or a pipe ("filo --version > v.txt"): its bytes, as they are.
    HANDLE out  = ::GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD  mode = 0, n = 0;
    if (out && out != INVALID_HANDLE_VALUE && ::GetFileType(out) != FILE_TYPE_UNKNOWN && !::GetConsoleMode(out, &mode)) {
        ::WriteFile(out, text.data(), (DWORD)text.size(), &n, nullptr);
        return;
    }
    // Else the console Filo was started from, if it was from one (its prompt
    // is back already: a program with windows is not waited for).
    if (!::AttachConsole(ATTACH_PARENT_PROCESS) && ::GetLastError() != ERROR_ACCESS_DENIED)
        return;
    out = ::CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (out == INVALID_HANDLE_VALUE)
        return;
    const std::wstring wide = widen("\\n" + text);
    ::WriteConsoleW(out, wide.data(), (DWORD)wide.size(), &n, nullptr);
    ::CloseHandle(out);
}

bool append_file(const PathStr& path, const std::string& text)
{
"""),
])

sub('src/posix/os_posix.cpp', [
    ("""bool append_file(const PathStr& path, const std::string& text)
{
""",
     """void say_out(const std::string& text)
{
    fputs(text.c_str(), stdout);
    fflush(stdout);
}

bool append_file(const PathStr& path, const std::string& text)
{
"""),
])
