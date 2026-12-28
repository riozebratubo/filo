# Review round 2 (2026-12-28), the small ones: items 8 (drive-letter arithmetic
# on one tree), 11 (zip names), 13 (two texts). The edit's record: exact
# replacements, CRLF kept. Run from the filo folder.
import io

def edit(path, pairs):
    s = io.open(path, encoding='utf-8', newline='').read()
    for a, b in pairs:
        a = a.replace('\n', '\r\n')
        b = b.replace('\n', '\r\n')
        assert s.count(a) == 1, (path, s.count(a), a[:70])
        s = s.replace(a, b)
    io.open(path, 'w', encoding='utf-8', newline='').write(s)

edit('src/sizes.cpp', [
('''        const size_t cut = k.find_last_of(fx::kSep);
        if (cut == fx::PathStr::npos || cut < 2)
            break;
''', '''        const size_t cut = k.find_last_of(fx::kSep);
        // (One tree: "/a/b", "/a", "/". The drives' own arithmetic below made
        // "/a/" of "/a/b", which is no folder's key, and never came to "/".)
        if (!fx::kDrivePaths) {
            if (cut == fx::PathStr::npos || k.size() <= 1)
                break;
            k.erase(cut == 0 ? 1 : cut);
            continue;
        }
        if (cut == fx::PathStr::npos || cut < 2)
            break;
'''),
])

edit('src/bridge.cpp', [
('''            for (size_t cut = f.find_last_of(fx::kSep); !hit && cut != fx::PathStr::npos && cut > 2;
                 cut = f.find_last_of(fx::kSep, cut - 1))
                hit = set.count(f.substr(0, cut)) != 0;
            dir_hit[u] = hit ? 1 : 0;
            return hit;
''', '''            // (Down to the shortest folder there is: "C:\\x" where roots are drives, "/x" on one tree.)
            const size_t least = fx::kDrivePaths ? 2 : 0;
            for (size_t cut = f.find_last_of(fx::kSep); !hit && cut != fx::PathStr::npos && cut > least;
                 cut = f.find_last_of(fx::kSep, cut - 1))
                hit = set.count(f.substr(0, cut)) != 0;
            dir_hit[u] = hit ? 1 : 0;
            return hit;
'''),
('''                        " for good: a phone or camera has no Recycle Bin.";
''', '''                        os::worded(" for good: a phone or camera has no {bin}.");
'''),
])

edit('src/session.cpp', [
('''        if (from.size() <= 3 || pr.second.empty())
''', '''        if (from.size() <= fx::kRootLen || pr.second.empty())
'''),
])

edit('ui/browser.dil', [
('''dTr("A phone or camera has no Recycle Bin: this cannot be undone.")''',
 '''dTr("A phone or camera has no %1: this cannot be undone.").arg(Words.bin)'''),
])

# A zip's names: the characters Windows refuses are replaced only where the
# system refuses them.
edit('src/zip.cpp', [
('''        if ((unsigned)ch < 32 || fx::tchr(FX_T("<>:\\"|?*"), ch))
            ch = FX_T('_');
''', '''        // (The rest only where a name cannot have them: "a:b" is a name on one tree.)
        if ((unsigned)ch < 32 || (fx::kDrivePaths && fx::tchr(FX_T("<>:\\"|?*"), ch)))
            ch = FX_T('_');
'''),
])
print('ok')
