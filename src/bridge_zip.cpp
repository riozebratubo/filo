// See src/bridge.h. Zips, as the windows ask for them: compress, extract here, to a folder, to.
// (Cut out of src/bridge.cpp as it was; what it shares with that file is
// src/bridge_impl.h.)

#include "src/bridge_impl.h"

namespace fx {
namespace bridge {

// ---- zip ----------------------------------------------------------------------------------

bool row_is_zip(int pane, int row)
{
    Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size() || row_is_folder(pane, row))
        return false;
    return zip::is_zip(paths_of(*p, { row })[0]);
}

// The name a zip of `rows` gets, without ".zip" (a free one is picked from
// it): one item's own name (a file's without its extension), several the
// folder's -- "Archive" where that is none (a drive's root). The row menu's
// "Compress to" says this too (it said the window's title: "C:\" at a root
// while "Archive.zip" was made, a place's shown name elsewhere).
fx::PathStr zip_base(Pane& p, const std::vector<int>& rows, const std::vector<fx::PathStr>& paths)
{
    fx::PathStr base = paths.size() == 1 ? leaf_name(paths[0]) : leaf_name(p.path);
    if (paths.size() == 1 && !rows.empty() && !row_is_folder(p.id, rows[0])) {
        const size_t dot = base.find_last_of(FX_T('.'));
        if (dot != fx::PathStr::npos && dot > 0)
            base.erase(dot);
    }
    if (base.empty() || base.back() == FX_T(':') || base.back() == fx::kSep)
        base = FX_T("Archive");
    return base;
}

std::string zip_name(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || rows.empty())
        return std::string();
    const std::vector<fx::PathStr> paths = paths_of(*p, rows);
    return paths.empty() ? std::string() : narrow(zip_base(*p, rows, paths));
}

void compress(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || rows.empty() || bin::in_bin(p->path))
        return;
    if (mtp::is_mtp(p->path)) {
        note(pane, "Zips are made on disks only: copy the items off the device first", 5000);
        return;
    }
    // (A server's shares: the zip's folder was "" -- a bare name, written
    // wherever Filo's own current folder is.)
    if (!can_make_in(p->path)) {
        cant_change(pane);
        return;
    }
    const std::vector<fx::PathStr> paths = paths_of(*p, rows);
    if (paths.empty())
        return;
    const fx::PathStr base = zip_base(*p, rows, paths);
    // One item beside it; several in the folder shown, whose name the zip has
    // (a subfolder search's first item may be in a subfolder: it went there).
    const fx::PathStr dir = paths.size() == 1 ? parent_of(paths[0]) : p->path;
    if (dir.empty())
        return;
    // The zip's free name is looked for off the frame thread: each name tried
    // is a trip to the disk ("x.zip", "x (2).zip"...), on a share a round trip
    // each, and a share that stopped answering froze the window. Held from
    // there until the job holds it (a second Compress meanwhile picks another).
    work::run("bridge: compress", [pane, dir, base, paths] {
        const fx::PathStr zip = jobs::take_free_path(dir, base + FX_T(".zip"), false);
        dil::post([pane, zip, paths] {
            jobs::hold_name(zip, false);   // the job holds it from submit() on
            jobs::Request r;
            r.kind = jobs::Kind::Compress;
            r.pane = pane;
            r.zip  = zip;
            for (const fx::PathStr& s : paths) {
                jobs::Item it;
                it.src = s;
                r.items.push_back(it);
            }
            r.done = [](bool) { reread_unwatched(); };
            jobs::submit(std::move(r));
        });
    });
}

void extract_to(int pane, const fx::PathStr& zip_path, const fx::PathStr& dest, bool staged, bool strip)
{
    if (bin::in_bin(dest) || bin::in_bin(zip_path))
        return;
    jobs::Request r;
    r.kind      = jobs::Kind::Extract;
    r.pane      = pane;
    r.zip       = zip_path;
    r.dest      = dest;
    r.staged    = staged;
    r.strip_top = strip;
    r.done      = [](bool) { reread_unwatched(); };
    jobs::submit(std::move(r));
}

void extract(int pane, int row, int how)
{
    Pane* p = find(pane);
    if (!p || !row_is_zip(pane, row))
        return;
    const fx::PathStr zip_path = paths_of(*p, { row })[0];
    const fx::PathStr dir      = parent_of(zip_path);
    if (how == 0) {
        // Here: beside it; what clashes is asked.
        extract_to(pane, zip_path, dir, true, false);
    } else if (how == 1) {
        // Into a new folder named after it; its one top folder is not made twice.
        fx::PathStr stem = leaf_name(zip_path);
        stem.erase(stem.size() - 4);
        // A zip named just ".zip": no name left to make a folder of (it was
        // "", and the folder asked for was the zip's own folder).
        if (stem.empty() || stem.find_first_not_of(FX_T(" .")) == fx::PathStr::npos)
            stem = FX_T("Extracted");
        // The free folder name and whether it has one top folder, both off
        // the frame thread (each name tried is a trip; on a share that stopped
        // answering the window froze). Held from the pick: the zip is read
        // first, and a second "Extract to" meanwhile picked the same folder
        // (the second job then wrote into it).
        work::run("bridge: extract", [pane, zip_path, dir, stem] {
            const fx::PathStr  folder = jobs::take_free_path(dir, stem, true);
            const bool         strip  = zip::single_top_folder(zip_path);
            dil::post([pane, zip_path, folder, strip] {
                jobs::hold_name(folder, false);   // the job holds it from submit() on
                extract_to(pane, zip_path, folder, false, strip);
            });
        });
    } else {
        // Somewhere picked. The picker is the pane's own window's (found here,
        // on the frame thread): it was whatever window was in front when the
        // worker got there -- another program's, switched to in that moment,
        // was disabled for as long as the picker stayed up.
        void* const owner = pane_hwnd(pane);
        work::run("bridge: extract", [pane, zip_path, dir, owner] {
            const fx::PathStr picked = sys::pick_folder(owner, FX_T("Extract to"), dir);
            if (!picked.empty())
                dil::post([pane, zip_path, picked] { extract_to(pane, zip_path, picked, true, false); });
        });
    }
}

} // namespace bridge
} // namespace fx
