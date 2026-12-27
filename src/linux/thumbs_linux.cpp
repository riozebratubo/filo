// The desktop's thumbnail cache, read and added to: src/linux/thumbs_linux.h.
//
// A thumbnail is a PNG in thumbnails/<size>/<md5 of the URI>.png -- "normal"
// (128 pixels at most a side), "large" (256), "x-large" (512), "xx-large"
// (1024) -- that says in its text chunks which file it is of (Thumb::URI) and
// what that file's modified time was (Thumb::MTime): one that says another
// time is stale, and is made again. Written under another name and renamed
// into place, readable by the user alone, as the specification asks.
#include "src/linux/thumbs_linux.h"

#include "src/linux/mime_linux.h"
#include "src/os.h"

#include "dil/crypto/dil_crypto.h"
#include "dil/runtime/dil.h"
#include "third_party/miniz/miniz.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_set>

namespace fx {
namespace thumbs {

namespace {

const struct
{
    const char* dir;
    int         side;
} kSizes[] = { { "normal", 128 }, { "large", 256 }, { "x-large", 512 }, { "xx-large", 1024 } };
const int kSizeCount = 4;

// A picture larger than this is not read to make its thumbnail.
const uint64_t kMostBytes = 96ull << 20;

Loader g_loader = nullptr;

// Files no thumbnail could be made of (by URI and time): not tried again
// while Filo runs.
std::mutex                      g_failed_m;
std::unordered_set<std::string> g_failed;

const std::string& cache_root()
{
    static const std::string root = [] {
        std::string c = os::env("XDG_CACHE_HOME");
        if (c.empty() || c[0] != '/') {
            const std::string home = os::known_folder(os::Folder::Home);
            c                      = home.empty() ? std::string() : home + "/.cache";
        }
        return c.empty() ? c : c + "/thumbnails";
    }();
    return root;
}

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

void put_be32(std::string& s, uint32_t v)
{
    s.push_back((char)(v >> 24));
    s.push_back((char)(v >> 16));
    s.push_back((char)(v >> 8));
    s.push_back((char)v);
}

const uint8_t kPngSig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };

// A PNG's text chunk `key`, among those before its pixels; "" when none.
std::string png_text(const std::string& png, const char* key)
{
    if (png.size() < 8 || memcmp(png.data(), kPngSig, 8) != 0)
        return std::string();
    const size_t   klen = strlen(key);
    const uint8_t* p    = (const uint8_t*)png.data();
    size_t         at   = 8;
    while (at + 12 <= png.size()) {
        const uint32_t len = be32(p + at);
        if (len > png.size() || at + 12 + len > png.size())
            break;
        const char* type = png.data() + at + 4;
        if (memcmp(type, "IDAT", 4) == 0 || memcmp(type, "IEND", 4) == 0)
            break;
        if (memcmp(type, "tEXt", 4) == 0 && len > klen && memcmp(type + 4, key, klen) == 0 && type[4 + klen] == 0)
            return std::string(type + 4 + klen + 1, len - klen - 1);
        at += 12 + len;
    }
    return std::string();
}

std::string text_chunk(const char* key, const std::string& value)
{
    std::string body = "tEXt";
    body += key;
    body.push_back('\0');
    body += value;
    std::string out;
    put_be32(out, (uint32_t)(body.size() - 4));
    out += body;
    put_be32(out, (uint32_t)mz_crc32(MZ_CRC32_INIT, (const unsigned char*)body.data(), body.size()));
    return out;
}

// A JPEG's Exif orientation (1..8); 1 when it says none.
int jpeg_orientation(const std::string& b)
{
    const uint8_t* p = (const uint8_t*)b.data();
    const size_t   n = b.size();
    if (n < 4 || p[0] != 0xff || p[1] != 0xd8)
        return 1;
    size_t at = 2;
    while (at + 4 <= n && p[at] == 0xff) {
        const uint8_t marker = p[at + 1];
        if (marker == 0xda || marker == 0xd9)
            break;
        const size_t len = (size_t)p[at + 2] << 8 | p[at + 3];
        if (len < 2 || at + 2 + len > n)
            break;
        if (marker == 0xe1 && len >= 16 && memcmp(p + at + 4, "Exif\0\0", 6) == 0) {
            const uint8_t* t    = p + at + 10;
            const size_t   tlen = len - 8;
            if (tlen < 8)
                return 1;
            const bool le  = t[0] == 'I';
            const auto u16 = [&](size_t o) { return le ? (uint32_t)(t[o] | t[o + 1] << 8) : (uint32_t)(t[o] << 8 | t[o + 1]); };
            const auto u32 = [&](size_t o) { return le ? u16(o) | u16(o + 2) << 16 : u16(o) << 16 | u16(o + 2); };
            const size_t ifd = u32(4);
            if (ifd + 2 > tlen)
                return 1;
            const size_t count = u16(ifd);
            for (size_t i = 0; i < count; ++i) {
                const size_t e = ifd + 2 + i * 12;
                if (e + 12 > tlen)
                    break;
                if (u16(e) == 0x0112) {
                    const uint32_t v = u16(e + 8);
                    return v >= 1 && v <= 8 ? (int)v : 1;
                }
            }
            return 1;
        }
        at += 2 + len;
    }
    return 1;
}

// The picture turned as its orientation says.
void orient(int o, std::vector<uint8_t>& rgba, int& w, int& h)
{
    if (o <= 1 || o > 8)
        return;
    const bool           swap = o >= 5;
    const int            nw = swap ? h : w, nh = swap ? w : h;
    std::vector<uint8_t> out((size_t)nw * nh * 4);
    for (int y = 0; y < nh; ++y)
        for (int x = 0; x < nw; ++x) {
            int sx = x, sy = y;
            switch (o) {
            case 2: sx = w - 1 - x; break;
            case 3: sx = w - 1 - x; sy = h - 1 - y; break;
            case 4: sy = h - 1 - y; break;
            case 5: sx = y; sy = x; break;
            case 6: sx = y; sy = h - 1 - x; break;
            case 7: sx = w - 1 - y; sy = h - 1 - x; break;
            case 8: sx = w - 1 - y; sy = x; break;
            }
            memcpy(&out[((size_t)y * nw + x) * 4], &rgba[((size_t)sy * w + sx) * 4], 4);
        }
    rgba.swap(out);
    w = nw;
    h = nh;
}

// Made smaller to fit `side` a side, each new pixel the mean of the ones it
// covers (colour weighed by how opaque each is). One that fits is left.
void fit(std::vector<uint8_t>& rgba, int& w, int& h, int side)
{
    if (w <= side && h <= side)
        return;
    int nw = w >= h ? side : (int)((int64_t)w * side / h);
    int nh = h >= w ? side : (int)((int64_t)h * side / w);
    if (nw < 1)
        nw = 1;
    if (nh < 1)
        nh = 1;
    std::vector<uint8_t> out((size_t)nw * nh * 4);
    for (int y = 0; y < nh; ++y) {
        const int y0 = (int)((int64_t)y * h / nh);
        int       y1 = (int)((int64_t)(y + 1) * h / nh);
        if (y1 <= y0)
            y1 = y0 + 1;
        for (int x = 0; x < nw; ++x) {
            const int x0 = (int)((int64_t)x * w / nw);
            int       x1 = (int)((int64_t)(x + 1) * w / nw);
            if (x1 <= x0)
                x1 = x0 + 1;
            uint64_t r = 0, g = 0, b = 0, a = 0;
            for (int sy = y0; sy < y1; ++sy) {
                const uint8_t* s = &rgba[((size_t)sy * w + x0) * 4];
                for (int sx = x0; sx < x1; ++sx, s += 4) {
                    r += (uint64_t)s[0] * s[3];
                    g += (uint64_t)s[1] * s[3];
                    b += (uint64_t)s[2] * s[3];
                    a += s[3];
                }
            }
            uint8_t*       d = &out[((size_t)y * nw + x) * 4];
            const uint64_t n = (uint64_t)(y1 - y0) * (x1 - x0);
            if (a) {
                d[0] = (uint8_t)(r / a);
                d[1] = (uint8_t)(g / a);
                d[2] = (uint8_t)(b / a);
            }
            d[3] = (uint8_t)(a / n);
        }
    }
    rgba.swap(out);
    w = nw;
    h = nh;
}

bool make_dirs(const std::string& dir)
{
    struct stat st;
    if (::stat(dir.c_str(), &st) == 0)
        return S_ISDIR(st.st_mode);
    const size_t slash = dir.find_last_of('/');
    if (slash == std::string::npos || slash == 0 || !make_dirs(dir.substr(0, slash)))
        return false;
    return ::mkdir(dir.c_str(), 0700) == 0 || errno == EEXIST;
}

// Kept in the cache for the others (and for the next time). Nothing is said
// when it could not be: the picture is shown all the same.
void keep(const std::string& dir, const std::string& name, const std::string& uri, const struct stat& st,
          const std::string& type, const std::vector<uint8_t>& rgba, int w, int h)
{
    if (!make_dirs(dir))
        return;
    size_t len = 0;
    void*  png = tdefl_write_image_to_png_file_in_memory_ex(rgba.data(), w, h, 4, &len, 6, MZ_FALSE);
    if (!png)
        return;
    // The texts go right after the header chunk (8 bytes, then IHDR's 25).
    std::string out((const char*)png, len < 33 ? 0 : 33);
    if (!out.empty()) {
        out += text_chunk("Thumb::URI", uri);
        out += text_chunk("Thumb::MTime", std::to_string((long long)st.st_mtime));
        out += text_chunk("Thumb::Size", std::to_string((long long)st.st_size));
        if (!type.empty())
            out += text_chunk("Thumb::Mimetype", type);
        out += text_chunk("Software", "Filo");
        out.append((const char*)png + 33, len - 33);
    }
    mz_free(png);
    if (out.empty())
        return;
    const std::string tmp = dir + "/" + name + "." + std::to_string((long)::getpid()) + ".tmp";
    const int         fd  = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return;
    size_t done = 0;
    while (done < out.size()) {
        const ssize_t n = ::write(fd, out.data() + done, out.size() - done);
        if (n <= 0)
            break;
        done += (size_t)n;
    }
    ::close(fd);
    if (done != out.size() || ::rename(tmp.c_str(), (dir + "/" + name).c_str()) != 0)
        ::unlink(tmp.c_str());
}

// The cache's own picture of the file at size `i`, when it is of the file as it is now.
bool cached(int i, const std::string& name, const std::string& uri, const struct stat& st, std::vector<uint8_t>& rgba,
            int& w, int& h)
{
    const std::string file = cache_root() + "/" + kSizes[i].dir + "/" + name;
    struct stat       ts;
    if (::stat(file.c_str(), &ts) != 0 || !S_ISREG(ts.st_mode))
        return false;
    std::string png, error;
    if (!os::read_file(file, png, 32 << 20))
        return false;
    if (png_text(png, "Thumb::URI") != uri || png_text(png, "Thumb::MTime") != std::to_string((long long)st.st_mtime))
        return false;
    return dil::decode_image_bytes((const uint8_t*)png.data(), png.size(), rgba, w, h, error) && w > 0 && h > 0;
}

// The file's own picture, fitted into `side`; `type`: its kind, by its name.
bool make(const std::string& path, const struct stat& st, const std::string& type, int side, std::vector<uint8_t>& rgba,
          int& w, int& h)
{
    if (type.compare(0, 6, "image/") != 0 || (uint64_t)st.st_size > kMostBytes || st.st_size <= 0)
        return false;
    std::string bytes, error;
    if (os::read_file(path, bytes, kMostBytes + 1) &&
        dil::decode_image_bytes((const uint8_t*)bytes.data(), bytes.size(), rgba, w, h, error, side, side) && w > 0 &&
        h > 0) {
        orient(jpeg_orientation(bytes), rgba, w, h);
        fit(rgba, w, h, side);
        return true;
    }
    bytes.clear();
    bytes.shrink_to_fit();
    if (g_loader && g_loader(path, side, rgba, w, h) && w > 0 && h > 0) {
        fit(rgba, w, h, side);
        return true;
    }
    return false;
}

} // namespace

void set_loader(Loader fn) { g_loader = fn; }

std::string uri_of(const std::string& path)
{
    static const char kHex[] = "0123456789ABCDEF";
    std::string       out    = "file://";
    for (const unsigned char c : path) {
        const bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                           (c != 0 && strchr("-._~!$&'()*+,;=:@/", c));
        if (plain)
            out.push_back((char)c);
        else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 15]);
        }
    }
    return out;
}

std::string name_of(const std::string& uri)
{
    dil::crypto::Md5 md5;
    md5.update(uri.data(), uri.size());
    const std::string d      = md5.finish();
    static const char kHex[] = "0123456789abcdef";
    std::string       out;
    for (const unsigned char c : d) {
        out.push_back(kHex[c >> 4]);
        out.push_back(kHex[c & 15]);
    }
    return out + ".png";
}

bool get(const std::string& path, int want, std::vector<uint8_t>& rgba, int& width, int& height)
{
    struct stat st;
    if (path.empty() || path[0] != '/' || ::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    const std::string& root = cache_root();
    const std::string  leaf = path.substr(path.find_last_of('/') + 1);
    const std::string  type = mime::of_name(leaf);
    // A thumbnail is its own picture: none is made of it, and none kept.
    const bool inside = !root.empty() && path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
                        path[root.size()] == '/';
    if (root.empty() || inside)
        return make(path, st, type, want > 0 ? want : 256, rgba, width, height);

    int at = 0;
    while (at + 1 < kSizeCount && kSizes[at].side < want)
        ++at;
    const std::string uri  = uri_of(path);
    const std::string name = name_of(uri);
    // The size asked for, then the larger ones.
    for (int i = at; i < kSizeCount; ++i)
        if (cached(i, name, uri, st, rgba, width, height))
            return true;
    const std::string fail_key = uri + '\n' + std::to_string((long long)st.st_mtime);
    bool              failed;
    {
        std::lock_guard<std::mutex> lock(g_failed_m);
        failed = g_failed.count(fail_key) != 0;
    }
    if (!failed) {
        if (make(path, st, type, kSizes[at].side, rgba, width, height)) {
            keep(root + "/" + kSizes[at].dir, name, uri, st, type, rgba, width, height);
            return true;
        }
        if (type.compare(0, 6, "image/") == 0) {
            std::lock_guard<std::mutex> lock(g_failed_m);
            g_failed.insert(fail_key);
        }
    }
    // A smaller one is better than none.
    for (int i = at - 1; i >= 0; --i)
        if (cached(i, name, uri, st, rgba, width, height))
            return true;
    return false;
}

} // namespace thumbs
} // namespace fx
