// Filo's reader of other systems' program icons (src/appicons.h) run from a
// command line, with nothing of the app around it: what it finds in each file
// named, one line a file.
//
//   appicons_test [want N] <file or folder>...
//
// A folder: every .apk and .AppImage in it (not below it). The picture's
// decoder is not DIL's: the one here only says what kind of picture the bytes
// are and, for a PNG, its size -- so "found" means the reader got to a
// picture's bytes, not that the app could draw them.

#include "src/appicons.h"
#include "src/listing.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace fx;

namespace {
std::string g_last;   // what the decoder was last given
}

namespace dil {
bool decode_image_bytes(const uint8_t* data, size_t size, std::vector<uint8_t>& rgba, int& w, int& h, std::string&, int, int)
{
    const char* kind = "?";
    w = h = 1;
    if (size > 24 && memcmp(data, "\x89PNG", 4) == 0) {
        kind = "png";
        w    = (int)(data[16] << 24 | data[17] << 16 | data[18] << 8 | data[19]);
        h    = (int)(data[20] << 24 | data[21] << 16 | data[22] << 8 | data[23]);
    } else if (size > 12 && memcmp(data, "RIFF", 4) == 0)
        kind = "webp";
    else if (size > 2 && data[0] == 0xFF && data[1] == 0xD8)
        kind = "jpeg";
    else if (size > 4 && memcmp(data, "GIF8", 4) == 0)
        kind = "gif";
    g_last = std::string(kind) + " " + std::to_string(size) + " bytes";
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096)
        w = h = 1;
    rgba.assign((size_t)w * h * 4, 255);
    return true;
}
} // namespace dil

namespace {

void one(const std::wstring& path, int want)
{
    std::vector<uint8_t> rgba;
    int                  w = 0, h = 0;
    bool                 a_file = false;
    std::string          theme;
    g_last.clear();
    const bool ok = appicons::pixels(path, want, rgba, w, h, &theme, &a_file);
    std::printf("%-5s %4dx%-4d %-22s %s%s%s\n", ok ? "found" : (a_file ? "none" : "skip"), w, h,
                g_last.empty() ? (ok ? "layers put together" : "-") : g_last.c_str(), narrow(path).c_str(),
                theme.empty() ? "" : "  theme: ", theme.c_str());
}

bool ends(const std::wstring& s, const wchar_t* with)
{
    const size_t n = wcslen(with);
    return s.size() >= n && _wcsicmp(s.c_str() + s.size() - n, with) == 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    int want = 16;
    appicons::set_shown(true, true);
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"want") == 0 && i + 1 < argc) {
            want = _wtoi(argv[++i]);
            continue;
        }
        const std::wstring p = argv[i];
        const DWORD        a = ::GetFileAttributesW(p.c_str());
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
            WIN32_FIND_DATAW fd;
            const HANDLE     f = ::FindFirstFileW((p + L"\\*").c_str(), &fd);
            if (f == INVALID_HANDLE_VALUE)
                continue;
            do {
                const std::wstring name = fd.cFileName;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (ends(name, L".apk") || ends(name, L".appimage")))
                    one(p + L"\\" + name, want);
            } while (::FindNextFileW(f, &fd));
            ::FindClose(f);
        } else
            one(p, want);
    }
    return 0;
}
