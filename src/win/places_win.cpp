// The places to browse from on Windows (src/places.h): the drives, each by
// its letter.
#include "src/places.h"

namespace fx {
namespace places {

const Char* heading() { return L"This PC"; }

std::vector<Root> roots()
{
    std::vector<Root> out;
    for (const PathStr& d : os::drive_roots())
        out.push_back({ d, d.substr(0, 2) });
    return out;
}

} // namespace places
} // namespace fx
