// Filo's zip engine (src/zip.h) run from a command line, with nothing of the
// app around it: so what it makes and what it extracts can be compared before
// and after a change to it (tools/zip-test/run.ps1).
//
//   zip_test compress <zip> <source>... [level 0|1|2] [threads N] [strict] [cancel N]
//   zip_test extract  <zip> <dest> [strip] [threads N] [strict] [437] [cancel N]
//   zip_test top      <zip>
//
// strict: nowhere to list what is left out, so the first such item ends it.
// cancel N: keep_going answers false from its Nth asking on (0: from the first).
// What the engine answers is printed, one fact a line; the lists sorted, since
// extract()'s workers add to them in any order.

#include "src/listing.h"
#include "src/zip.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace fx;

namespace {

std::atomic<long long> g_asked{ 0 };
long long              g_cancel_at = -1;
std::atomic<uint64_t>  g_most{ 0 };
std::atomic<uint64_t>  g_total{ 0 };

zip::Control control(int threads)
{
    zip::Control c;
    c.threads    = threads;
    c.keep_going = [] {
        const long long n = g_asked++;
        return g_cancel_at < 0 || n < g_cancel_at;
    };
    c.progress = [](const PathStr&, uint64_t done, uint64_t total) {
        uint64_t was = g_most.load();
        while (done > was && !g_most.compare_exchange_weak(was, done)) {
        }
        g_total = total;
    };
    return c;
}

void list(const char* what, std::vector<PathStr> v)
{
    std::sort(v.begin(), v.end());
    for (const PathStr& p : v)
        std::printf("%s %s\n", what, narrow(p).c_str());
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::fprintf(stderr, "zip_test compress|extract|top <zip> ...\n");
        return 2;
    }
    listing_init();
    const std::string verb = argv[1];
    const PathStr     zip  = widen(argv[2]);
    if (verb == "top") {
        std::printf("single top folder %d\n", (int)zip::single_top_folder(zip));
        return 0;
    }
    std::vector<PathStr> names;
    int                  level = 1, threads = 0;
    bool                 strict = false, strip = false, oem = true;
    for (int i = 3; i < argc; ++i) {
        const std::string w = argv[i];
        if (w == "level" && i + 1 < argc)
            level = std::atoi(argv[++i]);
        else if (w == "threads" && i + 1 < argc)
            threads = std::atoi(argv[++i]);
        else if (w == "cancel" && i + 1 < argc)
            g_cancel_at = std::atoll(argv[++i]);
        else if (w == "strict")
            strict = true;
        else if (w == "strip")
            strip = true;
        else if (w == "437")
            oem = false;
        else
            names.push_back(widen(w));
    }
    zip::configure(level, oem);
    zip::Control         c = control(threads);
    PathStr              error;
    std::vector<PathStr> skipped, made;
    bool                 ok = false;
    if (verb == "compress")
        ok = zip::compress(names, zip, c, error, strict ? nullptr : &skipped);
    else if (verb == "extract" && names.size() == 1)
        ok = zip::extract(zip, names[0], strip, c, made, error, strict ? nullptr : &skipped);
    else
        return 2;
    std::printf("ok %d\n", (int)ok);
    if (!error.empty())
        std::printf("error %s\n", narrow(error).c_str());
    // (Of a run that was cancelled, how far it got depends on the threads' turns.)
    if (ok)
        std::printf("progress %llu of %llu\n", (unsigned long long)g_most.load(), (unsigned long long)g_total.load());
    list("skipped", skipped);
    list("made", made);
    return 0;
}
