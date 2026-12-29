// The question a failed change asks -- see ask_posix.h.
#include "src/posix/ask_posix.h"

#include "src/bridge.h"
#include "src/jobs.h"
#include "src/posix/os_posix.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_log.h"

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>

namespace fx {
namespace pask {

namespace {

struct Question
{
    std::string title, text, why;
    bool        can_elevate = false, can_skip = false;
    std::mutex              m;
    std::condition_variable cv;
    bool                    answered = false;
    int                     choice   = kCancel;
};

// Frame thread: those waiting, the first one shown.
std::deque<std::shared_ptr<Question>> g_asked;

void show()
{
    if (g_asked.empty()) {
        ui::Ops::set_failing(false);
        return;
    }
    const Question& q = *g_asked.front();
    ui::Ops::set_failTitle(q.title);
    ui::Ops::set_failText(q.text);
    ui::Ops::set_failWhy(q.why);
    ui::Ops::set_failElevate(q.can_elevate);
    ui::Ops::set_failSkip(q.can_skip);
    ui::Ops::set_failSerial(ui::Ops::failSerial() + 1);
    ui::Ops::set_failing(true);
}

// FILO_FAIL_ANSWERS="1,2,-1": the answers given unasked, in turn (a test's:
// nobody is there to press a button).
bool scripted(int& choice)
{
    static std::mutex  m;
    static std::string left = os::env("FILO_FAIL_ANSWERS");
    std::lock_guard<std::mutex> g(m);
    if (left.empty())
        return false;
    const size_t cut = left.find(',');
    choice           = atoi(left.substr(0, cut).c_str());
    left             = cut == std::string::npos ? std::string() : left.substr(cut + 1);
    return true;
}

} // namespace

std::string words(int error)
{
    const PathStr w = os::error_words(os::error_of(error));
    if (!w.empty())
        return w;
    char        buf[256] = {};
    const char* said     = buf;
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
    said = ::strerror_r(error, buf, sizeof buf);
#else
    if (::strerror_r(error, buf, sizeof buf) != 0)
        buf[0] = 0;
#endif
    return said && *said ? std::string(said) : "error " + std::to_string(error);
}

int ask(const std::string& title, const std::string& text, const std::string& why, bool can_elevate, bool can_skip,
        const std::atomic<bool>* cancel)
{
    int choice = kCancel;
    if (scripted(choice)) {
        dil::log_info("filo", "asked: %s (%s) -> %d", text.c_str(), why.c_str(), choice);
        return choice;
    }
    auto q         = std::make_shared<Question>();
    q->title       = title;
    q->text        = text;
    q->why         = why;
    q->can_elevate = can_elevate;
    q->can_skip    = can_skip;
    dil::post([q] {
        g_asked.push_back(q);
        if (g_asked.size() == 1)
            show();
    });
    std::unique_lock<std::mutex> lk(q->m);
    while (!q->answered) {
        q->cv.wait_for(lk, std::chrono::milliseconds(200));
        if (!q->answered && cancel && cancel->load()) {
            lk.unlock();
            dil::post([q] {
                for (size_t i = 0; i < g_asked.size(); ++i)
                    if (g_asked[i] == q) {
                        g_asked.erase(g_asked.begin() + (long)i);
                        if (i == 0)
                            show();
                        break;
                    }
            });
            return kCancel;
        }
    }
    return q->choice;
}

void answer(int choice)
{
    if (g_asked.empty())
        return;
    const std::shared_ptr<Question> q = g_asked.front();
    g_asked.pop_front();
    {
        std::lock_guard<std::mutex> g(q->m);
        q->choice   = choice;
        q->answered = true;
    }
    q->cv.notify_all();
    show();
}

Doer::Result Doer::run(const std::string& text, const std::function<int()>& plain,
                       const std::function<int(pfile::Elevated&)>& root)
{
    auto denied = [](int e) { return e == EACCES || e == EPERM; };
    int  e      = plain();
    std::string trouble;   // why the helper did not start, said with the question
    for (;;) {
        // Once the user has let the helper start, what they may not do goes to it unasked.
        if (denied(e) && root_.ok())
            e = root(root_);
        if (e == 0)
            return Ok;
        if (e == ECANCELED || (cancel_ && cancel_->load()))
            return Cancelled;
        if (first_error_ == 0)
            first_error_ = e;
        if (skip_all_) {
            ++skipped_;
            return Skipped;
        }
        const bool offer = denied(e) && !no_root_ && !root_.ok();
        const int  c     = ask(title_, text, trouble.empty() ? words(e) : words(e) + " (" + trouble + ")", offer, can_skip_, cancel_);
        trouble.clear();
        switch (c) {
        case kRetry: e = plain(); break;
        case kAsRoot: {
            PathStr why;
            if (root_.open(why))
                e = root(root_);
            else {
                // Not offered again only where there is nothing to ask with.
                // A prompt dismissed, or a password mistyped, took the offer
                // away for the rest of the job: the job had to be cancelled
                // and begun again to get it back.
                no_root_ = root_.never();
                trouble  = why;
            }
            break;
        }
        case kSkipAll: skip_all_ = true; [[fallthrough]];
        case kSkip:
            ++skipped_;
            return Skipped;
        default: return Cancelled;
        }
    }
}

} // namespace pask

namespace jobs {
void fail_answer(int choice) { pask::answer(choice); }
} // namespace jobs
} // namespace fx
