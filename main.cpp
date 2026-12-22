// Filo: a file explorer for Windows. One process for every window: started
// again, Filo.exe asks the one that is running for a window and exits.
// ui/browser.dil is a window; ui/main.dil the host that makes them (the app's
// own window, never shown); src/bridge.h the C++ under both.
//
//     filo.exe                 a window on the start folder
//     filo.exe D:\dev          a window on that folder (a file: on its folder)

#include "dil/app/dil_app.h"
#include "dil/runtime/dil_log.h"

#include "main.dil.h"
#include "src/bridge.h"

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
    return app.run<ui::FiloHost>();
}
