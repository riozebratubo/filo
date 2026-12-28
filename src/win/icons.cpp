// The system's icons -- see icons.h.

#include "src/icons.h"
#include "src/appicons.h"
#include "src/listing.h"
#include "src/mtp.h"
#include "src/shellfolder.h"
#include "src/watch.h"

#include "dil/runtime/dil.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <commoncontrols.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace fx {
namespace icons {

namespace {

// What each picture number stands for: "t.png" a kind of file, "t/" a folder,
// "i<path>" one item. Asked from the frame thread (to name a picture) and
// from the picture worker (to make it).
//
// A number is never given to a second key (DIL keeps pictures by their
// source). The keys of single items -- every program, every thumbnail ever
// shown -- would otherwise only grow: past kMostItems the quarter of them not
// asked about for the longest is let go. One of those wanted again gets a new
// number when its row is next made; a picture still on screen is DIL's by then.
struct Key
{
    std::wstring key;
    uint64_t     used = 0;
};
std::mutex                            g_lock;
std::unordered_map<int, Key>          g_keys;
std::unordered_map<std::wstring, int> g_ids;
int                                   g_next_id = 0;
uint64_t                              g_tick    = 0;
size_t                                g_items   = 0;   // keys of single items among them
const size_t                          kMostItems = 40000;

// Under the lock.
void trim()
{
    if (g_items <= kMostItems)
        return;
    std::vector<std::pair<uint64_t, int>> by_use;
    by_use.reserve(g_items);
    for (const auto& it : g_keys)
        if (it.second.key[0] != L't')
            by_use.push_back({ it.second.used, it.first });
    const size_t drop = by_use.size() / 4;
    std::nth_element(by_use.begin(), by_use.begin() + (ptrdiff_t)drop, by_use.end());
    for (size_t i = 0; i < drop; ++i) {
        const auto it = g_keys.find(by_use[i].second);
        g_ids.erase(it->second.key);
        g_keys.erase(it);
        --g_items;
    }
}

std::string source_of(const std::wstring& key)
{
    std::lock_guard<std::mutex> lock(g_lock);
    const auto it = g_ids.find(key);
    int        id = 0;
    if (it != g_ids.end()) {
        id               = it->second;
        g_keys[id].used  = ++g_tick;
    } else {
        id = g_next_id++;
        g_keys.emplace(id, Key{ key, ++g_tick });
        g_ids.emplace(key, id);
        if (key[0] != L't') {
            ++g_items;
            trim();
        }
    }
    return "image://fxicon/" + std::to_string(id);
}

// One icon at a time: several picture workers asking the shell and GDI for
// icons at once left some of them empty (which ones changed from run to run).
std::mutex g_one;
// Single items' places in the system list, asked one at a time (provide()).
std::mutex g_item;

// A 32-bit bitmap as straight RGBA. `flip`: its rows are bottom first.
void to_rgba(const uint8_t* src, int w, int h, bool flip, std::vector<uint8_t>& rgba)
{
    rgba.resize((size_t)w * (size_t)h * 4);
    bool alpha = false;
    for (size_t k = 0; k < (size_t)w * (size_t)h && !alpha; ++k)
        alpha = src[k * 4 + 3] != 0;
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = src + (size_t)(flip ? h - 1 - y : y) * (size_t)w * 4;
        uint8_t*       out = rgba.data() + (size_t)y * (size_t)w * 4;
        for (int x = 0; x < w; ++x) {
            // BGRA, premultiplied when there is an alpha channel; with none,
            // what was drawn is opaque.
            uint8_t b = row[x * 4], g = row[x * 4 + 1], r = row[x * 4 + 2], a = row[x * 4 + 3];
            if (!alpha)
                a = 255;
            else if (a > 0 && a < 255) {
                r = (uint8_t)std::min(255, (r * 255 + a / 2) / a);
                g = (uint8_t)std::min(255, (g * 255 + a / 2) / a);
                b = (uint8_t)std::min(255, (b * 255 + a / 2) / a);
            }
            out[x * 4]     = r;
            out[x * 4 + 1] = g;
            out[x * 4 + 2] = b;
            out[x * 4 + 3] = a;
        }
    }
}

// The picture workers' apartment: entered once a thread, at its first picture,
// and kept (it was entered and left for every picture -- the shell's
// thumbnail handlers loaded and let go each time).
void enter_apartment()
{
    struct Apartment
    {
        HRESULT hr;
        Apartment() : hr(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) {}
        ~Apartment()
        {
            if (SUCCEEDED(hr))
                ::CoUninitialize();
        }
    };
    thread_local Apartment apartment;
    (void)apartment;
}

// A file that is not on this computer, only a placeholder of it (OneDrive and
// the like online-only, an offline file): making its thumbnail could bring the
// whole file down, so only one Windows already has is shown.
const DWORD kNotHere = 0x00400000 /* RECALL_ON_DATA_ACCESS */ | 0x00040000 /* RECALL_ON_OPEN */ | FILE_ATTRIBUTE_OFFLINE;

// The shell's picture of an item at `want` px: its thumbnail, or its icon.
bool thumbnail(const std::wstring& path, bool icon_only, int want, std::vector<uint8_t>& rgba, int& width, int& height)
{
    // Not opened under a folder Filo is renaming, moving or deleting right
    // now, nor on a drive being ejected (watch::hold_off / hold_drive): making
    // a thumbnail opens the file, and that handle made Windows refuse the
    // rename ("open in another program") or the eject. Then only a picture
    // Windows keeps already; else the caller's icon of its kind.
    const watch::Reading reading(path);
    const bool           held    = !reading.ok();
    if (held && icon_only)
        return false;   // (an icon of its own -- an .exe's -- is read from the file too)
    bool                    ok      = false;
    IShellItemImageFactory* factory = nullptr;
    if (SUCCEEDED(::SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&factory))) && factory) {
        HBITMAP    bmp  = nullptr;
        const SIZE size = { want, want };
        HRESULT    hr   = E_FAIL;
        if (held) {
            hr = factory->GetImage(size, SIIGBF_RESIZETOFIT | SIIGBF_INCACHEONLY, &bmp);
            if (FAILED(hr) || !bmp) {
                factory->Release();
                return false;
            }
        } else if (!icon_only) {
            // (Through the long form: past MAX_PATH the short one answered
            // nothing, and an online-only file was taken for one that is here.)
            const DWORD a = ::GetFileAttributesW(long_path(path).c_str());
            if (a != INVALID_FILE_ATTRIBUTES && (a & kNotHere)) {
                hr = factory->GetImage(size, SIIGBF_RESIZETOFIT | SIIGBF_INCACHEONLY, &bmp);
                if (FAILED(hr) || !bmp)
                    icon_only = true;   // none kept: its icon
            }
        }
        if (!bmp)
            hr = factory->GetImage(size, SIIGBF_RESIZETOFIT | (icon_only ? SIIGBF_ICONONLY : 0), &bmp);
        if (SUCCEEDED(hr) && bmp) {
            // Asked for top row first: a bitmap the shell hands over may be kept
            // either way up, and what GetObject says of that could not be relied
            // on (pictures' thumbnails came out upside-down).
            BITMAP bm{};
            if (::GetObjectW(bmp, sizeof bm, &bm) == sizeof bm && bm.bmWidth > 0 && bm.bmHeight > 0) {
                BITMAPINFO bi{};
                bi.bmiHeader.biSize        = sizeof bi.bmiHeader;
                bi.bmiHeader.biWidth       = bm.bmWidth;
                bi.bmiHeader.biHeight      = -bm.bmHeight;
                bi.bmiHeader.biPlanes      = 1;
                bi.bmiHeader.biBitCount    = 32;
                bi.bmiHeader.biCompression = BI_RGB;
                std::vector<uint8_t> bits((size_t)bm.bmWidth * (size_t)bm.bmHeight * 4);
                const HDC            dc = ::GetDC(nullptr);
                if (dc && ::GetDIBits(dc, bmp, 0, (UINT)bm.bmHeight, bits.data(), &bi, DIB_RGB_COLORS) == bm.bmHeight) {
                    width  = bm.bmWidth;
                    height = bm.bmHeight;
                    to_rgba(bits.data(), width, height, false, rgba);
                    ok = true;
                }
                if (dc)
                    ::ReleaseDC(nullptr, dc);
            }
            ::DeleteObject(bmp);
        }
        factory->Release();
    }
    return ok;
}

// A device's own thumbnail (a JPEG, from src/mtp.h) fitted into `want` px,
// through WIC. False when the device has none.
bool device_thumbnail(const std::wstring& path, int want, std::vector<uint8_t>& rgba, int& width, int& height)
{
    const std::vector<uint8_t> jpeg = mtp::thumbnail(path);
    if (jpeg.empty())
        return false;
    // WIC's factory, made once a picture worker (it was made and let go for
    // every thumbnail of a phone's folder). Let go when the thread ends --
    // before its apartment, which enter_apartment() made first.
    struct Factory
    {
        IWICImagingFactory* p = nullptr;
        ~Factory()
        {
            if (p)
                p->Release();
        }
    };
    thread_local Factory   made;
    if (!made.p)
        ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&made.p));
    bool                   ok      = false;
    IWICImagingFactory*    factory = made.p;
    IWICStream*            stream  = nullptr;
    IWICBitmapDecoder*     decoder = nullptr;
    IWICBitmapFrameDecode* frame   = nullptr;
    IWICBitmapScaler*      scaler  = nullptr;
    IWICFormatConverter*   conv    = nullptr;
    if (factory && SUCCEEDED(factory->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromMemory((BYTE*)jpeg.data(), (DWORD)jpeg.size())) &&
        SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame))) {
        UINT w = 0, h = 0;
        frame->GetSize(&w, &h);
        if (w && h) {
            // Fitted, never made larger than it is.
            const double k  = std::min(1.0, (double)want / (double)std::max(w, h));
            const UINT   tw = std::max<UINT>(1, (UINT)(w * k + 0.5)), th = std::max<UINT>(1, (UINT)(h * k + 0.5));
            IWICBitmapSource* src = frame;
            if ((tw != w || th != h) && SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(frame, tw, th, WICBitmapInterpolationModeFant)))
                src = scaler;
            UINT sw = 0, sh = 0;
            src->GetSize(&sw, &sh);
            if (SUCCEEDED(factory->CreateFormatConverter(&conv)) &&
                SUCCEEDED(conv->Initialize(src, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                           WICBitmapPaletteTypeCustom))) {
                rgba.resize((size_t)sw * sh * 4);
                if (SUCCEEDED(conv->CopyPixels(nullptr, sw * 4, (UINT)rgba.size(), rgba.data()))) {
                    width  = (int)sw;
                    height = (int)sh;
                    ok     = true;
                }
            }
        }
    }
    if (conv)
        conv->Release();
    if (scaler)
        scaler->Release();
    if (frame)
        frame->Release();
    if (decoder)
        decoder->Release();
    if (stream)
        stream->Release();
    return ok;
}

// Whether a device's file may have a thumbnail of its own (asking for one of
// a text file is a round trip to the device for nothing).
bool media_name(const std::wstring& path)
{
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || path.find(L'\\', dot) != std::wstring::npos)
        return false;
    std::wstring e = path.substr(dot + 1);
    for (wchar_t& c : e)
        c = (wchar_t)towlower(c);
    // (A camera's RAW shots and a camcorder's clips have thumbnails on it too.)
    static const wchar_t* const kinds[] = { L"jpg", L"jpeg", L"png", L"gif", L"webp", L"heic", L"heif", L"avif", L"bmp",
                                            L"tif", L"tiff", L"dng", L"cr2", L"cr3", L"crw", L"nef", L"nrw", L"arw", L"srf",
                                            L"sr2", L"orf", L"raf", L"rw2", L"rwl", L"pef", L"srw", L"x3f", L"3fr", L"iiq",
                                            L"mp4", L"mov", L"3gp", L"mkv", L"webm", L"avi", L"m4v", L"mts", L"m2ts", L"mpg",
                                            L"mpeg", L"wmv" };
    for (const wchar_t* k : kinds)
        if (e == k)
            return true;
    return false;
}

// The icon's place in the system's image list.
int system_index(const std::wstring& key)
{
    SHFILEINFOW info{};
    // "s<n>": one of the shell's stock icons (a phone, a camera, a card).
    if (key[0] == L's') {
        SHSTOCKICONINFO si{};
        si.cbSize = sizeof si;
        if (SUCCEEDED(::SHGetStockIconInfo((SHSTOCKICONID)_wtoi(key.c_str() + 1), SHGSI_SYSICONINDEX, &si)))
            return si.iSysImageIndex;
        return 0;
    }
    if (key[0] == L't') {
        const bool         folder = key.size() > 1 && key[1] == L'/';
        const std::wstring probe  = folder ? std::wstring(L"folder") : L"x" + key.substr(1);
        ::SHGetFileInfoW(probe.c_str(), folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &info, sizeof info,
                         SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES);
        return info.iIcon;
    }
    // One item: through its ID list, which a shell folder's entries have and a path alone may not parse to.
    const std::wstring path = key.substr(1);
    PIDLIST_ABSOLUTE   id   = nullptr;
    if (SUCCEEDED(::SHParseDisplayName(path.c_str(), nullptr, &id, 0, nullptr)) && id) {
        ::SHGetFileInfoW((LPCWSTR)id, 0, &info, sizeof info, SHGFI_SYSICONINDEX | SHGFI_PIDL);
        ::CoTaskMemFree(id);
    }
    return info.iIcon;
}

std::wstring lower(const wchar_t* s, int len);
bool         from_list(int which, int index, std::vector<uint8_t>& rgba, int& width, int& height);
bool         only_corner(const std::vector<uint8_t>& rgba, int w, int h, int side);

bool provide(const char* id, int want_w, int want_h, std::vector<uint8_t>& rgba, int& width, int& height)
{
    std::wstring key;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        const auto it = g_keys.find(atoi(id));
        if (it == g_keys.end())
            return false;
        it->second.used = ++g_tick;
        key             = it->second.key;
    }
    // Another system's program (an AppImage, an APK, a Linux program with a
    // launcher beside it): its own picture, read out of the file -- the shell
    // has none for it (src/appicons.h). Told by its name first, so no other
    // item pays for the asking; and one that turns out to have no picture is
    // given its kind's, as a row had before these were looked into -- not
    // asked of the shell item by item.
    if (key[0] == L'i' || key[0] == L'h' || key[0] == L'H') {
        const std::wstring path = key.substr(1, key[0] == L'i' ? std::wstring::npos : key.find(L'\x1f', 1) - 1);
        if (appicons::named(path) && !mtp::is_mtp(path) && !shellfolder::is_shell(path)) {
            bool a_file = false;
            if (appicons::pixels(path, want_w > want_h ? want_w : want_h, rgba, width, height, nullptr, &a_file))
                return true;
            if (a_file && key[0] == L'i') {
                const size_t dot = path.find_last_of(L'.');
                const bool   ext = dot != std::wstring::npos && path.find(L'\\', dot) == std::wstring::npos;
                key              = ext ? L"t" + lower(path.c_str() + dot, (int)(path.size() - dot)) : std::wstring(L"t");
            }
        }
    }
    // A thumbnail (or the icon in its place), at the size asked: "h<path>",
    // "H<path>" -- then, after a unit separator, what the file was when its row
    // was made (for_thumb): not part of its path.
    if (key[0] == L'h' || key[0] == L'H') {
        const size_t stamp = key.find(L'\x1f');
        if (stamp != std::wstring::npos)
            key.erase(stamp);
        enter_apartment();
        const int side = want_w > want_h ? want_w : want_h;
        const std::wstring path = key.substr(1);
        const bool         device = mtp::is_mtp(path);
        if (!device && thumbnail(path, key[0] == L'H', side > 0 ? side : 96, rgba, width, height))
            return true;
        // A device's file: its own thumbnail when it has one.
        if (device && key[0] == L'h' && media_name(path) && device_thumbnail(path, side > 0 ? side : 96, rgba, width, height))
            return true;
        // Else its kind's icon (below, at this size) -- a disk item the shell
        // gave no picture of too (a path past MAX_PATH, a name ending in a dot
        // or a space, gone a moment ago): its cell was left empty, while the
        // other views showed the same item with its icon.
        const size_t dot = path.find_last_of(L'.');
        const bool   ext = dot != std::wstring::npos && path.find(L'\\', dot) == std::wstring::npos;
        bool         dir;
        if (device) {
            mtp::Info info;
            dir = !ext && !(mtp::stat(path, info) && !info.dir);
        } else {
            const DWORD a = ::GetFileAttributesW(long_path(path).c_str());
            dir = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
        }
        // (A folder, a file by its extension, or one with none: the plain file's picture.)
        key = dir ? std::wstring(L"t/") : ext ? L"t" + lower(path.c_str() + dot, (int)(path.size() - dot)) : std::wstring(L"t.");
    }
    // The picture worker has no apartment of its own; the shell wants one.
    enter_apartment();
    // One item's place in the list (a program, a shortcut, a folder with its
    // own icon): parsed and asked of the shell under a lock of its own, one
    // item at a time. Under g_one it held every icon of every window while a
    // shortcut to an offline share, or a program on a slow one, answered
    // (seconds); the kinds' icons go on meanwhile.
    int  index = 0;
    bool known = false;
    if (key[0] == L'i') {
        std::lock_guard<std::mutex> one_item(g_item);
        index = system_index(key);
        known = true;
    }
    std::lock_guard<std::mutex> only(g_one);
    if (!known)
        index = system_index(key);
    const int want = want_w > want_h ? want_w : want_h;
    // The list whose icons are the size asked for, or the next one up.
    const int which = want <= 16 ? SHIL_SMALL : want <= 32 ? SHIL_LARGE : want <= 48 ? SHIL_EXTRALARGE : SHIL_JUMBO;
    if (!from_list(which, index, rgba, width, height))
        return false;
    // An icon with no 256 px picture of its own comes out of the jumbo list as
    // its 48 (or 32) px one in the top-left corner of the 256 square: scaled
    // down, a small icon off to one side. Then the 48 px list's, which DIL scales.
    if (which == SHIL_JUMBO && width > 48 && height > 48 && only_corner(rgba, width, height, 48)) {
        std::vector<uint8_t> list48;
        int                  sw = 0, sh = 0;
        if (from_list(SHIL_EXTRALARGE, index, list48, sw, sh)) {
            rgba.swap(list48);
            width  = sw;
            height = sh;
        }
    }
    return true;
}

// Every pixel outside the top-left `side` x `side` square is see-through.
bool only_corner(const std::vector<uint8_t>& rgba, int w, int h, int side)
{
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = rgba.data() + (size_t)y * (size_t)w * 4;
        for (int x = y < side ? side : 0; x < w; ++x)
            if (row[x * 4 + 3] != 0)
                return false;
    }
    return true;
}

// Icon `index` of the system's image list `which` (SHIL_...) as straight RGBA. Under g_one.
bool from_list(int which, int index, std::vector<uint8_t>& rgba, int& width, int& height)
{
    IImageList*  list  = nullptr;
    HICON        icon  = nullptr;
    bool         ok    = false;
    if (SUCCEEDED(::SHGetImageList(which, IID_PPV_ARGS(&list))) && list) {
        list->GetIcon(index, ILD_TRANSPARENT, &icon);
        int w = 0, h = 0;
        list->GetIconSize(&w, &h);
        list->Release();
        if (icon && w > 0 && h > 0) {
            BITMAPINFO bi{};
            bi.bmiHeader.biSize        = sizeof bi.bmiHeader;
            bi.bmiHeader.biWidth       = w;
            bi.bmiHeader.biHeight      = -h;   // top row first
            bi.bmiHeader.biPlanes      = 1;
            bi.bmiHeader.biBitCount    = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            void*         bits = nullptr;
            const HDC     dc   = ::CreateCompatibleDC(nullptr);
            const HBITMAP bmp  = ::CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (dc && bmp && bits) {
                const HGDIOBJ old = ::SelectObject(dc, bmp);
                memset(bits, 0, (size_t)w * (size_t)h * 4);
                ::DrawIconEx(dc, 0, 0, icon, w, h, 0, nullptr, DI_NORMAL);
                ::GdiFlush();
                rgba.resize((size_t)w * (size_t)h * 4);
                const uint8_t* src   = (const uint8_t*)bits;
                bool           alpha = false;
                for (size_t k = 0; k < (size_t)w * (size_t)h && !alpha; ++k)
                    alpha = src[k * 4 + 3] != 0;
                // An old icon has no alpha, only its mask: drawn once more over
                // white, a pixel the same over both is the icon's, one that
                // follows the background is see-through. (Black was taken for
                // see-through, and a black outline went with it.)
                std::vector<uint8_t> over_black;
                if (!alpha) {
                    over_black.assign(src, src + (size_t)w * (size_t)h * 4);
                    memset(bits, 0xFF, (size_t)w * (size_t)h * 4);
                    ::DrawIconEx(dc, 0, 0, icon, w, h, 0, nullptr, DI_NORMAL);
                    ::GdiFlush();
                    src = over_black.data();   // the colours as drawn over black; `bits` over white
                }
                const uint8_t* white = (const uint8_t*)bits;
                for (size_t k = 0; k < (size_t)w * (size_t)h; ++k) {
                    // BGRA, premultiplied when the icon has an alpha channel.
                    uint8_t b = src[k * 4], g = src[k * 4 + 1], r = src[k * 4 + 2], a = src[k * 4 + 3];
                    if (!alpha)
                        a = (b == white[k * 4] && g == white[k * 4 + 1] && r == white[k * 4 + 2]) ? 255 : 0;
                    else if (a > 0 && a < 255) {
                        r = (uint8_t)std::min(255, (r * 255 + a / 2) / a);
                        g = (uint8_t)std::min(255, (g * 255 + a / 2) / a);
                        b = (uint8_t)std::min(255, (b * 255 + a / 2) / a);
                    }
                    rgba[k * 4]     = r;
                    rgba[k * 4 + 1] = g;
                    rgba[k * 4 + 2] = b;
                    rgba[k * 4 + 3] = a;
                }
                width  = w;
                height = h;
                ok     = true;
                ::SelectObject(dc, old);
            }
            if (bmp)
                ::DeleteObject(bmp);
            if (dc)
                ::DeleteDC(dc);
        }
        if (icon)
            ::DestroyIcon(icon);
    }
    return ok;
}

std::wstring lower(const wchar_t* s, int len)
{
    std::wstring out(s, (size_t)len);
    for (wchar_t& c : out)
        if (c >= L'A' && c <= L'Z')
            c = (wchar_t)(c - L'A' + L'a');
    return out;
}

} // namespace

void start() { dil::add_image_sized_provider("fxicon", &provide); }

std::string for_type(const wchar_t* ext, int len, bool folder)
{
    return source_of(folder ? std::wstring(L"t/") : L"t" + lower(ext, len));
}

// (Overview, Filo's own place, has This PC's picture.)
std::string for_item(const std::wstring& path, uint64_t)
{
    // A device or one of its storages: the shell's stock picture of its kind
    // (a device with one storage is the device). A folder on it: a folder's.
    // (Only folders come here with a path on a device -- Recent, Pinned, the
    // palette; a device listing's rows are pictured by their kind, having no
    // paths. By the name's dot, "com.whatsapp" and ".thumbnails" were files.)
    if (mtp::is_mtp(path)) {
        mtp::Where w;
        mtp::split(path, w);
        if (!w.parts.empty())
            return for_type(L"", 0, true);
        mtp::Device d;
        const bool  known = mtp::device(w.device, d);
        int         id    = SIID_DEVICECELLPHONE;
        if (known && w.storage && d.storages.size() > 1)
            id = SIID_DRIVEREMOVE;   // one storage of several: a card-like drive
        else if (known && d.kind == mtp::Kind::Camera)
            id = SIID_DEVICECAMERA;
        else if (known && d.kind == mtp::Kind::Player)
            id = SIID_DEVICEAUDIOPLAYER;
        return source_of(L"s" + std::to_wstring(id));
    }
    return source_of(L"i" + (path == shellfolder::kOverview ? std::wstring(shellfolder::kThisPC) : path));
}

std::string for_thumb(const std::wstring& path, bool thumbnail, uint64_t stamp)
{
    return source_of((thumbnail ? L"h" : L"H") + path + L'\x1f' + std::to_wstring(stamp));
}

bool own_folder_icon(uint32_t attrs)
{
    return (attrs & FILE_ATTRIBUTE_DIRECTORY) && (attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_SYSTEM)) &&
           !(attrs & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool own_icon(const wchar_t* ext, int len)
{
    static const wchar_t* const own[] = { L".exe", L".lnk", L".ico", L".cur", L".ani", L".url", L".scr", L".appref-ms" };
    const std::wstring          e     = lower(ext, len);
    for (const wchar_t* o : own)
        if (e == o)
            return true;
    return appicons::by_ext(ext, len);   // (another system's program)
}

} // namespace icons
} // namespace fx
