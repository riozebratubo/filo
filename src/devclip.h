// Items of a phone or camera (src/mtp.h) handed to other programs and back:
// on the clipboard (Ctrl+C / Ctrl+X) and in a drag. Other programs get them
// as virtual files -- a FILEGROUPDESCRIPTORW and a FILECONTENTS stream each,
// as Explorer's own phone folder hands them over -- read through Filo'
// engine in large chunks, a chunk ahead. Filo's own windows get the device
// paths themselves (a format of Filo's own) and run their own job.
//
// The data object lives on a thread of its own, with its own message loop:
// another program reading a stream waits on that thread, never on a window's.
#pragma once

#include "src/os.h"

#include <functional>
#include <string>
#include <vector>

struct IDataObject;

namespace fx {
namespace devclip {

// Filo's own clipboard format: the device paths, one after the other.
unsigned format();

// A data object for `paths` (device items), as a reference the calling
// thread may use (and must Release). Null when it could not be made.
IDataObject* make(const std::vector<fx::PathStr>& paths, bool cut);

// `paths` on the clipboard, copied or cut. False when the clipboard could not
// be had (another program holding it): it keeps what it had.
bool to_clipboard(const std::vector<fx::PathStr>& paths, bool cut);

// The device paths a data object carries (Filo's own format); false for none.
bool paths_of(IDataObject* d, std::vector<fx::PathStr>& out, bool* cut = nullptr);

// The same from the clipboard.
bool from_clipboard(std::vector<fx::PathStr>& out, bool& cut);
bool on_clipboard();

// Filo ends: its object off the clipboard (another program could not read
// it once Filo is gone), the thread ended.
void shutdown();

// Windows' clipboard does not hand another process the streams of virtual
// files (only a drag does): another program pasting is given the items as
// ordinary files (CF_HDROP), copied first into a folder of their own --
// `render` does that copy (a job, with its progress and cancel) and says
// into which folder; called on a thread of its own (any), it waits for the
// copy -- the objects' thread meanwhile goes on serving Filo's windows.
using Render = std::function<bool(const std::vector<fx::PathStr>& paths, fx::PathStr& folder)>;
void set_renderer(Render render);

// That copy, whole, of what the clipboard holds now: its items (a paste in
// Filo copies those, not the device's again). False when there is none.
bool copied_files(std::vector<fx::PathStr>& out);

// The folder of that copy, "" when the clipboard holds no copied item of
// Filo's -- the copies of items no longer there may go.
fx::PathStr clipboard_folder();

} // namespace devclip
} // namespace fx
