// What src/listing.cpp's shared half asks of the system's half
// (src/win/listing_win.cpp, ...), beside what src/listing.h declares for
// everyone (enumerate, visit_dir, long_path, make_folders, save_file, the
// local time and the temporary files).
#pragma once

#include "src/os.h"

namespace fx {

// The two tables names are compared and ordered by, one entry for each code
// unit (65,536 of them): `upper`, the unit in upper case as the system's own
// case-insensitive names fold it; `order`, that and a letter with an accent as
// the letter under it. Called once, by listing_init().
void listing_tables(Char* upper, Char* order);

} // namespace fx
