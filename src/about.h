// The settings window's About page: what Filo is, where it keeps its files,
// facts about this computer and this process, Filo's licence and those of the
// code linked in that is not its own. One list of rows (AboutRow, globals.dil);
// the live ones (memory, windows open) are refreshed while the page shows.
#pragma once

#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

namespace fx {
namespace about {

// The page's rows, made the first time they are asked for.
dil::Model<ui::AboutRow>* rows();

// Reads the live facts again; only the rows that changed are said.
void refresh();

// Filo's version, as Manifest.json has it ("1.1.0").
std::string version();

} // namespace about
} // namespace fx
