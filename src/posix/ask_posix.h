// A change on the disk that did not work, asked of the user: again, again as
// the administrator, without this item, or not at all. Asked from a worker
// (a job's thread, a quick operation's), which waits for the answer; the
// window is ui/progress.dil's FailWindow, one question at a time.
#pragma once

#include "src/posix/fileops_posix.h"

#include <atomic>
#include <functional>
#include <string>

namespace fx {
namespace pask {

const int kCancel = -1, kRetry = 0, kAsRoot = 1, kSkip = 2, kSkipAll = 3;

// Blocks for the answer. `cancel` turning true (the job cancelled from its
// row) takes the question away and answers kCancel.
int ask(const std::string& title, const std::string& text, const std::string& why, bool can_elevate, bool can_skip,
        const std::atomic<bool>* cancel);
// The window's answer (frame thread).
void answer(int choice);

// The changes of one operation, each tried and, when it fails, asked about:
// it keeps the helper that runs as root once the user has let it start, and
// "skip the rest" once that was the answer.
class Doer
{
public:
    enum Result { Ok, Skipped, Cancelled };

    Doer(std::string title, bool can_skip, const std::atomic<bool>* cancel)
        : title_(std::move(title)), can_skip_(can_skip), cancel_(cancel) {}

    // `text` says the change ("Could not copy "a.txt" to /etc"). `plain`
    // makes it as the user, `root` through the helper; each answers an errno.
    Result run(const std::string& text, const std::function<int()>& plain,
               const std::function<int(pfile::Elevated&)>& root);

    int    first_error() const { return first_error_; }
    size_t skipped() const { return skipped_; }
    bool   elevated() const { return root_.ok(); }

private:
    std::string              title_;
    bool                     can_skip_;
    const std::atomic<bool>* cancel_;
    pfile::Elevated          root_;
    bool                     no_root_  = false;   // nothing to ask for it with here: not offered again
    bool                     skip_all_ = false;
    int                      first_error_ = 0;
    size_t                   skipped_     = 0;
};

// What the system says of an errno, in its words.
std::string words(int error);

} // namespace pask
} // namespace fx
