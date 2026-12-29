// What src/listing.cpp asks of the rest of the app, for the tests: "nothing
// is marked", and "no path is a phone's".

#include "src/marks.h"
#include "src/mtp.h"

namespace fx {
namespace marks {
// (src/listing.cpp's sort by the Mark column.)
bool has(const Listing&, uint32_t) { return false; }
void fill(const Listing&, std::vector<uint8_t>&) {}
} // namespace marks
namespace mtp {
bool is_mtp(const PathStr&) { return false; }
bool split(const PathStr&, Where&) { return false; }
} // namespace mtp
} // namespace fx
