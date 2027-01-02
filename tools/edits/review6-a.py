"""Review round 6, part a: rename keeps a last dot or space where a name may end in one."""
from subst import sub

OLD = """    fx::PathStr name = widen(new_name);
    while (!name.empty() && (name.back() == FX_T(' ') || name.back() == FX_T('.')))
        name.pop_back();
"""
sub('src/bridge.cpp', [
    (OLD + "    // What the list shows",
     """    fx::PathStr name = widen(new_name);
    // (What Windows drops from a name's end, dropped here first. Only there:
    // where a name may end in a dot or a space, "notes." became "notes"
    // without a word -- batch rename's name_refused() asks it of Windows alone too.)
    while (fx::kDrivePaths && !name.empty() && (name.back() == FX_T(' ') || name.back() == FX_T('.')))
        name.pop_back();
    // What the list shows"""),
    (OLD + "    const fx::PathStr from = widen(path);",
     """    fx::PathStr name = widen(new_name);
    while (fx::kDrivePaths && !name.empty() && (name.back() == FX_T(' ') || name.back() == FX_T('.')))   // (as rename())
        name.pop_back();
    const fx::PathStr from = widen(path);"""),
])
sub('src/listing.cpp', [
    ("""        if (name.size() > 255)
            return "a name can have 255 bytes at most";
        return std::string();
""",
     """        if (name.size() > 255)
            return "a name can have 255 bytes at most";
        // (The two names every folder has: said here, as batch rename says
        // them -- they went on to the system, whose refusal named no reason.)
        if (name == FX_T(".") || name == FX_T(".."))
            return "\\"" + narrow(name) + "\\" is the folder itself or the one above it, not a name";
        return std::string();
"""),
])
