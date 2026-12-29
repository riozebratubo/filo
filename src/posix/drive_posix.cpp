// A build looked at and worked from a script, on Linux and macOS: pictures of
// its windows and steps on the frame thread, asked for by the environment
// (FILO_SHOT, FILO_DRIVE: the steps are listed above start_drive()). A desktop
// that lets no program picture or type into another's window has no other way.
#include "src/posix/drive_posix.h"
#include "src/work.h"

#include "src/bridge_os.h"
#include "src/jobs.h"
#include "src/keys.h"
#include "src/ops.h"
#include "src/props.h"

#include "src/posix/os_posix.h"

#include "src/bridge.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_grab.h"
#include "dil/runtime/dil_input.h"
#include "dil/runtime/dil_log.h"
#include "dil/runtime/dil_windows.h"

#include <cstring>
#include <thread>

#include <sys/stat.h>

namespace fx {
namespace bridge {
namespace sys {

namespace {

void shoot(const PathStr& file)
{
    dil::Item* w = const_cast<dil::Item*>(front_window_item());
    if (!w) {
        dil::log_info("filo", "shot: no window");
        return;
    }
    dil::grab_to_file(*w, file, w->frame.w, w->frame.h,
                      [file](bool ok) { dil::log_info("filo", "shot: %s %s", file.c_str(), ok ? "written" : "failed"); });
}

// For looking at a build from a script (a desktop that lets no program
// picture or type into another's window has no other way):
// FILO_SHOT=<file.png>: a picture of the front window FILO_SHOT_MS (3000)
// after the start. FILO_DRIVE="step;step;...": the steps one after the other,
// each on the frame thread, of
//   wait:<ms>  go:<path>  up  back  filter:<text>  deep:<0|1>  partial:<0|1>
//   sort:<column>  view:<n>  activate:<row>  pick:<row>  open:<path>
//   window:<path>  hash  shot:<file.png>  shotof:<window title>=<file.png>
//   keys (every action's keys, into the log)
// on the window in front; and what changes the disk, by path:
//   copypath:<p>  cutpath:<p>  paste  pastein:<folder>  delpath:<p> (for good)
//   trashpath:<p>  restore:<row>  purge:<row>  restorewhole  emptybin (in the trash shown)
//   dragat:<x>,<y>  drop:<x>,<y>=<p>|<p> (another program's drag over the window, in its px)
//   renamepath:<p>=<name>  newfolder  newfile  undo  undoyes  redo
//   answer:<n> (the conflict window's)  failanswer:<n> (the failure window's)
//   zip:<row>  unzip:<row>,<how>  renmany:<from>=<to>|...
//   jobs (the progress window)  pause:<job>  go-on:<job>  cancel:<job>  resume:<job>
//   props:<p>  propset:<bits on>,<bits off>,<owner>,<group>,<inside 0|1> (octal bits)
// FILO_FAIL_ANSWERS="1,2": the failure window's answers given unasked, in turn;
// FILO_HELPER_VIA=direct: the helper for administrator rights started without
// asking for them (it can then do no more than Filo itself).
} // namespace

void start_drive()
{
    PathStr script = os::env("FILO_DRIVE");
    const PathStr shot = os::env("FILO_SHOT");
    if (!shot.empty())
        script = "wait:" + (os::env_set("FILO_SHOT_MS") ? os::env("FILO_SHOT_MS") : PathStr("3000")) + ";shot:" + shot +
                 (script.empty() ? "" : ";" + script);
    if (script.empty())
        return;
    work::run("drive_posix: start_drive", [script] {
        size_t at = 0;
        while (at <= script.size()) {
            const size_t  end  = std::min(script.find(';', at), script.size());
            const PathStr step = script.substr(at, end - at);
            at                 = end + 1;
            const size_t  col  = step.find(':');
            const PathStr verb = step.substr(0, col);
            const PathStr arg  = col == PathStr::npos ? PathStr() : step.substr(col + 1);
            if (verb == "wait") {
                os::sleep_ms((unsigned)atoi(arg.c_str()));
                continue;
            }
            if (verb.empty())
                continue;
            dil::post([verb, arg] {
                const std::vector<int> panes = open_panes();
                int                    pane  = panes.empty() ? -1 : panes.back();
                const int              slot  = front_slot();
                (void)slot;
                const int n = atoi(arg.c_str());
                dil::log_info("filo", "drive: %s %s", verb.c_str(), arg.c_str());
                if (verb == "shot")
                    shoot(arg);
                else if (verb == "shotof") {   // <a window's title>=<file.png>: one that is not a browser's
                    const size_t eq = arg.rfind('=');
                    dil::Item*   w  = eq == PathStr::npos ? nullptr : dil::windows::find(arg.substr(0, eq));
                    if (!w)
                        dil::log_info("filo", "shotof: no such window");
                    else {
                        const PathStr file = arg.substr(eq + 1);
                        dil::grab_to_file(*w, file, w->frame.w, w->frame.h, [file](bool ok) {
                            dil::log_info("filo", "shot: %s %s", file.c_str(), ok ? "written" : "failed");
                        });
                    }
                }
                else if (verb == "window")
                    request_window(arg);
                else if (verb == "keys") {           // every action's keys, into the log
                    for (const keys::Action& a : keys::actions())
                        if (!a.keys.empty())
                            dil::log_info("filo", "keys: %s = %s", a.id.c_str(), a.keys.c_str());
                }
                else if (pane < 0)
                    dil::log_info("filo", "drive: no window");
                else if (verb == "go")
                    go(pane, arg);
                else if (verb == "up")
                    up(pane);
                else if (verb == "back")
                    back(pane);
                else if (verb == "filter")
                    set_filter(pane, arg);
                else if (verb == "deep")
                    set_deep(pane, n != 0);
                else if (verb == "partial")
                    set_partial(pane, n != 0);
                else if (verb == "sort")
                    sort_by(pane, n);
                else if (verb == "view")
                    set_view(pane, n);
                else if (verb == "activate")
                    activate(pane, n);
                else if (verb == "pick")
                    pick(pane, n, false, false);
                else if (verb == "open")
                    open_path(pane, arg);
                else if (verb == "hash")
                    toggle_hash(pane);
                // What changes the disk: by path, so a step does not depend on a row's place.
                else if (verb == "copypath" || verb == "cutpath") {
                    ops::clip_set({ arg }, verb == "cutpath");
                } else if (verb == "pastein")
                    paste_into(pane, arg);
                else if (verb == "paste")
                    paste(pane);
                else if (verb == "delpath")
                    remove_path(pane, arg, true);
                else if (verb == "trashpath")        // to the trash
                    remove_path(pane, arg, false);
                else if (verb == "restore")          // the row of the trash shown, back where it was
                    restore(pane, { n });
                else if (verb == "purge")            // ...or deleted for good
                    remove(pane, { n }, true);
                else if (verb == "restorewhole")     // the deleted folder shown, whole
                    restore_whole(pane);
                else if (verb == "emptybin")
                    empty_bin(pane);
                // Another program's drag, as the display would say it: over the
                // window at <x>,<y> (its px), and let go there with files.
                else if (verb == "dragat" || verb == "drop") {
                    const size_t            eq   = arg.find('=');
                    const PathStr           spot = arg.substr(0, eq);
                    const dil::Vec2         at((float)atof(spot.c_str()), (float)atof(spot.c_str() + spot.find(',') + 1));
                    const dil::Item*        item = window_item(pane);
                    const dil::WindowOfHook of   = dil::window_of_hook();
                    const dil::WindowState* win  = of && item ? of(item) : nullptr;
                    dil::external_drag_actions(dil::CopyAction | dil::MoveAction | dil::LinkAction, 0);
                    if (verb == "dragat") {
                        if (!dil::external_drag_active())
                            dil::external_drag_enter(at, win);
                        dil::external_drag_move(at, win);
                    } else {
                        std::vector<std::string> files;
                        for (size_t a = eq + 1; eq != PathStr::npos && a <= arg.size();) {
                            const size_t e = std::min(arg.find('|', a), arg.size());
                            files.push_back(arg.substr(a, e - a));
                            a = e + 1;
                        }
                        const bool took = dil::external_drag_drop(at, files, std::string(), win);
                        dil::log_info("filo", "drop: %s", took ? "taken" : "not taken");
                    }
                }
                else if (verb == "openwith") {       // <path>: the programs that open it, into the log
                    struct stat st;
                    const bool  folder = ::stat(arg.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
                    std::string all;
                    for (const std::string& n : open_with_names(arg, folder))
                        all += (all.empty() ? "" : " | ") + n;
                    dil::log_info("filo", "openwith: %s -> %s", arg.c_str(), all.c_str());
                } else if (verb == "openwithrun") {  // <index>,<row>: the row opened with one of them
                    const size_t comma = arg.find(',');
                    open_with(pane, atoi(arg.c_str()), { comma == std::string::npos ? 0 : atoi(arg.c_str() + comma + 1) });
                } else if (verb == "openother") {    // <row>: "Other application..." for it
                    const std::string path = path_of_row(pane, n);
                    open_with_other(pane, { n }, path, row_is_folder(pane, n));
                } else if (verb == "otherfilter")    // <text>: typed into its window
                    open_with_filter(arg);
                else if (verb == "otherpick") {      // <index>,<always 0|1>: one of the list shown
                    const size_t comma = arg.find(',');
                    const bool   ok    = open_with_pick(n, comma != std::string::npos && atoi(arg.c_str() + comma + 1) != 0);
                    dil::log_info("filo", "otherpick: %s, %d shown", ok ? "started" : "not started",
                                  (int)ui::Apps::names().size());
                } else if (verb == "renamepath") {
                    const size_t eq = arg.rfind('=');
                    if (eq != PathStr::npos)
                        rename_path(pane, arg.substr(0, eq), arg.substr(eq + 1));
                } else if (verb == "newfolder" || verb == "newfile")
                    new_item(pane, verb == "newfolder");
                else if (verb == "answer")
                    jobs::answer(n, false);          // the conflict window's
                else if (verb == "failanswer")
                    jobs::fail_answer(n);            // the failure window's
                else if (verb == "props")
                    props::open(pane, { arg });
                else if (verb == "propset") {        // <bits on>,<bits off>,<owner>,<group>,<inside 0|1>
                    std::vector<PathStr> f;
                    for (size_t a = 0; a <= arg.size();) {
                        const size_t e = std::min(arg.find(',', a), arg.size());
                        f.push_back(arg.substr(a, e - a));
                        a = e + 1;
                    }
                    f.resize(5);
                    props::access((int)strtol(f[0].c_str(), nullptr, 8), (int)strtol(f[1].c_str(), nullptr, 8), f[2], f[3]);
                    props::apply(false, "", false, "", false, "", 2, 2, 2, 2, 2, 2, 2, 2, f[4] == "1", -1, -1, -1);
                } else if (verb == "zip")            // the row's item into an archive beside it
                    compress(pane, { n });
                else if (verb == "unzip") {          // <row>,<how>
                    const size_t c = arg.find(',');
                    extract(pane, n, c == PathStr::npos ? 0 : atoi(arg.c_str() + c + 1));
                } else if (verb == "renmany") {      // <from>=<to>|<from>=<to>...: a batch rename's
                    std::vector<std::pair<PathStr, PathStr>> pairs;
                    for (size_t a = 0; a <= arg.size();) {
                        const size_t e  = std::min(arg.find('|', a), arg.size());
                        const size_t eq = arg.find('=', a);
                        if (eq != PathStr::npos && eq < e)
                            pairs.push_back({ arg.substr(a, eq - a), arg.substr(eq + 1, e - eq - 1) });
                        a = e + 1;
                    }
                    ops::rename_many(pairs, [](const std::vector<std::pair<PathStr, PathStr>>& done, bool all) {
                        for (const auto& d : done)
                            dil::log_info("filo", "renamed: %s -> %s", d.first.c_str(), d.second.c_str());
                        dil::log_info("filo", "renamed %d, all: %d", (int)done.size(), all ? 1 : 0);
                    });
                } else if (verb == "resume")
                    jobs::resume_cut(n);             // a cut-off job's row
                else if (verb == "pause")
                    jobs::pause(n, true);
                else if (verb == "go-on")
                    jobs::pause(n, false);
                else if (verb == "cancel")
                    jobs::cancel(n);
                else if (verb == "jobs")
                    jobs::show();
                else if (verb == "undoyes")
                    undo_answer(pane, true);
                else if (verb == "undo")
                    undo(pane);
                else if (verb == "redo")
                    redo(pane);
                else
                    dil::log_info("filo", "drive: no such step");
            });
            os::sleep_ms(60);
        }
    });
}

} // namespace sys
} // namespace bridge
} // namespace fx
