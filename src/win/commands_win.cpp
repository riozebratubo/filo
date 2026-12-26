// The user's commands on Windows -- see src/commands_os.h: started through the
// shell, and picked in the system's own dialogs. Moved here from
// src/commands.cpp as it was.

#include "src/commands_os.h"

#include "src/listing.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cwctype>
#include <string>
#include <utility>
#include <vector>

namespace fx {
namespace commands {
namespace sys {

namespace {

std::wstring lower_w(std::wstring s)
{
    for (wchar_t& c : s)
        c = (wchar_t)::towlower(c);
    return s;
}

// The fonts Windows has installed, as the registry lists them: the name
// ("Georgia Bold (TrueType)", "Cambria & Cambria Math (TrueType)") and its
// file (a bare name in C:\Windows\Fonts; a full path for a font installed
// for the user only).
std::vector<std::pair<std::wstring, std::wstring>> installed_fonts()
{
    std::vector<std::pair<std::wstring, std::wstring>> out;
    for (HKEY root : { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER }) {
        HKEY k = nullptr;
        if (::RegOpenKeyExW(root, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", 0, KEY_READ, &k) != ERROR_SUCCESS)
            continue;
        for (DWORD i = 0;; ++i) {
            wchar_t name[512];
            wchar_t data[1024];
            DWORD   nn = 512, dn = sizeof data, type = 0;
            const LONG r = ::RegEnumValueW(k, i, name, &nn, nullptr, &type, (BYTE*)data, &dn);
            if (r == ERROR_NO_MORE_ITEMS)
                break;
            if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ))
                continue;
            data[std::min<DWORD>(dn / sizeof(wchar_t), 1023)] = 0;
            std::wstring n(name, nn);
            const size_t paren = n.rfind(L" (");
            if (paren != std::wstring::npos)
                n.resize(paren);   // " (TrueType)", " (OpenType)"
            std::wstring file = data;
            // An expandable one ("%LOCALAPPDATA%\Microsoft\Windows\Fonts\x.ttf")
            // with its variables filled in: as written it was a file nowhere.
            if (type == REG_EXPAND_SZ && file.find(L'%') != std::wstring::npos) {
                const DWORD need = ::ExpandEnvironmentStringsW(file.c_str(), nullptr, 0);
                if (need > 1) {
                    std::wstring full(need, L'\0');
                    const DWORD got = ::ExpandEnvironmentStringsW(file.c_str(), &full[0], need);
                    if (got > 0 && got <= need) {
                        full.resize(got - 1);
                        file = std::move(full);
                    }
                }
            }
            out.emplace_back(n, file);
        }
        ::RegCloseKey(k);
    }
    return out;
}

// A font file's name as "Another font" takes it: the file in the Fonts folder
// without its .ttf ("georgia"); empty for a file the font engine cannot use
// that way (.ttc, .otf: the setting names files that end in .ttf).
std::wstring setting_name_of(const std::wstring& file)
{
    std::wstring base = file;
    const size_t slash = base.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        base.erase(0, slash + 1);
    if (base.size() <= 4 || lower_w(base.substr(base.size() - 4)) != L".ttf")
        return std::wstring();
    base.resize(base.size() - 4);
    return base;
}

// The family "Another font" `current` names ("georgia" -> "Georgia"), for the
// dialog to open on; empty when no installed font has that file.
std::wstring family_of(const std::wstring& current)
{
    if (current.empty())
        return std::wstring();
    const std::wstring want = lower_w(current);
    for (const auto& f : installed_fonts()) {
        if (lower_w(setting_name_of(f.second)) != want)
            continue;
        const size_t amp = f.first.find(L" & ");
        return amp == std::wstring::npos ? f.first : f.first.substr(0, amp);
    }
    return current;   // (a family name typed by hand: the dialog may know it)
}

// The family the font dialog gave ("Georgia") as "Another font" names it: its
// regular face's .ttf ("georgia"). A family with no such file (only a .ttc
// or an .otf) is written as its name, which the engine tries as name.ttf. A
// styled face's .ttf only for a family with no regular face listed at all:
// Cambria's regular is cambria.ttc, and its first .ttf, cambriab.ttf, drew
// every text in Filo bold.
std::wstring setting_of_family(const std::wstring& family)
{
    const std::wstring want = lower_w(family);
    std::wstring regular, other;
    bool         any_exact = false;
    for (const auto& f : installed_fonts()) {
        const std::wstring n = lower_w(f.first);
        bool exact = false, styled = false;
        size_t from = 0;
        for (;;) {   // each of "A & B"
            const size_t amp  = n.find(L" & ", from);
            const std::wstring part = n.substr(from, amp == std::wstring::npos ? std::wstring::npos : amp - from);
            if (part == want || part == want + L" regular")
                exact = true;
            else if (part.compare(0, want.size() + 1, want + L" ") == 0)
                styled = true;
            if (amp == std::wstring::npos)
                break;
            from = amp + 3;
        }
        any_exact = any_exact || exact;
        const std::wstring s = setting_name_of(f.second);
        if (s.empty())
            continue;
        if (exact && regular.empty())
            regular = s;
        else if (styled && other.empty())
            other = s;
    }
    if (!regular.empty())
        return regular;
    if (!other.empty() && !any_exact)
        return other;
    return family;
}

// The folder a picker opens in: `current` if it is a folder, the folder of a
// file, or the nearest folder above it that is there.
std::wstring existing_folder(std::wstring p)
{
    while (!p.empty()) {
        // (A relative path -- "notepad.exe" -- has no folder to open in.)
        // (Through the long form, which takes '\' only.)
        std::wstring back = p;
        std::replace(back.begin(), back.end(), L'/', L'\\');
        const bool  whole = (back.size() >= 3 && back[1] == L':' && back[2] == L'\\') || back.compare(0, 2, L"\\\\") == 0;
        const DWORD a     = whole ? ::GetFileAttributesW(long_path(back).c_str()) : INVALID_FILE_ATTRIBUTES;
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
            return p;
        const size_t slash = p.find_last_of(L"\\/");
        if (slash == std::wstring::npos)
            return std::wstring();
        p.resize(slash == 2 && p[1] == L':' ? 3 : slash);   // "C:\x" -> "C:\"
        if (p.size() == 3 && p[1] == L':' && ::GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES)
            return std::wstring();
    }
    return std::wstring();
}

// The system's dialogs, on the picker's thread (COM is initialised there).
// Each returns false when it was cancelled.
// The system's Open dialog (IFileOpenDialog, as pick_folder()): the old
// GetOpenFileNameW took a 1024-character buffer, and a longer path failed.
// A shortcut picked is followed to its program, as that one did.
bool pick_program(HWND owner, const std::wstring& current, std::wstring& out)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
        return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    const COMDLG_FILTERSPEC kinds[] = { { L"Programs and scripts", L"*.exe;*.bat;*.cmd;*.ps1;*.lnk;*.com" },
                                        { L"Everything", L"*.*" } };
    dlg->SetFileTypes(2, kinds);
    dlg->SetFileTypeIndex(1);
    dlg->SetTitle(L"The program this command runs");
    // Opens where the program written is (its folder), when it is somewhere.
    const std::wstring start = existing_folder(current);
    if (!start.empty()) {
        IShellItem* at = nullptr;
        if (SUCCEEDED(::SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&at))) && at) {
            dlg->SetFolder(at);
            at->Release();
        }
    }
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* got = nullptr;
        if (SUCCEEDED(dlg->GetResult(&got)) && got) {
            wchar_t* path = nullptr;
            if (SUCCEEDED(got->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out = path;
                ok  = true;
                ::CoTaskMemFree(path);
            }
            got->Release();
        }
    }
    dlg->Release();
    return ok;
}

bool pick_folder(HWND owner, const std::wstring& current, const wchar_t* title, std::wstring& out)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
        return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    dlg->SetTitle(title);
    const std::wstring start = existing_folder(current);
    if (!start.empty()) {
        IShellItem* at = nullptr;
        if (SUCCEEDED(::SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&at)))) {
            dlg->SetFolder(at);
            at->Release();
        }
    }
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* got = nullptr;
        if (SUCCEEDED(dlg->GetResult(&got))) {
            wchar_t* path = nullptr;
            if (SUCCEEDED(got->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out = path;
                ok  = true;
                ::CoTaskMemFree(path);
            }
            got->Release();
        }
    }
    dlg->Release();
    return ok;
}

bool pick_font(HWND owner, const std::wstring& current, std::wstring& out)
{
    LOGFONTW lf{};
    const std::wstring family = family_of(current);
    wcsncpy_s(lf.lfFaceName, family.c_str(), _TRUNCATE);
    lf.lfCharSet = DEFAULT_CHARSET;
    CHOOSEFONTW cf{};
    cf.lStructSize = sizeof cf;
    cf.hwndOwner   = owner;
    cf.lpLogFont   = &lf;
    // TrueType only (the setting names a .ttf); the size and the style are
    // not Filo's to take from here: the family alone is kept.
    cf.Flags = CF_SCREENFONTS | CF_TTONLY | CF_NOVERTFONTS | CF_NOSCRIPTSEL | CF_NOSIZESEL | CF_NOSTYLESEL
             | (family.empty() ? 0 : CF_INITTOLOGFONTSTRUCT);
    if (!::ChooseFontW(&cf) || !lf.lfFaceName[0])
        return false;
    out = setting_of_family(lf.lfFaceName);
    return true;
}

} // namespace

size_t start_lines(const std::wstring& program, const std::wstring& dir, const std::vector<std::wstring>& lines, std::string& why)
{
    const HRESULT      co       = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const std::wstring start_in = startable_dir(dir);   // (asked here: a share's answer can be slow)
    DWORD              error    = 0;
    size_t             failed   = 0;
    for (const std::wstring& line : lines) {
        SHELLEXECUTEINFOW info{};
        info.cbSize       = sizeof info;
        info.fMask        = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        info.lpFile       = program.c_str();
        info.lpParameters = line.c_str();
        info.lpDirectory  = start_in.empty() ? nullptr : start_in.c_str();
        info.nShow        = SW_SHOWNORMAL;
        if (!::ShellExecuteExW(&info)) {
            const DWORD e = ::GetLastError();
            if (!error)
                error = e;
            ++failed;
            // The program is not there: the next ones would fail the same way.
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
                failed = lines.size();
                break;
            }
        }
    }
    if (SUCCEEDED(co))
        ::CoUninitialize();
    if (!failed)
        return 0;
    // (Of the length the message has, as bridge's error_text: into a fixed
    // 512 letters a longer one failed, and only its number was said.)
    wchar_t* buf = nullptr;
    DWORD    n   = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                        FORMAT_MESSAGE_IGNORE_INSERTS,
                                    nullptr, error, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    while (buf && n > 0 && (buf[n - 1] == L'\r' || buf[n - 1] == L'\n' || buf[n - 1] == L' ' || buf[n - 1] == L'.'))
        --n;
    why = buf && n ? narrow(buf, (int)n) : "error " + std::to_string(error);
    if (buf)
        ::LocalFree(buf);
    return failed;
}

std::wstring find_program(const std::wstring& p)
{
    std::vector<wchar_t> buf(MAX_PATH);
    DWORD                n = ::SearchPathW(nullptr, p.c_str(), L".exe", (DWORD)buf.size(), buf.data(), nullptr);
    // Found deeper than MAX_PATH: the answer is the size it needs (it was
    // taken as not found, and the bar's button had no icon).
    if (n >= buf.size()) {
        buf.resize((size_t)n + 1);
        n = ::SearchPathW(nullptr, p.c_str(), L".exe", (DWORD)buf.size(), buf.data(), nullptr);
    }
    return n > 0 && n < buf.size() ? std::wstring(buf.data(), n) : p;
}

void* front_window() { return ::GetForegroundWindow(); }

bool pick(void* owner_window, int what, const std::wstring& cur, std::wstring& got)
{
    const HWND    owner = (HWND)owner_window;
    const HRESULT co    = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool    ok = what == 0 ? pick_program(owner, cur, got)
                     : what == 1 ? pick_folder(owner, cur, L"The folder", got)
                                 : pick_font(owner, cur, got);
    if (SUCCEEDED(co))
        ::CoUninitialize();
    return ok;
}

} // namespace sys
} // namespace commands
} // namespace fx
