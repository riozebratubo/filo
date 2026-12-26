// What src/fastops.cpp and the files under it ask of the rest of the app, for
// the test program: DIL's log (to stderr), and "no path is a phone's".

#include "src/marks.h"
#include "src/mtp.h"

#include "dil/runtime/dil_log.h"

#include <cstdarg>
#include <cstdio>

namespace dil {

void log_info(const char* tag, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    std::fprintf(stderr, "%s: ", tag);
    std::vfprintf(stderr, fmt, ap);
    std::fputc('\n', stderr);
    va_end(ap);
}

} // namespace dil

namespace fx {
namespace marks {
// (src/listing.cpp's sort by the Mark column: nothing is marked here.)
bool has(const Listing&, uint32_t) { return false; }
void fill(const Listing&, std::vector<uint8_t>&) {}
} // namespace marks
namespace mtp {
bool is_mtp(const PathStr&) { return false; }
bool split(const PathStr&, Where&) { return false; }
} // namespace mtp
} // namespace fx
