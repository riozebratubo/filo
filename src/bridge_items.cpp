// See src/bridge.h. What a window does to its items: a new one, a rename, a delete, cut and copy, and in the bin a restore.
// (Cut out of src/bridge.cpp as it was; what it shares with that file is
// src/bridge_impl.h.)

#include "src/bridge_impl.h"

namespace fx {
namespace bridge {

void new_item(int pane, bool folder)
{
    Pane* p = find(pane);
    if (!p)
        return;
    // (The buttons and keys are off there, PaneState.canMake; the palette's
    // actions are not, and did nothing without a word.)
    if (!can_make_in(p->path)) {
        note(pane, "Nothing can be made here", 4000);
        return;
    }
    fx::PathStr stem = widen(cfg::s(folder ? "ops.newFolder" : "ops.newFile")), ext;
    if (stem.empty())
        stem = folder ? FX_T("New folder") : FX_T("New file.txt");
    const size_t dot = folder ? fx::PathStr::npos : stem.find_last_of(FX_T('.'));
    if (dot != fx::PathStr::npos && dot > 0) {
        ext = stem.substr(dot);
        stem.erase(dot);
    }
    const fx::PathStr dir = p->path;
    dil::log_info("filo", "new %s asked in %s", folder ? "folder" : "file", narrow(dir).c_str());
    ops::new_free_item(dir, stem, ext, folder, [pane, dir, folder](bool ok, const fx::PathStr& name) {
        dil::log_info("filo", "new item %s: %s", narrow(name).c_str(), ok ? "made" : "failed");
        if (ok) {
            journal::Step s;
            s.what      = journal::What::NewItem;
            s.is_folder = folder;
            s.pairs.push_back({ fx::PathStr(), join(dir, name.data(), (int)name.size()), {} });
            journal::add(std::move(s));
        }
        // Its name typed in the window -- when it is still on that folder.
        const Pane* q = find(pane);
        after(pane, q && q->path == dir ? name : fx::PathStr(), true)(ok);
    });
}

void rename(int pane, int row, const std::string& new_name)
{
    Pane* p = find(pane);
    if (!p || row < 0 || row >= (int)p->order.size() || bin::in_bin(p->path))
        return;
    if (!can_make_in(p->path)) {
        cant_change(pane);   // a drive of This PC: its label, through the shell, was journaled as a rename to a bare name
        return;
    }
    fx::PathStr name = widen(new_name);
    // (What Windows drops from a name's end, dropped here first. Only there:
    // where a name may end in a dot or a space, "notes." became "notes"
    // without a word -- batch rename's name_refused() asks it of Windows alone too.)
    while (fx::kDrivePaths && !name.empty() && (name.back() == FX_T(' ') || name.back() == FX_T('.')))
        name.pop_back();
    // What the list shows: the folder's listing, or what a search of the
    // subfolders found (the row is one of *its* entries -- read from the
    // folder's own listing, it was another entry or none at all).
    const Listing& l = shown(*p);
    if (p->order[(size_t)row] >= l.entries.size())
        return;
    const Entry&   e = l.entries[p->order[(size_t)row]];
    // Typed without its extension when they are not shown: it keeps the one it has.
    if (!name.empty() && !Listing::is_dir(e) && e.ext > 0 && e.ext < e.len && !g_show_ext)
        name.append(l.name(e) + e.ext, (size_t)(e.len - e.ext));
    if (name.empty() || name == fx::PathStr(l.name(e), e.len))
        return;
    // Said: the editor closed, the name stayed, and nothing told why. (A
    // device's name -- "nul", "COM1.txt" -- and a control character pasted
    // in went to the shell's engine, which put up an error box of its own;
    // batch rename refused them in its list. A phone takes a device's name.)
    const std::string why = bad_name_why(name, !mtp::is_mtp(p->path));
    if (!why.empty()) {
        note(pane, "Not renamed: " + why, 6000);
        return;
    }
    rename_to(pane, paths_of(*p, { row })[0], name);
}

void remove(int pane, const std::vector<int>& rows, bool permanent)
{
    Pane* p = find(pane);
    if (!p || rows.empty())
        return;
    // In the bin, for good: its entries through the bin (their records go
    // too), what is inside a deleted folder straight off the disk.
    if (bin::is_top(p->path)) {
        bin::purge(paths_of(*p, rows), purged(pane));
        return;
    }
    if (bin::in_bin(p->path))
        permanent = true;
    else if (!can_make_in(p->path)) {
        cant_change(pane);   // (a drive of This PC went to the Recycle Bin's job)
        return;
    }
    remove_these(pane, paths_of(*p, rows), permanent);
}

void copy(int pane, const std::vector<int>& rows, bool cut)
{
    Pane* p = find(pane);
    if (!p || rows.empty() || bin::in_bin(p->path))
        return;
    // A drive, a share or a device's storage is copied, never cut (moved).
    if (cut && !can_make_in(p->path)) {
        cant_change(pane);
        return;
    }
    clip_these(paths_of(*p, rows), cut);
}

// Escape after a cut (as Explorer): nothing is cut any longer, the rows are
// drawn as they were, and the clipboard -- while it still holds what was cut
// -- is emptied, so a later Paste does not move them after all.
void cancel_cut()
{
    if (g_cut.empty())
        return;
    if (ops::clip_serial() == g_cut_serial)
        ops::clip_clear();
    g_cut.clear();
    cut_changed();
}

void restore(int pane, const std::vector<int>& rows)
{
    Pane* p = find(pane);
    if (!p || rows.empty())
        return;
    const std::vector<fx::PathStr> paths = paths_of(*p, rows);
    if (bin::is_top(p->path)) {
        bin::restore(paths, [pane](bool) { refresh(pane); });
        return;
    }
    if (!bin::in_bin(p->path))
        return;
    // Inside a deleted folder: each item back to where the folder was, at its
    // place inside it, the folders on the way made; the rest stays in the bin.
    // A clash is the copy engine's usual question.
    std::map<fx::PathStr, std::vector<fx::PathStr>>   by_dest;
    std::unordered_map<fx::PathStr, fx::PathStr>      origins;   // a bin entry -> where it was (its record is read once)
    // One whose record cannot be read is left out and said; the others are
    // still restored (the first such item stopped the whole restore).
    size_t unknown = 0;
    for (const fx::PathStr& path : paths) {
        const fx::PathStr  entry = bin::entry_of(path);
        fx::PathStr        from;
        if (!entry.empty()) {
            const auto known = origins.find(entry);
            from = known != origins.end() ? known->second : (origins[entry] = bin::original_of(entry));
        }
        if (from.empty()) {
            ++unknown;
            continue;
        }
        const fx::PathStr to = from + path.substr(entry.size());
        by_dest[parent_of(to)].push_back(path);
    }
    if (unknown > 0)
        note(pane, unknown == paths.size()
                       ? std::string("Where it was deleted from is not known: nothing was restored")
                       : (unknown == 1 ? std::string("1 item was") : std::to_string(unknown) + " items were") +
                             os::worded(" left in the {bin}: where it was deleted from is not known"),
             6000);
    // The folders on the way are made off the frame thread (the place it was
    // deleted from may be a share that answers after seconds), each noted when
    // it was not there; a restore that does not finish (cancelled, failed)
    // takes those away again while they are still empty -- they stayed, empty.
    for (auto& d : by_dest) {
        const fx::PathStr               dest  = d.first;
        const std::vector<fx::PathStr>  items = d.second;
        work::run("bridge: restore", [pane, dest, items] {
            std::vector<fx::PathStr> made;    // deepest first
            for (fx::PathStr f = dest; !f.empty(); f = parent_of(f)) {
                if (os::attrs(long_path(f)) != os::kAttrNone)
                    break;
                made.push_back(f);
                if (is_root(f))
                    break;
            }
            const bool ok = make_folders(dest);
            dil::post([pane, dest, items, made, ok] {
                if (!ok) {
                    note(pane, "Could not make " + narrow(dest), 4000);
                    return;
                }
                transfer_into(pane, items, dest, true, [made](bool done) {
                    if (done || made.empty())
                        return;
                    work::run("bridge: restore", [made] {
                        for (const fx::PathStr& f : made)    // (only an empty folder goes)
                            if (!os::remove_dir(long_path(f)))
                                break;
                    });
                }, true);
            });
        });
    }
}

void restore_whole(int pane)
{
    Pane* p = find(pane);
    if (!p || bin::is_top(p->path) || !bin::in_bin(p->path))
        return;
    // The deleted folder the window is in (or is): put back whole by the bin,
    // and the window goes back to the bin, the folder shown being gone.
    const fx::PathStr entry = bin::entry_of(p->path + FX_SEP FX_T("_"));
    if (entry.empty())
        return;
    // Out of the folder first: the window's watch holds a handle inside it,
    // and Windows will not move a folder while one is open. The watch thread
    // lets go a moment later: the restore waits for the folder shown to be free.
    const fx::PathStr shown_dir = p->path;
    go(pane, narrow(fx::PathStr(shellfolder::kRecycleBin)));
    bin::restore({ entry }, [pane](bool ok) {
        if (!ok)
            note(pane, "The folder was not restored", 4000);
        refresh(pane);
    }, long_path(shown_dir));
}

void empty_bin(int pane)
{
    Pane* p = find(pane);
    if (!p || !bin::is_top(p->path))
        return;
    bin::empty([pane](bool ok) {
        if (!ok)
            note(pane, os::worded("The {bin} could not be emptied completely (an item in use, or no access)"), 6000);
        refresh(pane);
    });
}

} // namespace bridge
} // namespace fx
