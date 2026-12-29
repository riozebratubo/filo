// Windows' file engine asked to recycle items the way Filo asks it (src/win/jobs_shell.cpp
// perform()), with the flags and the path form given on the command line: to see which of
// them brings which of the engine's dialogs.
//
//   recycle_probe <flags hex> <long|plain> <item>...
//
// Filo's Recycle flags: FOF_NOCONFIRMATION 0x10 | FOF_ALLOWUNDO 0x40 | FOFX_ADDUNDORECORD 0x20000000
// | FOFX_RECYCLEONDELETE 0x80000 | FOF_WANTNUKEWARNING 0x4000 (| FOF_SILENT 0x4 with Filo's own progress).
// Prints PerformOperations' result. A dialog it shows stays until answered: the caller reads
// its text and ends the process (recycle-probe.py).
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <cstdio>
#include <cstdlib>
#include <string>

int wmain(int argc, wchar_t** argv)
{
    if (argc < 4)
        return 2;
    const DWORD flags = (DWORD)wcstoul(argv[1], nullptr, 16);
    const bool  lng   = std::wstring(argv[2]) == L"long";
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOperation* op = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) || !op)
        return 3;
    op->SetOperationFlags(flags);
    int queued = 0;
    for (int i = 3; i < argc; ++i) {
        const std::wstring path = argv[i];
        IShellItem*        item = nullptr;
        if (lng)
            ::SHCreateItemFromParsingName((L"\\\\?\\" + path).c_str(), nullptr, IID_PPV_ARGS(&item));
        if (!item)
            ::SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
        if (!item) {
            wprintf(L"no item: %ls\n", path.c_str());
            continue;
        }
        if (SUCCEEDED(op->DeleteItem(item, nullptr)))
            ++queued;
        item->Release();
    }
    wprintf(L"queued %d\n", queued);
    fflush(stdout);
    const HRESULT hr = op->PerformOperations();
    BOOL aborted = FALSE;
    op->GetAnyOperationsAborted(&aborted);
    wprintf(L"performed 0x%08lx aborted %d\n", (unsigned long)hr, (int)aborted);
    op->Release();
    ::CoUninitialize();
    return 0;
}
