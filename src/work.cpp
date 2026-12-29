// See src/work.h. The one file with both systems' way to start a thread: the
// rest of it is the same, and it is twenty lines.
#include "src/work.h"

#include "dil/runtime/dil_log.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>

#include <cerrno>
#endif

#include <atomic>
#include <chrono>
#include <string>
#include <utility>

namespace fx {
namespace work {

namespace {

struct Task
{
    const char*           name = "";
    std::function<void()> fn;
    Kind                  kind = Free;
    int                   slot = -1;   // its place in g_names, -1 none free
};

std::atomic<long> g_free{ 0 };   // Free work running
std::atomic<long> g_kept{ 0 };   // Kept work running
std::atomic<bool> g_ending{ false };

// The names of the work running now, for finish()'s line in the log: a few
// places, each taken by a compare-and-swap (no lock a worker could hold as
// the process ends). Work that finds none free runs all the same, unnamed.
constexpr int            kNames = 64;
std::atomic<const char*> g_names[kNames];

int take_slot(const char* name)
{
    for (int i = 0; i < kNames; ++i) {
        const char* none = nullptr;
        if (g_names[i].compare_exchange_strong(none, name))
            return i;
    }
    return -1;
}

std::atomic<long>& count_of(Kind kind) { return kind == Kept ? g_kept : g_free; }

void body(Task* t)
{
    t->fn();
    t->fn = nullptr;   // what it captured, let go on this thread, before it is counted out
    if (t->slot >= 0)
        g_names[t->slot].store(nullptr);
    count_of(t->kind).fetch_sub(1);
    delete t;
}

#ifdef _WIN32
DWORD WINAPI entry(void* param)
{
    body(static_cast<Task*>(param));
    return 0;
}

// 0 when the thread was started, else the system's error.
unsigned long start(Task* t)
{
    const HANDLE h = ::CreateThread(nullptr, 0, &entry, t, 0, nullptr);
    if (!h)
        return ::GetLastError() ? ::GetLastError() : 1;
    ::CloseHandle(h);
    return 0;
}

void nap() { ::Sleep(10); }
#else
void* entry(void* param)
{
    body(static_cast<Task*>(param));
    return nullptr;
}

unsigned long start(Task* t)
{
    pthread_t th;
    const int err = pthread_create(&th, nullptr, &entry, t);
    if (err)
        return (unsigned long)err;
    pthread_detach(th);
    return 0;
}

void nap() { usleep(10 * 1000); }
#endif

} // namespace

bool run(const char* name, std::function<void()> task, Kind kind)
{
    if (!task)
        return false;
    if (g_ending.load()) {
        dil::log_info("filo", "work: %s not started: Filo is ending", name);
        return false;
    }
    Task* t = new Task;
    t->name = name;
    t->fn   = std::move(task);
    t->kind = kind;
    t->slot = take_slot(name);
    // Counted before it runs: finish() must not see "none" between the start
    // and the thread's first instruction.
    count_of(kind).fetch_add(1);
    if (const unsigned long err = start(t)) {
        count_of(kind).fetch_sub(1);
        if (t->slot >= 0)
            g_names[t->slot].store(nullptr);
        delete t;
        dil::log_info("filo", "work: %s could not be started (error %lu): skipped", name, err);
        return false;
    }
    return true;
}

int running() { return (int)(g_free.load() + g_kept.load()); }

bool ending() { return g_ending.load(); }

void finish(unsigned wait_ms)
{
    g_ending.store(true);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    while (g_kept.load() > 0 && std::chrono::steady_clock::now() < until)
        nap();
    const long kept = g_kept.load();
    if (kept <= 0)
        return;
    std::string names;
    for (const auto& n : g_names)
        if (const char* name = n.load())
            names += (names.empty() ? "" : ", ") + std::string(name);
    dil::log_info("filo", "work: %ld piece(s) of kept work still running after %u ms as Filo ends (running now: %s)", kept,
                  wait_ms, names.c_str());
}

} // namespace work
} // namespace fx
