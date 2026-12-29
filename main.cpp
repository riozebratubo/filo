// Filo: a file explorer for Windows, Linux and macOS. One process for every window: started
// again, Filo.exe asks the one that is running for a window and exits.
// ui/browser.dil is a window; ui/main.dil the host that makes them (the app's
// own window, never shown); src/bridge.h the C++ under both.
//
//     filo.exe                 a window on the start folder
//     filo.exe D:\dev          a window on that folder (a file: on its folder,
//                              the file selected)
//     filo.exe D:\a D:\b\x D:\b\y   several: a window a folder, the files of one
//                              folder selected together
//     filo.exe D:\a --min D:\b    the path after --min opens minimised
//     filo.exe --all-min D:\a D:\b   all of them do

#ifndef _WIN32
#include <unistd.h>

#include <cstdio>
#endif
#include "dil/app/dil_app.h"
#include "dil/runtime/dil_log.h"

#include "main.dil.h"
#include "src/bridge.h"
#include "src/work.h"

#include "dil/runtime/dil.h"

#include <cstdlib>
#include <string>

// FILO_<name>.
static const char* env_of(const char* name)
{
    return std::getenv((std::string("FILO_") + name).c_str());
}

int dil_main(dil::Application& app)
{
    // FILO_TRACE=1: the lists' own account of presses and drags, in the log
    // (what took the pointer when a drag of rows did not start).
    if (const char* t = env_of("TRACE"); t && *t == '1')
        dil::set_flick_trace([](const char* line) { dil::log_info("flick", "%s", line); });
    // FILO_PAINT=nocache: every frame painted afresh (DIL's paint caching off);
    // FILO_PAINT=check: replays compared with a fresh painting, mismatches logged.
    if (const char* pm = env_of("PAINT"))
    {
        if (std::string(pm) == "nocache")
            dil::set_paint_caching(false);
        else if (std::string(pm) == "check")
            dil::set_paint_check(true);
    }
    if (!fx::bridge::start())
        return 0;   // the running Filo opens the window
    const int code = app.run<ui::FiloHost>();
    fx::bridge::ended();
    // One of Filo's own files still being written off the frame thread (the
    // session, the marks) given a moment to end; no work starts from here on
    // (src/work.h).
    fx::work::finish();
#ifndef _WIN32
    // Ended here, not by a return: the workers that wait for work for as long
    // as Filo runs (the hashes', the tree's, the sizes') wait on condition
    // variables that are globals, and pthread's destroy of one that is waited
    // on never comes back. Everything Filo keeps is written by now.
    fflush(nullptr);
    _exit(code);
#endif
    return code;
}
