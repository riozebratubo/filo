// Filo's own copy / move / delete engine (src/fastops.h) run from a command
// line, with nothing of the app around it: so what it does to a tree can be
// compared before and after a change to it (tools/fastops-test/run.ps1).
//
//   fastops_test <journal dir> copy   <src item> <dst item> [replace] [verify 0|1|2]
//   fastops_test <journal dir> move   <src item> <dst item> [replace] [verify 0|1|2]
//   fastops_test <journal dir> delete <item>...
//   fastops_test <journal dir> cut    <src item> <dst item> <bytes>   a copy cut off (as Filo ending) after that many bytes
//   fastops_test <journal dir> resume                                 every cut-off job found there carried on
//   fastops_test <journal dir> forget                                 ...or given up
//
// What the engine answers is printed, one fact a line.

#include "src/fastops.h"
#include "src/listing.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace fx;

namespace {

std::atomic<bool> g_cancel{ false }, g_paused{ false }, g_cut{ false };
uint64_t          g_cut_at = 0;

fastops::Control control()
{
    fastops::Control c;
    c.cancel  = &g_cancel;
    c.paused  = &g_paused;
    c.cut_off = &g_cut;
    c.bytes   = [](uint64_t done, uint64_t, const PathStr&) {
        if (g_cut_at && done >= g_cut_at)
            g_cut = true;
    };
    c.count   = [](uint64_t, uint64_t, const PathStr&) {};
    c.looking = [](size_t) {};
    c.folders = [] {};
    return c;
}

void say(const char* what, const PathStr& p) { std::printf("%s %s\n", what, narrow(p).c_str()); }

int run(fastops::Transfer& t)
{
    const fastops::Outcome o = t.run();
    for (size_t g : o.gone)
        std::printf("gone unit %zu\n", g);
    for (const fastops::Left& l : o.to_shell)
        std::printf("left unit %zu whole %d exists %d: %s -> %s\n", l.unit, (int)l.whole, (int)l.exists, narrow(l.src).c_str(),
                    narrow(l.dst).c_str());
    std::printf("cancelled %d fatal 0x%08lx theirs %zu\n", (int)o.cancelled, (unsigned long)o.fatal, o.theirs);
    std::vector<PathStr> bad, kept;
    t.finish(bad, kept);
    for (const PathStr& b : bad)
        say("bad", b);
    for (const PathStr& k : kept)
        say("kept", k);
    const std::vector<bool> done = t.done();
    for (size_t i = 0; i < done.size(); ++i)
        std::printf("unit %zu done %d\n", i, (int)done[i]);
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::fprintf(stderr, "fastops_test <journal dir> copy|move|delete|cut|resume|forget ...\n");
        return 2;
    }
    listing_init();
    std::vector<PathStr> a;
    for (int i = 1; i < argc; ++i)
        a.push_back(widen(argv[i]));
    fastops::set_journal_dir(a[0]);
    const std::string verb = argv[2];
    if (verb == "copy" || verb == "move" || verb == "cut") {
        if (a.size() < 4)
            return 2;
        fastops::Unit u;
        u.src = a[2];
        u.dst = a[3];
        fastops::Verify verify = fastops::Verify::Quick;
        for (size_t i = 4; i < a.size(); ++i) {
            const std::string w = narrow(a[i]);
            if (w == "replace")
                u.replace = true;
            else if (w == "verify" && i + 1 < a.size())
                verify = (fastops::Verify)std::atoi(narrow(a[++i]).c_str());
            else if (verb == "cut")
                g_cut_at = std::strtoull(w.c_str(), nullptr, 10);
        }
        fastops::Transfer t({ u }, verb == "move", verify, FX_T("test"), control());
        return run(t);
    }
    if (verb == "delete") {
        std::vector<PathStr> paths(a.begin() + 2, a.end()), left;
        fastops::delete_permanent(paths, control(), left);
        for (const PathStr& l : left)
            say("left", l);
        std::printf("deleted, %zu left\n", left.size());
        return 0;
    }
    if (verb == "resume" || verb == "forget") {
        const std::vector<fastops::Interrupted> found = fastops::interrupted([](unsigned long) { return false; });
        std::printf("interrupted %zu\n", found.size());
        for (const fastops::Interrupted& i : found) {
            std::printf("job move %d files %zu units %zu (done some: %d)\n", (int)i.move, i.files, i.units.size(), (int)(i.done > 0));
            if (verb == "forget") {
                fastops::forget(i.journal);
                continue;
            }
            std::unique_ptr<fastops::Transfer> t = fastops::Transfer::resume(i.journal, control());
            if (!t) {
                std::printf("not resumed\n");
                continue;
            }
            run(*t);
        }
        return 0;
    }
    return 2;
}
