// See src/zipnames.h. (Moved here as it was, from src/zip.cpp's parts_of().)
#include "src/zipnames.h"

#include "src/listing.h"

namespace fx {
namespace zip {

std::vector<fx::PathStr> safe_parts(const fx::PathStr& name, bool back)
{
    std::vector<fx::PathStr>  out;
    fx::PathStr               part;
    auto flush = [&] {
        // ".." before the trailing dots go: trimmed first, it came out empty
        // and was passed over -- "../../x" was extracted as "x" at the top,
        // not refused. (Spaces round it are what Windows drops too.)
        {
            size_t a = 0, b = part.size();
            while (a < b && part[a] == FX_T(' '))
                ++a;
            while (b > a && part[b - 1] == FX_T(' '))
                --b;
            if (part.compare(a, b - a, FX_T("..")) == 0) {
                out.push_back(FX_T(".."));   // marks the entry as unsafe
                part.clear();
                return;
            }
        }
        // (What Windows cannot keep in a name -- a dot or a space at its end,
        // a device's name -- is changed only there: on one tree "a." and
        // "con" are names like any other, and only "." is nothing to make.)
        if (!fx::kDrivePaths) {
            if (part != FX_T(".") && !part.empty())
                out.push_back(part);
            part.clear();
            return;
        }
        while (!part.empty() && (part.back() == FX_T(' ') || part.back() == FX_T('.')))
            part.pop_back();
        if (part.empty()) {
            // "." or only dots: nothing to make
        } else
            out.push_back(device_name(part) ? FX_T("_") + part : part);
        part.clear();
    };
    for (size_t i = 0; i < name.size(); ++i) {
        fx::Char ch = name[i];
        if (ch == FX_T('/') || ch == fx::kSep || (back && ch == FX_T('\\'))) {
            flush();
            continue;
        }
        if (fx::kDrivePaths && ch == FX_T(':') && i == 1 && out.empty()) {   // "C:" at the start
            part.clear();
            continue;
        }
        // (The rest only where a name cannot have them: "a:b" is a name on one tree.)
        if ((unsigned)ch < 32 || (fx::kDrivePaths && fx::tchr(FX_T("<>:\"|?*"), ch)))
            ch = FX_T('_');
        part += ch;
    }
    flush();
    for (const fx::PathStr& p : out)
        if (p == FX_T(".."))
            return {};
    return out;
}

} // namespace zip
} // namespace fx
