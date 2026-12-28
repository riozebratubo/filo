# Review round 2, item 9 (2026-12-28): an item on another mount of the home's
# own file system (a bind mount, the same volume mounted twice) goes to a
# trash at its own mount's top, where the rename into the home's trash is
# refused. The edit's record. Run from the filo folder.
import io

path = 'src/linux/bin_linux.cpp'
s = io.open(path, encoding='utf-8', newline='').read()

def rep(a, b):
    global s
    a = a.replace('\n', '\r\n')
    b = b.replace('\n', '\r\n')
    assert s.count(a) == 1, (s.count(a), a[:70])
    s = s.replace(a, b)

rep('''    PathStr trash, top;
    if (const int e = trash_for(parent_of(clean), trash, top))
        return e;
    // What its record says of where it was: whole for the home's trash, from the volume's top for a volume's.
    PathStr was = clean;
''', '''    PathStr trash, top;
    if (const int e = trash_for(parent_of(clean), trash, top))
        return e;
    // Into `trash` (`top`: its volume's top, "" for the home's). 0 or an errno.
    const auto into = [&](const PathStr& trash, const PathStr& top) -> int {
    // What its record says of where it was: whole for the home's trash, from the volume's top for a volume's.
    PathStr was = clean;
''')

rep('''        ::unlink(info.c_str());
        if (e != EEXIST)   // (an item with no record has the name: the next one)
            return e == EXDEV ? ENOTSUP : e;
    }
    return EEXIST;
}
''', '''        ::unlink(info.c_str());
        if (e != EEXIST)   // (an item with no record has the name: the next one)
            return e;
    }
    return EEXIST;
    };
    int e = into(trash, top);
    // The home's trash, by the volume's number -- and the kernel refuses the
    // rename all the same: the item is on another mount of that volume (a
    // folder bound in elsewhere, the volume mounted a second time), and a
    // rename never crosses from one mount to another. It was said to have no
    // trash, and offered a delete for good. Its own mount's top can keep one,
    // as any volume's: tried there.
    if (e == EXDEV && top.empty()) {
        PathStr at;
        for (const PathStr& t : mount_tops())
            if (t.size() >= at.size() && clean.compare(0, t.size(), t) == 0 && (t == "/" || clean.size() == t.size() || clean[t.size()] == '/'))
                at = t;
        const PathStr own = at.empty() ? PathStr() : join(at, ".Trash-" + uid_text());
        struct stat   st;
        if (!own.empty() && own != home_trash() &&
            (::lstat(own.c_str(), &st) != 0 || (S_ISDIR(st.st_mode) && st.st_uid == ::getuid())) && ready(own))
            e = into(own, at);
    }
    return e == EXDEV ? ENOTSUP : e;
}
''')
io.open(path, 'w', encoding='utf-8', newline='').write(s)
print('ok')
