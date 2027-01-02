// The undo journal's dealing of steps (src/journal.h), as plain work on lists:
// what an undo that worked in part leaves where, what a redo that did not
// finish still owes, and which of the oldest steps are let go.
// tests/journal_steps_test.cpp.
#pragma once

#include "src/journal.h"

#include <unordered_set>
#include <vector>

namespace fx {
namespace journal {

inline PathStr step_key(PathStr s)
{
    os::name_key(s);
    return s;
}

// A pair, as a redo's and the step's are matched: by its source (a copy's
// may be made under another name the second time), a new item by itself.
inline PathStr pair_key(const Pair& p) { return step_key(p.from.empty() ? p.to : p.from); }

// An undone step's pairs dealt out by what its job said: those it undid
// (`done`) go to the redo list, those no longer there (`gone`) are dropped,
// the rest stay to be tried again. Each is named by the path the undo acted
// on: the pair's `from` with `by_src` (a delete, a properties change), else
// its `to`. Names are told apart as the system tells them.
struct Dealt
{
    std::vector<Pair> redone, left;
    size_t            dropped = 0;
};
inline Dealt deal(std::vector<Pair> all, bool by_src, const std::vector<PathStr>& done, const std::vector<PathStr>& gone)
{
    std::unordered_set<PathStr> did, lost;
    for (const PathStr& d : done)
        did.insert(step_key(d));
    for (const PathStr& g : gone)
        lost.insert(step_key(g));
    Dealt out;
    for (Pair& p : all) {
        const PathStr k = step_key(by_src ? p.from : p.to);
        if (did.count(k))
            out.redone.push_back(std::move(p));
        else if (lost.count(k))
            ++out.dropped;
        else
            out.left.push_back(std::move(p));
    }
    return out;
}

// What a redo that did not finish still owes: the pairs whose pair_key() is
// not among `did`.
inline std::vector<Pair> not_done(std::vector<Pair> all, const std::unordered_set<PathStr>& did)
{
    std::vector<Pair> left;
    for (Pair& p : all)
        if (!did.count(pair_key(p)))
            left.push_back(std::move(p));
    return left;
}

// How many of the oldest steps go, given each step's count of pairs (oldest
// first): past `most_steps` steps, or past `most_pairs` pairs in all. The
// newest always stays.
inline size_t oldest_to_drop(const std::vector<size_t>& pair_counts, size_t most_steps, size_t most_pairs)
{
    size_t pairs = 0;
    for (const size_t n : pair_counts)
        pairs += n;
    size_t drop = 0;
    while (pair_counts.size() - drop > 1 && (pair_counts.size() - drop > most_steps || pairs > most_pairs))
        pairs -= pair_counts[drop++];
    return drop;
}

} // namespace journal
} // namespace fx
