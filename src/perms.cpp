// The Permissions page and the asking -- see perms.h.

#include "src/perms.h"
#include "src/work.h"

#include "src/config.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <algorithm>
#include <functional>
#include <thread>

// Filo's version, from Manifest.json (CMakeLists.txt).
#ifndef FILO_VERSION
#define FILO_VERSION "0"
#endif

namespace fx {
namespace perms {
namespace {

// Kept with the settings, never listed (src/config.cpp): the version that has
// asked for everything, and the ids asked for since, '|' between them.
const char* const kVersion = "perm.version";
const char* const kAsked   = "perm.asked";

dil::VecModel<ui::PermRow> g_rows;
bool                       g_reading = false;   // a refresh is on its worker
bool                       g_asking  = false;   // ...and an asking on its own

std::set<std::string> asked()
{
    std::set<std::string> out;
    const std::string     all = cfg::s(kAsked);
    for (size_t at = 0; at < all.size();) {
        const size_t end = std::min(all.find('|', at), all.size());
        if (end > at)
            out.insert(all.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

void remember(const std::string& id)
{
    std::set<std::string> ids = asked();
    if (!ids.insert(id).second)
        return;
    std::string all;
    for (const std::string& one : ids)
        all += (all.empty() ? "" : "|") + one;
    cfg::set_text(kAsked, all, "permissions: asked");
}

// Whether asking could change anything.
bool wanted(const Item& it) { return it.state == State::Unknown || it.state == State::Refused; }

void show(const std::vector<Item>& items)
{
    std::vector<ui::PermRow> rows;
    bool                     any = false;
    for (const Item& it : items) {
        ui::PermRow r;
        r.key     = it.id;
        r.label   = it.label;
        r.hint    = it.hint;
        r.state   = (int)it.state;
        r.askable = wanted(it);
        any       = any || r.askable;
        rows.push_back(r);
    }
    ui::Perm::set_missing(any);
    // Only what changed is said: the page keeps its scroll.
    const std::vector<ui::PermRow>& old  = g_rows.rows();
    bool                            same = old.size() == rows.size();
    for (size_t k = 0; same && k < rows.size(); ++k)
        same = old[k].key == rows[k].key;
    if (!same) {
        g_rows.assign(std::move(rows));
        return;
    }
    for (size_t k = 0; k < rows.size(); ++k)
        if (!(rows[k] == g_rows.rows()[k]))
            g_rows.set((int)k, rows[k]);
}

// The ids asked for one after another, on a worker (each may wait for the
// user); the page follows after each.
void run(std::vector<std::string> ids, bool alone)
{
    if (g_asking || ids.empty())
        return;
    g_asking = true;
    ui::Perm::set_asking(true);
    work::run("perms: run", [ids = std::move(ids), alone] {
        for (const std::string& id : ids) {
            sys::ask(id, alone);
            dil::post([id] {
                dil::log_info("filo", "permissions: asked for %s", id.c_str());
                remember(id);
                refresh();
            });
        }
        dil::post([] {
            g_asking = false;
            ui::Perm::set_asking(false);
            refresh();
        });
    });
}

// What is not given now, on a worker; then `then` with it, on the frame thread.
// `by_itself`: only those the system has a question of its own for (Item::asks).
void look(std::function<void(std::vector<std::string> ids)> then, bool by_itself = false)
{
    work::run("perms: look", [was = asked(), then = std::move(then), by_itself] {
        const std::vector<Item> items = sys::items(was);
        dil::post([items, then, by_itself] {
            show(items);
            std::vector<std::string> ids;
            for (const bool last : { false, true })
                for (const Item& it : items)
                    if (wanted(it) && it.last == last && (it.asks || !by_itself))
                        ids.push_back(it.id);
            then(std::move(ids));
        });
    });
}

} // namespace

dil::Model<ui::PermRow>* rows() { return &g_rows; }

void refresh()
{
    if (g_reading)
        return;
    g_reading = true;
    look([](std::vector<std::string>) { g_reading = false; });
}

void ask(const std::string& id) { run({ id }, true); }

void ask_all()
{
    if (!g_asking)
        look([](std::vector<std::string> ids) { run(std::move(ids), false); });
}

void started()
{
    // (Settings held by another program at start: what is remembered is not
    // known yet, and nothing could be. Looked at again until they are read.)
    if (!cfg::was_read()) {
        dil::after(2000, [] { started(); });
        return;
    }
    if (cfg::s(kVersion) == FILO_VERSION)
        return;
    // Another version may be another program to the system, whose answers no
    // longer count: what was asked before is not looked at until asked again.
    cfg::set_text(kAsked, std::string(), "permissions: another version");
    cfg::set_text(kVersion, FILO_VERSION, "permissions: asked once a version");
    cfg::flush();
    look([](std::vector<std::string> ids) {
        if (ids.empty())
            return;
        ui::Perm::set_openSerial(ui::Perm::openSerial() + 1);   // the page, so what asks is seen
        run(std::move(ids), false);
    }, true);
}

} // namespace perms
} // namespace fx
