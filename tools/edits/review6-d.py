"""Review round 6, part d: "." and ".." refused as names on every system, and the tests of
what this round added that is plain logic."""
from subst import sub

sub('src/listing.cpp', [
    ("""        // (The two names every folder has: said here, as batch rename says
        // them -- they went on to the system, whose refusal named no reason.)
        if (name == FX_T(".") || name == FX_T(".."))
            return "\\"" + narrow(name) + "\\" is the folder itself or the one above it, not a name";
        return std::string();
""",
     """        return std::string();
"""),
    ("""std::string bad_name_why(const fx::PathStr& name, bool disk)
{
""",
     """std::string bad_name_why(const fx::PathStr& name, bool disk)
{
    // The two names every folder has, on every system: said here, as batch
    // rename says them (name_refused()) -- where a name may end in a dot they
    // went on to the system, whose refusal named no reason.
    if (name == FX_T(".") || name == FX_T(".."))
        return "\\"" + narrow(name) + "\\" is the folder itself or the one above it, not a name";
"""),
])

sub('tests/listing_test.cpp', [
    ("""    VERIFY(!fx::bad_name_why(FX_T("con.txt")).empty());
    VERIFY(fx::bad_name_why(FX_T("con.txt"), false).empty());
}
""",
     """    VERIFY(!fx::bad_name_why(FX_T("con.txt")).empty());
    VERIFY(fx::bad_name_why(FX_T("con.txt"), false).empty());
    // The folder itself and the one above it are no names, on a disk or a phone.
    VERIFY(!fx::bad_name_why(FX_T(".")).empty());
    VERIFY(!fx::bad_name_why(FX_T("..")).empty());
    VERIFY(!fx::bad_name_why(FX_T(".."), false).empty());
    VERIFY(fx::bad_name_why(FX_T("...")).empty() || fx::kDrivePaths);
    VERIFY(fx::bad_name_why(FX_T(".notes")).empty());
}
"""),
])

sub('tests/cmdline_test.cpp', [
    ("""    // What is no placeholder stays as written.
    VERIFY(expand(FX_T("{nothing} {"), {}, FX_T("C:\\\\d")) == FX_T("{nothing} {"));
}
""",
     """    // What is no placeholder stays as written.
    VERIFY(expand(FX_T("{nothing} {"), {}, FX_T("C:\\\\d")) == FX_T("{nothing} {"));
}

// ---- Filo's own command line -------------------------------------------------

using fx::cmdline::Arg;
using fx::cmdline::option_of;

DIL_TEST(Options, filos_own_are_told)
{
    VERIFY(option_of("D:\\\\photos").kind == Arg::Path);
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
"""),
])
