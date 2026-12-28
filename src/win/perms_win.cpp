// What Windows keeps from a desktop program -- see src/perms.h. Files are by
// their own permissions, and what needs an administrator is asked for (UAC)
// as it is done. One thing is closed beforehand: with "Controlled folder
// access" on (Windows Security's ransomware protection, off as Windows comes),
// a program that is not let through may not change Documents, Pictures,
// Desktop... No program can ask for it: the user adds Filo in Windows Security.
#include "src/perms.h"

#include "src/os.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <string>

namespace fx {
namespace perms {
namespace sys {
namespace {

const char* const kFolders = "win.folders";

const wchar_t* const kKey = L"SOFTWARE\\Microsoft\\Windows Defender\\Windows Defender Exploit Guard\\Controlled Folder Access";
const wchar_t* const kPolicy =
    L"SOFTWARE\\Policies\\Microsoft\\Windows Defender\\Windows Defender Exploit Guard\\Controlled Folder Access";

// 1: programs are kept out (0 off, 2 only noted, 3 and 4 only the disk's own
// sectors). An administrator's policy goes first.
bool guarded()
{
    for (const wchar_t* key : { kPolicy, kKey }) {
        DWORD v = 0, size = sizeof v;
        if (::RegGetValueW(HKEY_LOCAL_MACHINE, key, L"EnableControlledFolderAccess", RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS)
            return v == 1;
    }
    return false;
}

// Filo among the programs let through: a value by its path.
bool let_through()
{
    wchar_t     exe[32768];
    const DWORD n = ::GetModuleFileNameW(nullptr, exe, 32768);
    if (n == 0 || n >= 32768)
        return false;
    for (const wchar_t* key : { kPolicy, kKey })
        if (::RegGetValueW(HKEY_LOCAL_MACHINE, (std::wstring(key) + L"\\AllowedApplications").c_str(), exe, RRF_RT_ANY, nullptr, nullptr,
                           nullptr) == ERROR_SUCCESS)
            return true;
    return false;
}

} // namespace

std::vector<Item> items(const std::set<std::string>&)
{
    std::vector<Item> out;
    const bool        on = guarded();
    out.push_back({ kFolders, "Protected folders",
                    on ? "Controlled folder access is on: Windows may stop Filo from changing Documents, Pictures, Desktop and others. "
                         "Windows lets no program ask: Ask opens Windows Security, where Filo is added under Ransomware protection > "
                         "Allow an app through Controlled folder access."
                       : "To change what is in Documents, Pictures, Desktop and others. Only kept from programs while Windows "
                         "Security's Controlled folder access is on; it is off.",
                    !on || let_through() ? State::Allowed : State::Refused, false, false });   // (Ask opens Windows Security)
    out.push_back({ "win.admin", "Administrator rights",
                    "For what only an administrator may change. Never kept: Windows asks when an operation needs it.", State::OnDemand });
    return out;
}

void ask(const std::string& id, bool)
{
    if (id != kFolders)
        return;
    const HRESULT com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ::ShellExecuteW(nullptr, L"open", L"windowsdefender://threat", nullptr, nullptr, SW_SHOWNORMAL);
    if (SUCCEEDED(com))
        ::CoUninitialize();
}

} // namespace sys
} // namespace perms
} // namespace fx
