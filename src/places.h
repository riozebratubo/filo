// The places there are to browse from: what the tree's first section lists
// under its heading (after Overview) -- the drives on Windows; the user's own
// folders, the tree's root and the volumes mounted elsewhere. One
// implementation per system (src/win/places_win.cpp, ...). Nothing here asks
// a disk that can be slow to answer: any thread.
#pragma once

#include "src/os.h"

#include <vector>

namespace fx {
namespace places {

struct Root
{
    PathStr path;    // where its row goes ("C:\")
    PathStr label;   // what its row says ("C:")
};

// The section's heading ("This PC").
const Char* heading();

// Its rows, in the order they are shown.
std::vector<Root> roots();

} // namespace places
} // namespace fx
