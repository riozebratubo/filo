// The About page -- see about.h.

#include "src/about.h"

#include "src/bridge.h"
#include "src/config.h"
#include "src/listing.h"
#include "src/mtp.h"

// The app's name and version, from Manifest.json (dil_app() writes this header).
#if defined(__has_include)
#if __has_include("dil_windows_app.h")
#include "dil_windows_app.h"
#endif
#endif
#ifndef DIL_WIN_APP_NAME
#define DIL_WIN_APP_NAME "Filo"
#endif
#ifndef DIL_WIN_VERSION
#define DIL_WIN_VERSION FILO_VERSION   // (CMakeLists.txt)
#endif

#include <cstdio>
#include <string>
#include <vector>

namespace fx {
namespace about {
namespace {

enum Kind { Title = 0, Heading = 1, Fact = 2, Licence = 3 };

dil::VecModel<ui::AboutRow> g_rows;
bool                        g_made = false;
int                         g_memory = -1;    // the rows the refresh rewrites
int                         g_windows = -1;
std::string                 g_devices;        // the Devices section as made: made again when it changes

ui::AboutRow row(int kind, const std::string& label, const std::string& text, const std::string& path = std::string())
{
    ui::AboutRow r;
    r.kind  = kind;
    r.label = label;
    r.text  = text;
    r.path  = path;
    return r;
}

fx::PathStr exe_path() { return os::exe_path(); }

fx::PathStr folder_of(const fx::PathStr& path)
{
    const size_t slash = path.find_last_of(fx::kSep);
    return slash == fx::PathStr::npos ? path : path.substr(0, slash);
}

// 1234567 -> "1,234,567".
std::string grouped(unsigned long long v)
{
    std::string digits = std::to_string(v), out;
    for (size_t k = 0; k < digits.size(); ++k) {
        if (k && (digits.size() - k) % 3 == 0)
            out += ',';
        out += digits[k];
    }
    return out;
}

std::string kb(unsigned long long bytes) { return grouped((bytes + 1023) / 1024) + " KB"; }

std::string mb(unsigned long long bytes)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    return buf;
}

// When the exe was written: the build that made it (a copy keeps the time).
// In local time as the list shows it (utc_to_local: as it was on that date;
// FileTimeToLocalFileTime gave today's offset, an hour off the list's in the
// other half of the year).
std::string built_text(const os::Info& a)
{
    os::DateTime t;
    if (!os::utc_to_local(a.mtime, t))
        return std::string();
    static const char* const kMonths[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    char buf[64];
    std::snprintf(buf, sizeof buf, "%d %s %d, %02d:%02d", t.day, kMonths[(t.month + 11) % 12], t.year, t.hour, t.minute);
    return buf;
}

unsigned long long exe_size(const os::Info& a) { return (unsigned long long)a.size; }

// The system's name and version (os.h: on Windows, "Windows 11 Pro 25H2 (build 26300.1234)").
std::string windows_text() { return os::system_text(); }

std::string memory_text()
{
    uint64_t priv = 0, resident = 0;
    if (!os::memory_use(priv, resident))
        return std::string();
    return mb(priv) + " private, " + mb(resident) + " in RAM";
}

std::string windows_open_text()
{
    const int n = bridge::open_windows();
    return std::to_string(n) + (n == 1 ? " window" : " windows");
}

// A file Filo keeps, or that it is not written yet.
std::string kept(const fx::PathStr& folder, const fx::Char* name)
{
    const fx::PathStr path = folder + FX_SEP + name;
    if (os::attrs(long_path(path)) == os::kAttrNone)
        return narrow(path) + "  (not written yet)";
    return narrow(path);
}

// ---- the licences --------------------------------------------------------------

// The MIT License's terms, the same under every copyright line below.
#define FX_MIT_TERMS \
    "Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated " \
    "documentation files (the \"Software\"), to deal in the Software without restriction, including without limitation " \
    "the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to " \
    "permit persons to whom the Software is furnished to do so, subject to the following conditions:\n" \
    "\n" \
    "The above copyright notice and this permission notice shall be included in all copies or substantial portions of " \
    "the Software.\n" \
    "\n" \
    "THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO " \
    "THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE " \
    "AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, " \
    "TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE " \
    "SOFTWARE."

// Filo's own: the LICENSE file at the repository's root says the same.
const char kFiloLicence[] =
    "Copyright (c) 2026 riozebratubo\n"
    "\n"
    FX_MIT_TERMS;

// The framework Filo is built with.
const char kDilLicence[] =
    "Copyright (c) 2026 riozebratubo\n"
    "\n"
    FX_MIT_TERMS;

const char kZstdLicence[] =
    "Copyright (c) Meta Platforms, Inc. and affiliates. All rights reserved.\n"
    "\n"
    "Redistribution and use in source and binary forms, with or without modification,\n"
    "are permitted provided that the following conditions are met:\n"
    "\n"
    " * Redistributions of source code must retain the above copyright notice, this\n"
    "   list of conditions and the following disclaimer.\n"
    "\n"
    " * Redistributions in binary form must reproduce the above copyright notice,\n"
    "   this list of conditions and the following disclaimer in the documentation\n"
    "   and/or other materials provided with the distribution.\n"
    "\n"
    " * Neither the name Facebook, nor Meta, nor the names of its contributors may\n"
    "   be used to endorse or promote products derived from this software without\n"
    "   specific prior written permission.\n"
    "\n"
    "THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS \"AS IS\" AND\n"
    "ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED\n"
    "WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE\n"
    "DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR\n"
    "ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES\n"
    "(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;\n"
    "LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON\n"
    "ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT\n"
    "(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS\n"
    "SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.\n";

const char kMinizLicence[] =
    "Copyright 2013-2014 RAD Game Tools and Valve Software\n"
    "Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC\n"
    "\n"
    "All Rights Reserved.\n"
    "\n"
    FX_MIT_TERMS;

// src/fastops.cpp: Filo's own copy / move engine and parallel delete, ported to C++.
const char kRustyfilesLicence[] =
    "Copyright (c) 2026 \xC3\x96zer G\xC3\xBCzel (gelenmedya)\n"
    "\n"
    FX_MIT_TERMS;

const char kStbLicence[] =
    "By Sean Barrett. Available under two licences -- choose whichever you prefer.\n"
    "\n"
    "Alternative A - MIT License. Copyright (c) 2017 Sean Barrett. Permission is hereby granted, free of charge, to any "
    "person obtaining a copy of this software and associated documentation files (the \"Software\"), to deal in the "
    "Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, "
    "distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished "
    "to do so, subject to the following conditions: The above copyright notice and this permission notice shall be "
    "included in all copies or substantial portions of the Software. THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT "
    "WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS "
    "FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY "
    "CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN "
    "CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.\n"
    "\n"
    "Alternative B - Public Domain (www.unlicense.org). This is free and unencumbered software released into the public "
    "domain. Anyone is free to copy, modify, publish, use, compile, sell, or distribute this software, either in source "
    "code form or as a compiled binary, for any purpose, commercial or non-commercial, and by any means.\n"
    "\n"
    "The copies built into Filo carry downstream bug and warning fixes, covered by the MIT License, Copyright (c) "
    "2014-2025 Omar Cornut, on the same terms as above.";

// DIL's letter case and grapheme tables (dil/runtime/dil_unicode_tables.h).
const char kUnicodeLicence[] =
    "UNICODE LICENSE V3\n\n"
    "COPYRIGHT AND PERMISSION NOTICE\n\n"
    "Copyright \xC2\xA9 1991-2026 Unicode, Inc.\n\n"
    "NOTICE TO USER: Carefully read the following legal agreement. BY DOWNLOADING, INSTALLING, COPYING OR "
    "OTHERWISE USING DATA FILES, AND/OR SOFTWARE, YOU UNEQUIVOCALLY ACCEPT, AND AGREE TO BE BOUND BY, ALL OF THE "
    "TERMS AND CONDITIONS OF THIS AGREEMENT. IF YOU DO NOT AGREE, DO NOT DOWNLOAD, INSTALL, COPY, DISTRIBUTE OR "
    "USE THE DATA FILES OR SOFTWARE.\n\n"
    "Permission is hereby granted, free of charge, to any person obtaining a copy of data files and any "
    "associated documentation (the \"Data Files\") or software and any associated documentation (the "
    "\"Software\") to deal in the Data Files or Software without restriction, including without limitation the "
    "rights to use, copy, modify, merge, publish, distribute, and/or sell copies of the Data Files or Software, "
    "and to permit persons to whom the Data Files or Software are furnished to do so, provided that either (a) "
    "this copyright and permission notice appear with all copies of the Data Files or Software, or (b) this "
    "copyright and permission notice appear in associated Documentation.\n\n"
    "THE DATA FILES AND SOFTWARE ARE PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, "
    "INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND "
    "NONINFRINGEMENT OF THIRD PARTY RIGHTS.\n\n"
    "IN NO EVENT SHALL THE COPYRIGHT HOLDER OR HOLDERS INCLUDED IN THIS NOTICE BE LIABLE FOR ANY CLAIM, OR ANY "
    "SPECIAL INDIRECT OR CONSEQUENTIAL DAMAGES, OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR "
    "PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN "
    "CONNECTION WITH THE USE OR PERFORMANCE OF THE DATA FILES OR SOFTWARE.\n\n"
    "Except as contained in this notice, the name of a copyright holder shall not be used in advertising or "
    "otherwise to promote the sale, use or other dealings in these Data Files or Software without prior written "
    "authorization of the copyright holder.";

// The Devices heading and a row for each phone or camera connected now.
std::vector<ui::AboutRow> device_rows()
{
    std::vector<ui::AboutRow>      rows;
    if (!os::caps().devices)   // no section where Filo reads none
        return rows;
    const std::vector<mtp::Device> devices = mtp::devices();
    rows.push_back(row(Heading, "Devices", devices.empty() ? "No phone or camera is connected by USB now."
                                                           : "Read and written by Filo itself (MTP), not by Windows' Explorer."));
    for (const mtp::Device& d : devices) {
        std::string text = narrow(d.manufacturer + (d.manufacturer.empty() || d.model.empty() ? FX_T("") : FX_T(" ")) + d.model);
        text += text.empty() ? "" : "  -  ";
        text += std::to_string(d.storages.size()) + (d.storages.size() == 1 ? " storage" : " storages");
        text += d.partial_read && d.partial_write ? ", copies in chunks both ways"
              : d.partial_read                    ? ", copies from it in chunks"
                                                  : ", whole files at a time";
        if (!d.note.empty())
            text += "  -  " + narrow(d.note);
        rows.push_back(row(Fact, narrow(d.name), text));
    }
    return rows;
}

std::string signature(const std::vector<ui::AboutRow>& rows)
{
    std::string sig;
    for (const ui::AboutRow& r : rows)
        sig += r.label + '|' + r.text + '|';
    return sig;
}

void make()
{
    std::vector<ui::AboutRow> rows;
    const fx::PathStr exe      = exe_path();
    const fx::PathStr exe_dir  = folder_of(exe);
    const fx::PathStr  folder   = cfg::folder();
    // (Portable: the settings are where a portable Filo's would be -- beside
    // the program, or what the system has for that: src/os.h portable_folder().)
    const fx::PathStr  beside   = os::portable_folder(exe_dir);
    const bool         portable = !beside.empty() && fx::ticmp(folder.c_str(), beside.c_str()) == 0;
    // The exe's time and size, asked once (they were asked apart, the exe's path each time).
    os::Info   exe_data;
    const bool exe_known = !exe.empty() && os::stat(long_path(exe), exe_data);

    std::string line = std::string("Version ") + DIL_WIN_VERSION;
    const std::string built = exe_known ? built_text(exe_data) : std::string();
    if (!built.empty())
        line += "  -  built " + built;
    rows.push_back(row(Title, DIL_WIN_APP_NAME, line + os::worded("\nA fast, lean file explorer for {system}")));

    rows.push_back(row(Heading, "Where things are kept", portable
        ? "Portable: settings.json is beside the program, so everything is kept there."
        : os::words().kept));
    rows.push_back(row(Fact, "Program", narrow(exe), narrow(exe_dir)));
    rows.push_back(row(Fact, "Settings folder", narrow(folder), narrow(folder)));
    rows.push_back(row(Fact, "Settings", kept(folder, FX_T("settings.json"))));
    rows.push_back(row(Fact, "Windows and folders", kept(folder, FX_T("session.json"))));
    // (The Sessions menu, src/sessions.cpp: left out of this list when it came.)
    rows.push_back(row(Fact, "Saved sessions", kept(folder, FX_T("sessions.json"))));
    rows.push_back(row(Fact, "Keys", kept(folder, FX_T("keys.json"))));
    rows.push_back(row(Fact, "Commands", kept(folder, FX_T("commands.json"))));
    // Every setting that changed, when and by what (src/config.cpp journal()):
    // what to read when one changed unasked.
    rows.push_back(row(Fact, "Settings changes", kept(folder, FX_T("settings-changes.log"))));
    // Filo's own copies and moves, step by step, while they run: what an
    // Interrupted one resumes from (src/fastops.h; the folder is made at start).
    {
        const fx::PathStr jobs = folder + FX_SEP FX_T("jobs");
        rows.push_back(row(Fact, "Copy and move journals", narrow(jobs), narrow(jobs)));
    }
    // Only there while something is to clean up after a Filo that was killed
    // (or while an extract or a phone copy runs): its absence is the usual.
    {
        const fx::PathStr pending = folder + FX_SEP FX_T("pending.json");
        rows.push_back(row(Fact, "Left to clean up",
                           narrow(pending) + (os::attrs(long_path(pending)) == os::kAttrNone
                                                  ? "  (nothing now)" : "")));
        // Phone items a copy over them set aside (src/mtp.h keep_asides): only
        // while such a copy runs, or after one broke off until put back.
        const fx::PathStr asides = folder + FX_SEP FX_T("device-asides.txt");
        rows.push_back(row(Fact, "Left to put back on a device",
                           narrow(asides) + (os::attrs(long_path(asides)) == os::kAttrNone
                                                 ? "  (nothing now)" : "")));
    }

    rows.push_back(row(Heading, "This computer", std::string()));
    rows.push_back(row(Fact, os::words().system, windows_text()));
    rows.push_back(row(Fact, "Program size", kb(exe_known ? exe_size(exe_data) : 0)));
    g_memory = (int)rows.size();
    rows.push_back(row(Fact, "Memory in use", memory_text()));
    g_windows = (int)rows.size();
    rows.push_back(row(Fact, "Windows open", windows_open_text()));

    // Phones and cameras (src/mtp.h), as Filo's own engine sees them.
    const std::vector<ui::AboutRow> devices = device_rows();
    rows.insert(rows.end(), devices.begin(), devices.end());
    g_devices = signature(devices);

    rows.push_back(row(Heading, "Licence", "Filo is open source."));
    rows.push_back(row(Licence, DIL_WIN_APP_NAME "  -  MIT License", kFiloLicence));

    rows.push_back(row(Heading, "Third-party code", "Built into Filo, with their licences."));
    rows.push_back(row(Licence, "DIL (the framework Filo is built with)  -  MIT License", kDilLicence));
    rows.push_back(row(Licence, "miniz 3.0.2  -  MIT License", kMinizLicence));
    rows.push_back(row(Licence, "Zstandard 1.5.7 (its decoder: an AppImage's icon)  -  BSD License", kZstdLicence));
    rows.push_back(row(Licence, "stb_truetype and stb_rect_pack  -  MIT License or Public Domain", kStbLicence));
    rows.push_back(row(Licence, "rustyfiles (its copy, move and delete engines, ported to C++)  -  MIT License", kRustyfilesLicence));
    rows.push_back(row(Licence, "Unicode data (letter case and grapheme tables)  -  Unicode License v3", kUnicodeLicence));
    // What this system's Filo has besides (src/os.h notices(): none on Windows).
    {
        int               count = 0;
        const os::Notice* more  = os::notices(count);
        for (int k = 0; k < count; ++k)
            rows.push_back(row(Licence, more[k].label,
                               more[k].mit ? std::string(more[k].text) + "\n\n" FX_MIT_TERMS : std::string(more[k].text)));
    }

    g_rows.assign(std::move(rows));
    g_made = true;
}

void set_text(int index, const std::string& text)
{
    if (index < 0 || index >= (int)g_rows.rows().size() || g_rows.rows()[index].text == text)
        return;
    ui::AboutRow r = g_rows.rows()[index];
    r.text = text;
    g_rows.set(index, r);
}

} // namespace

dil::Model<ui::AboutRow>* rows()
{
    if (!g_made)
        make();
    return &g_rows;
}

void refresh()
{
    if (!g_made) {
        make();
        return;
    }
    set_text(g_memory, memory_text());
    set_text(g_windows, windows_open_text());
    // A phone plugged in or out since the page was made (it stayed as at first).
    if (signature(device_rows()) != g_devices)
        make();
}

std::string version() { return DIL_WIN_VERSION; }

} // namespace about
} // namespace fx
