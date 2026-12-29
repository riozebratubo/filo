// Work off the frame thread (src/work.cpp): started and counted, the kept
// kind waited for as Filo ends, and none started after that. One test: the
// end is the process's, and nothing can come after it.

#include "dil/test/dil_test.h"

#include "src/work.h"

#include <atomic>
#include <chrono>
#include <thread>

namespace {

void nap(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// Waits until `done`, two seconds at most.
template <class F>
bool until(F done)
{
    for (int i = 0; i < 200 && !done(); ++i)
        nap(10);
    return done();
}

} // namespace

DIL_TEST(Work, started_counted_and_ended)
{
    using namespace fx;
    VERIFY(!work::ending());
    COMPARE(work::running(), 0);
    VERIFY(!work::run("test: nothing", nullptr));   // no task: not started

    // A piece of work runs, is counted while it does, and is counted out.
    std::atomic<bool> go{ false }, ran{ false };
    VERIFY(work::run("test: free", [&] {
        while (!go.load())
            nap(5);
        ran.store(true);
    }));
    COMPARE(work::running(), 1);
    go.store(true);
    VERIFY(until([&] { return ran.load() && work::running() == 0; }));

    // The end waits for the kept kind, not for the free one.
    std::atomic<bool> kept_done{ false }, free_stop{ false };
    VERIFY(work::run("test: kept", [&] {
        nap(300);
        kept_done.store(true);
    }, work::Kept));
    VERIFY(work::run("test: free, long", [&] {
        while (!free_stop.load())
            nap(5);
    }));
    const auto from = std::chrono::steady_clock::now();
    work::finish(3000);
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from);
    VERIFY(kept_done.load());          // waited for
    VERIFY(took.count() < 2500);       // ...and not for the free one, still running
    COMPARE(work::running(), 1);
    VERIFY(work::ending());

    // Nothing starts after the end.
    std::atomic<bool> late{ false };
    VERIFY(!work::run("test: late", [&] { late.store(true); }));
    nap(50);
    VERIFY(!late.load());

    free_stop.store(true);   // (the locals it reads outlive it)
    VERIFY(until([&] { return work::running() == 0; }));
}
