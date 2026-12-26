// The properties editor (round 2): the dates and
// attributes of the selected items -- created, modified, accessed; read-only,
// hidden, system, archive, not indexed; NTFS compressed, EFS encrypted; a cloud
// file kept on this device or not -- changed together, optionally for
// everything inside the selected folders too. Opened by "Edit properties..."
// in the row and tree menus and Alt+Enter; ui/tools.dil PropsWindow shows it.
// The change is a job (src/jobs.h, queued with the others) and one undo step.
//
// A date is written "2026-11-16 14:02:05" in local time. An attribute the
// items differ on shows partly checked, and stays as each has it unless set.
#pragma once

#include "src/os.h"

#include <string>
#include <vector>

namespace fx {
namespace props {

// Reads the items (full paths) into the Props global and opens the window.
void open(int pane, const std::vector<fx::PathStr>& paths);

// "2026-11-16 14:02:05" for now; whether a text is such a date.
std::string now_text();
bool        valid_date(const std::string& text);
// For the date picker: part `i` of a date text (0 year, 1 month 1..12, 2 day,
// 3 hour, 4 minute, 5 second; now's when the text is no date), and a text from them.
int         date_part(const std::string& text, int i);
std::string date_text(int year, int month, int day, int hour, int minute, int second);

// What the window says. A date is changed when its `set_` is on; an
// attribute state is 0 off, 1 on, 2 leave each as it is. `*_from`: that
// date is each item's own other date (0 created, 1 modified, 2 accessed) as
// it is before the change, in place of the text; -1 the text.
// Where os::caps().permissions, said right before apply(), which takes it:
// the mode's bits to switch on and off (the rest stay as each item has
// them), and the owner and group as written (a name or a number; "" or what
// was shown: no change). bit_state(): 0 off, 1 on, 2 the items differ.
void access(int mode_on, int mode_off, const std::string& owner, const std::string& group);
int  bit_state(int on, int mixed, int bit);
void apply(bool set_created, const std::string& created, bool set_modified, const std::string& modified, bool set_accessed,
           const std::string& accessed, int read_only, int hidden, int system, int archive, int not_indexed, int compressed,
           int encrypted, int pinned, bool recursive, int created_from, int modified_from, int accessed_from);

} // namespace props
} // namespace fx
