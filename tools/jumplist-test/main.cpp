// jumplist_test: src/win/jumplist.cpp alone. Writes a list of the folders
// named (the first half as pins, the rest as recent) for this test program's
// own taskbar identity -- never Filo's: the shell keeps a list by the exe's
// path -- says whether the shell's file for it came, then takes the list away
// and says whether the file went.
//
//   jumplist_test.exe <folder>...
//
// Exit code 0 when both held.

#include "src/bridge_os.h"

#include <windows.h>
#include <shlobj.h>

#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace dil {
void log_info(const char* tag, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    std::fprintf(stderr, "%s: ", tag);
    std::vfprintf(stderr, fmt, ap);
    std::fputc('\n', stderr);
    va_end(ap);
}
} // namespace dil

namespace {

// The shell's files of custom lists, by name with size.
std::set<std::wstring> lists()
{
    std::set<std::wstring> out;
    PWSTR                  roaming = nullptr;
    if (FAILED(::SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming)))
        return out;
    const std::wstring dir = std::wstring(roaming) + L"\\Microsoft\\Windows\\Recent\\CustomDestinations\\";
    ::CoTaskMemFree(roaming);
    WIN32_FIND_DATAW fd{};
    const HANDLE     h = ::FindFirstFileW((dir + L"*.customDestinations-ms").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return out;
    do {
        out.insert(std::wstring(fd.cFileName) + L" " + std::to_wstring(fd.nFileSizeLow));
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
    return out;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    std::vector<fx::PathStr> pins, recent;
    for (int i = 1; i < argc; ++i)
        (i <= (argc - 1) / 2 ? pins : recent).push_back(argv[i]);
    if (pins.empty() && recent.empty()) {
        std::fprintf(stderr, "jumplist_test <folder>...\n");
        return 2;
    }
    const auto before = lists();
    fx::bridge::sys::jump_list(pins, recent);
    ::Sleep(3000);
    const auto with = lists();
    std::wstring made;
    for (const auto& f : with)
        if (!before.count(f))
            made = f;
    std::printf("written: %s (%ls)\n", made.empty() ? "NO" : "yes", made.c_str());
    fx::bridge::sys::jump_list({}, {});
    ::Sleep(3000);
    const auto after = lists();
    const bool gone  = !made.empty() && !after.count(made);
    std::printf("taken away: %s\n", gone ? "yes" : "NO");
    return !made.empty() && gone ? 0 : 1;
}
