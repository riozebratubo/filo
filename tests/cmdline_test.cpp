// A command's line (src/cmdline.cpp): a path quoted where it has to be, the
// placeholders written out, and the line parted into its arguments again --
// what was put in comes back as it was, whatever is in a name.

#include "dil/test/dil_test.h"

#include "src/cmdline.h"
#include "src/listing.h"

#include <string>
#include <vector>

namespace {

using fx::PathStr;
using fx::cmdline::arguments;
using fx::cmdline::expand;
using fx::cmdline::quoted;

// The arguments a program gets from `parameters` written out for `items`.
std::vector<std::string> args_of(const PathStr& parameters, const std::vector<PathStr>& items, const PathStr& folder)
{
    return arguments(fx::narrow(expand(parameters, items, folder)));
}

std::vector<std::string> narrowed(const std::vector<PathStr>& paths)
{
    std::vector<std::string> out;
    for (const PathStr& p : paths)
        out.push_back(fx::narrow(p));
    return out;
}

} // namespace

DIL_TEST(Quoted, a_plain_path_stays_as_it_is)
{
    VERIFY(quoted(FX_T("C:\\a\\b.txt")) == FX_T("C:\\a\\b.txt"));
    VERIFY(quoted(FX_T("notes")) == FX_T("notes"));
}

DIL_TEST(Quoted, a_space_or_a_sign_a_bat_parts_at_gets_quotes)
{
    VERIFY(quoted(FX_T("C:\\My Docs\\a.txt")) == FX_T("\"C:\\My Docs\\a.txt\""));
    VERIFY(quoted(FX_T("R&D.txt")) == FX_T("\"R&D.txt\""));
    VERIFY(quoted(FX_T("a,b")) == FX_T("\"a,b\""));
    VERIFY(quoted(FX_T("")) == FX_T("\"\""));
}

DIL_TEST(Quoted, a_last_backslash_is_doubled_before_the_closing_quote)
{
    VERIFY(quoted(FX_T("C:\\My Docs\\")) == FX_T("\"C:\\My Docs\\\\\""));
    // (Not one in the middle.)
    VERIFY(quoted(FX_T("C:\\a b\\c")) == FX_T("\"C:\\a b\\c\""));
}

DIL_TEST(Quoted, a_double_quote_in_a_name_is_escaped)
{
    VERIFY(quoted(FX_T("a\"b.txt")) == FX_T("\"a\\\"b.txt\""));
    // The backslashes right before it are doubled: they would escape the escape.
    VERIFY(quoted(FX_T("a\\\"b")) == FX_T("\"a\\\\\\\"b\""));
}

DIL_TEST(Arguments, parted_at_blanks_and_kept_whole_in_quotes)
{
    const std::vector<std::string> a = arguments("a  \"b c\"\td");
    COMPARE((int)a.size(), 3);
    VERIFY(a[0] == "a" && a[1] == "b c" && a[2] == "d");
    // An empty pair of quotes is an argument, of nothing.
    const std::vector<std::string> e = arguments("x \"\" y");
    COMPARE((int)e.size(), 3);
    VERIFY(e[1].empty());
    VERIFY(arguments("   ").empty());
}

DIL_TEST(Arguments, a_backslash_is_a_letter_but_before_a_quote)
{
    VERIFY(arguments("C:\\a\\b")[0] == "C:\\a\\b");
    VERIFY(arguments("\"C:\\a b\\\\\"")[0] == "C:\\a b\\");
    VERIFY(arguments("a\\\"b")[0] == "a\"b");
}

DIL_TEST(RoundTrip, every_item_comes_back_as_it_was)
{
    const std::vector<PathStr> items = {
        FX_T("C:\\plain\\a.txt"),
        FX_T("C:\\My Docs\\a b.txt"),
        FX_T("C:\\ends in a slash\\"),
        FX_T("R&D (1).txt"),
        FX_T("a\"b.txt"),               // a double quote: no Windows name, any name elsewhere
        FX_T("a\\\"b c"),               // ...with a backslash before it, and a space
        FX_T("tail\\\\"),
        FX_T("100% ^caret"),
        FX_T("$(touch x) `y`"),
    };
    const std::vector<std::string> got = args_of(FX_T("{items}"), items, FX_T("C:\\d"));
    const std::vector<std::string> want = narrowed(items);
    COMPARE((int)got.size(), (int)want.size());
    for (size_t i = 0; i < want.size() && i < got.size(); ++i)
        VERIFY2(got[i] == want[i], want[i].c_str());
    // One at a time too, and with other arguments around it.
    for (const PathStr& it : items) {
        const std::vector<std::string> one = args_of(FX_T("-o {item} --end"), { it }, FX_T("C:\\d"));
        COMPARE((int)one.size(), 3);
        if (one.size() == 3)
            VERIFY2(one[0] == "-o" && one[1] == fx::narrow(it) && one[2] == "--end", fx::narrow(it).c_str());
    }
}

DIL_TEST(Expand, a_placeholder_inside_the_users_quotes_takes_none_of_its_own)
{
    const PathStr folder = FX_T("C:\\My Docs");
    VERIFY(expand(FX_T("\"{folder}\\out.txt\""), {}, folder) == FX_T("\"C:\\My Docs\\out.txt\""));
    const std::vector<std::string> a = args_of(FX_T("\"{folder}\\out.txt\""), {}, folder);
    COMPARE((int)a.size(), 1);
    VERIFY(a[0] == "C:\\My Docs\\out.txt");
    // A root right before the closing quote: its backslash must not escape it.
    const std::vector<std::string> r = args_of(FX_T("\"{folder}\" next"), {}, FX_T("C:\\"));
    COMPARE((int)r.size(), 2);
    VERIFY(r[0] == "C:\\" && r[1] == "next");
    // A name with a quote, between the user's quotes.
    const std::vector<std::string> q = args_of(FX_T("\"{item}\""), { FX_T("a\"b c") }, folder);
    COMPARE((int)q.size(), 1);
    VERIFY(q[0] == "a\"b c");
}

DIL_TEST(Expand, the_list_in_quotes_is_still_a_list)
{
    const std::vector<std::string> a = args_of(FX_T("\"{items}\""), { FX_T("a b"), FX_T("c") }, FX_T("C:\\d"));
    COMPARE((int)a.size(), 2);
    VERIFY(a[0] == "a b" && a[1] == "c");
}

DIL_TEST(Expand, the_name_its_stem_and_its_extension)
{
    const std::vector<PathStr> one = { FX_T("C:\\d\\photo.tar.gz") };
    VERIFY(expand(FX_T("{name} {stem} {ext}"), one, FX_T("C:\\d")) == FX_T("photo.tar.gz photo.tar gz"));
    // No extension: nothing, not an empty argument. A leading dot is a name.
    VERIFY(expand(FX_T("[{ext}]"), { FX_T("C:\\d\\README") }, FX_T("C:\\d")) == FX_T("[]"));
    VERIFY(expand(FX_T("{stem}"), { FX_T("C:\\d\\.gitignore") }, FX_T("C:\\d")) == FX_T(".gitignore"));
}

DIL_TEST(Expand, nothing_selected_is_the_folder_and_a_value_is_never_read_again)
{
    VERIFY(expand(FX_T("{item}"), {}, FX_T("C:\\d")) == FX_T("C:\\d"));
    // A file named as a placeholder stays that name.
    const std::vector<std::string> a = args_of(FX_T("{item}"), { FX_T("C:\\{folder}.txt") }, FX_T("C:\\d"));
    COMPARE((int)a.size(), 1);
    VERIFY(a[0] == "C:\\{folder}.txt");
    // What is no placeholder stays as written.
    VERIFY(expand(FX_T("{nothing} {"), {}, FX_T("C:\\d")) == FX_T("{nothing} {"));
}

// ---- Filo's own command line -------------------------------------------------

using fx::cmdline::Arg;
using fx::cmdline::option_of;

DIL_TEST(Options, filos_own_are_told)
{
    VERIFY(option_of("D:\\photos").kind == Arg::Path);
    VERIFY(option_of("-x").kind == Arg::Path);   // (one dash: a name)
    VERIFY(option_of("--").kind == Arg::End);
    VERIFY(option_of("--min").kind == Arg::Min);
    VERIFY(option_of("--all-min").kind == Arg::AllMin);
    VERIFY(option_of("--help").kind == Arg::Help);
    VERIFY(option_of("--version").kind == Arg::Version);
    VERIFY(option_of("--instance=test").kind == Arg::Instance);
}

DIL_TEST(Options, a_slip_of_one_of_them_is_said_with_what_was_meant)
{
    const struct
    {
        const char* typed;
        const char* meant;
    } slips[] = { { "--allmin", "--all-min" },   { "--all_min", "--all-min" }, { "--All-Min", "--all-min" },
                  { "--mins", "--min" },         { "--mn", "--min" },          { "--instance", "--instance=<name>" },
                  { "--instance=", "--instance=<name>" }, { "--hlp", "--help" }, { "--versio", "--version" } };
    for (const auto& s : slips) {
        const fx::cmdline::Option o = option_of(s.typed);
        VERIFY(o.kind == Arg::Mistyped);
        VERIFY(std::string(o.meant) == s.meant);
    }
}

DIL_TEST(Options, another_programs_are_passed_over)
{
    // DIL's own and the system's: none of them is near one of Filo's.
    for (const char* a : { "--log", "--hidden", "--console", "--menu", "--hover", "--size", "--shot", "--title", "--type",
                           "--text=x", "--info", "--warp", "--wheel", "--renderer", "--backend", "--click", "--unregister",
                           "--dil-task", "--log-input", "--orientation", "--something-else" })
        VERIFY(option_of(a).kind == Arg::Other);
}

DIL_TEST(Options, the_help_names_every_option)
{
    const std::string help = fx::cmdline::help_text("9.8.7");
    for (const char* word : { "9.8.7", "--min", "--all-min", "--instance=", "--help", "--version", " -- " })
        VERIFY(help.find(word) != std::string::npos);
}
