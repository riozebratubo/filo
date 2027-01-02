// Filo's settings: one table of what can be set (config.cpp), kept as readable
// JSON -- settings.json in %APPDATA%\Filo\<the exe's folder as one name, as
// D-apps-Filo>, or beside Filo.exe when one is there (a portable copy). Each
// change is also written to settings-changes.log there, with what made it. The settings window is drawn from the same table,
// so a setting is written once. A change is applied at once, to every window,
// and saved; the file edited by hand while Filo runs is read again.
#pragma once

#include "src/os.h"

#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include <functional>
#include <string>
#include <vector>

namespace fx {
namespace cfg {

// Reads the file (missing: the defaults) and starts watching it. Once, at start.
void load();

// Whether the file has been read (or there is none): until then the values are
// the defaults because another program holds it, not because they were set so.
bool was_read();

// The keys changed (src/keys.cpp): the hints that name an action's keys
// ("{keys:find}") are written again.
void keys_changed();

// A setting's value by its key ("list.rowHeight"); a choice is its index.
bool        b(const char* key);
int         i(const char* key);
// A number as itself: a one-decimal setting's tenths (i() gives 165) as 16.5.
double      f(const char* key);
std::string s(const char* key);
// A one-decimal setting's tenths as text ("16.5"), and typed text read back
// to tenths ("16,5" too); not a number: the lowest int.
std::string tenths_text(int v);
int         parse_tenths(const std::string& text);

// `why`: what changed it, for settings-changes.log ("settings: switch",
// "toolbar edit"...).
void set_bool(const std::string& key, bool v, const std::string& why = "app");
void set_int(const std::string& key, int v, const std::string& why = "app");
void set_text(const std::string& key, const std::string& v, const std::string& why = "app");
void reset_all();
// A change not yet saved (they are written 400 ms after the last), saved now.
// When Filo ends.
void flush();

// Called after any value changed (by the window, or the file), with its key;
// "" when all of them may have.
void on_change(std::function<void(const std::string& key)> fn);

// Where settings.json and session.json are (worked out on first use).
fx::PathStr folder();

// The settings window's list: the settings of the category picked, or with
// something typed in its search box, every one whose text holds it.
dil::Model<ui::SettingRow>* rows();
std::vector<std::string>    categories();
void                        show_category(const std::string& name);
void                        search(const std::string& text);

} // namespace cfg
} // namespace fx
