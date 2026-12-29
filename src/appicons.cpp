// The pictures other systems' programs carry (src/appicons.h).
//
// An AppImage (type 2) is a program (ELF, "AI\2" at its ninth byte) with a
// SquashFS 4 file system after it, found where the program's section headers
// end and read as far as one small file goes: the root folder's names, a link
// followed, the file's blocks and its tail in a fragment. gzip (miniz) and
// zstd (third_party/zstd) are unpacked; an image packed another way has none.
//
// An APK is a zip. Its AndroidManifest.xml (Android's binary XML) names the
// launcher icon by a resource's number; resources.arsc says which files that
// resource is, one per screen density. The densest one that is a picture is
// taken. Where the only one is an adaptive icon (an XML naming a foreground
// and a background), the two are put together when both are pictures or the
// background is a colour; one drawn as a vector is not drawn here.
#include "src/appicons.h"

#include "src/listing.h"   // narrow(), widen()
#include "third_party/miniz/miniz.h"

#include "dil/runtime/dil.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

extern "C" {
// third_party/zstd/zstddeclib.c
struct ZSTD_DCtx_s;
ZSTD_DCtx_s* ZSTD_createDCtx(void);
size_t       ZSTD_decompressDCtx(ZSTD_DCtx_s* ctx, void* dst, size_t dst_capacity, const void* src, size_t src_size);
unsigned     ZSTD_isError(size_t code);
}

namespace fx {
namespace appicons {

namespace {

const size_t   kMostIcon   = 8u << 20;     // a picture larger than this is left
const size_t   kMostTable  = 96u << 20;    // ...and an APK's table of resources
const uint32_t kMetaBlock  = 8192;
const uint32_t kNoFragment = 0xFFFFFFFFu;

SvgReader         g_svg = nullptr;
std::atomic<bool> g_android{ true }, g_linux{ false };   // until set_shown() (src/bridge.cpp, from the settings)
std::atomic<int>  g_most_bare{ 10 };                     // set_most_bare()

uint16_t u16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t u32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
uint64_t u64(const uint8_t* p) { return (uint64_t)u32(p) | (uint64_t)u32(p + 4) << 32; }

// The file, read a piece at a time.
struct Source
{
    os::File file;
    int64_t  size = 0;

    bool open(const PathStr& path) { return file.open_read(path) && file.size(size) && size > 0; }
    bool at(uint64_t where, void* into, size_t n)
    {
        uint8_t* p = (uint8_t*)into;
        while (n > 0) {
            uint32_t       got  = 0;
            const uint32_t take = n > (64u << 20) ? (64u << 20) : (uint32_t)n;
            if (!file.read_at(where, p, take, got) || got == 0)
                return false;
            p     += got;
            where += got;
            n     -= got;
        }
        return true;
    }
};

bool starts(const std::string& s, const char* with, size_t n) { return s.size() >= n && memcmp(s.data(), with, n) == 0; }

bool is_bitmap(const std::string& bytes);

bool is_svg(const std::string& bytes)
{
    const size_t tag = bytes.find('<');
    return tag != std::string::npos && tag < 64 && bytes.find("<svg") != std::string::npos;
}

// A picture as its file holds it, into pixels -- shrunk toward `want` while it
// is decoded (a row's picture is small; an AppImage's may be 1024 a side).
bool decode(const std::string& bytes, int want, std::vector<uint8_t>& rgba, int& width, int& height)
{
    if (bytes.size() < 16)
        return false;
    if (is_bitmap(bytes)) {
        std::string error;
        return dil::decode_image_bytes((const uint8_t*)bytes.data(), bytes.size(), rgba, width, height, error, want, want) &&
               width > 0 && height > 0;
    }
    return g_svg && is_svg(bytes) && g_svg(bytes, want, rgba, width, height);
}

bool is_bitmap(const std::string& bytes)
{
    return starts(bytes, "\x89PNG", 4) || starts(bytes, "\xFF\xD8", 2) || starts(bytes, "GIF8", 4) ||
           (bytes.size() > 12 && starts(bytes, "RIFF", 4) && memcmp(bytes.data() + 8, "WEBP", 4) == 0);
}

// ---- an AppImage ---------------------------------------------------------------------

struct Image
{
    Source&  src;
    uint64_t base       = 0;   // where the file system starts in the file
    uint32_t block_size = 0;
    uint32_t frag_count = 0;
    uint16_t compressor = 0;   // 1 gzip, 6 zstd
    uint64_t inodes = 0, dirs = 0, frags = 0;   // the tables, from `base`

    explicit Image(Source& s) : src(s) {}

    // `packed` unpacked into `out`, which is at most `most` bytes.
    bool unpack(const std::vector<uint8_t>& packed, size_t most, std::vector<uint8_t>& out) const
    {
        out.resize(most);
        if (compressor == 1) {
            mz_ulong n = (mz_ulong)most;
            if (mz_uncompress(out.data(), &n, packed.data(), (mz_ulong)packed.size()) != MZ_OK)
                return false;
            out.resize((size_t)n);
            return true;
        }
        if (compressor == 6) {
            // (One context a thread, kept: made anew for every block it was most of the work.)
            static thread_local ZSTD_DCtx_s* ctx = ZSTD_createDCtx();
            if (!ctx)
                return false;
            const size_t n = ZSTD_decompressDCtx(ctx, out.data(), most, packed.data(), packed.size());
            if (ZSTD_isError(n) || n > most)
                return false;
            out.resize(n);
            return true;
        }
        return false;
    }

    // The metadata block at `at` (from `base`), unpacked; `next`: where the one after it starts.
    bool meta_block(uint64_t at, std::vector<uint8_t>& out, uint64_t& next) const
    {
        uint8_t head[2];
        if (!src.at(base + at, head, 2))
            return false;
        const uint16_t h    = u16(head);
        const uint32_t size = h & 0x7FFF;
        if (size == 0 || size > kMetaBlock)
            return false;
        std::vector<uint8_t> raw(size);
        if (!src.at(base + at + 2, raw.data(), size))
            return false;
        next = at + 2 + size;
        if (h & 0x8000) {   // kept as it is
            out.swap(raw);
            return true;
        }
        return unpack(raw, kMetaBlock, out);
    }
};

// Bytes read one after another out of a table's metadata blocks.
struct Meta
{
    const Image&         im;
    uint64_t             next = 0;
    std::vector<uint8_t> block;
    size_t               at = 0;
    bool                 ok = false;

    Meta(const Image& image, uint64_t block_at, size_t offset) : im(image)
    {
        ok = im.meta_block(block_at, block, next) && offset <= block.size();
        at = offset;
    }
    bool read(void* into, size_t n)
    {
        uint8_t* p = (uint8_t*)into;
        while (ok && n > 0) {
            if (at == block.size()) {
                ok = im.meta_block(next, block, next) && !block.empty();
                at = 0;
                continue;
            }
            const size_t take = n < block.size() - at ? n : block.size() - at;
            memcpy(p, block.data() + at, take);
            p  += take;
            at += take;
            n  -= take;
        }
        return ok;
    }
};

struct Inode
{
    uint16_t type = 0;   // 1 a folder, 2 a file, 3 a link (the extended kinds told as these)
    // A folder: where its names are, and how many bytes of them.
    uint32_t dir_block = 0, dir_offset = 0, dir_size = 0;
    // A file.
    uint64_t              start = 0, size = 0;
    uint32_t              fragment = kNoFragment, frag_offset = 0;
    std::vector<uint32_t> blocks;
    // A link.
    std::string target;
};

bool read_inode(const Image& im, uint64_t ref, Inode& out)
{
    Meta    m(im, im.inodes + (ref >> 16), (size_t)(ref & 0xFFFF));
    uint8_t b[40];
    if (!m.read(b, 16))
        return false;
    const uint16_t type = u16(b);
    switch (type) {
    case 1:   // a folder
        if (!m.read(b, 16))
            return false;
        out.type       = 1;
        out.dir_block  = u32(b);
        out.dir_size   = u16(b + 8);
        out.dir_offset = u16(b + 10);
        return true;
    case 8:   // ...with an index
        if (!m.read(b, 24))
            return false;
        out.type       = 1;
        out.dir_size   = u32(b + 4);
        out.dir_block  = u32(b + 8);
        out.dir_offset = u16(b + 18);
        return true;
    case 2:
    case 9: {
        if (type == 2) {
            if (!m.read(b, 16))
                return false;
            out.start       = u32(b);
            out.fragment    = u32(b + 4);
            out.frag_offset = u32(b + 8);
            out.size        = u32(b + 12);
        } else {
            if (!m.read(b, 40))
                return false;
            out.start       = u64(b);
            out.size        = u64(b + 8);
            out.fragment    = u32(b + 28);
            out.frag_offset = u32(b + 32);
        }
        out.type = 2;
        if (out.size > kMostIcon)
            return false;
        size_t n = (size_t)(out.size / im.block_size);
        if (out.fragment == kNoFragment && out.size % im.block_size)
            ++n;
        out.blocks.resize(n);
        for (uint32_t& s : out.blocks) {
            if (!m.read(b, 4))
                return false;
            s = u32(b);
        }
        return true;
    }
    case 3:
    case 10: {
        if (!m.read(b, 8))
            return false;
        const uint32_t n = u32(b + 4);
        if (n == 0 || n > 4096)
            return false;
        out.type = 3;
        out.target.resize(n);
        return m.read(&out.target[0], n);
    }
    default: return false;
    }
}

// The item called `name` in a folder: its inode's place. Or, with no name, the
// first whose name ends as `tail` does.
bool find_in(const Image& im, const Inode& dir, const std::string& name, const char* tail, uint64_t& ref)
{
    if (dir.type != 1 || dir.dir_size < 3)
        return false;
    Meta   m(im, im.dirs + dir.dir_block, dir.dir_offset);
    size_t left = dir.dir_size - 3;
    while (left >= 12) {
        uint8_t h[12];
        if (!m.read(h, 12))
            return false;
        left -= 12;
        const uint32_t count = u32(h) + 1, start = u32(h + 4);
        if (count > 256)
            return false;
        for (uint32_t i = 0; i < count; ++i) {
            uint8_t e[8];
            if (left < 8 || !m.read(e, 8))
                return false;
            const size_t len = (size_t)u16(e + 6) + 1;
            char         text[257];
            if (len > 256 || left < 8 + len || !m.read(text, len))
                return false;
            left -= 8 + len;
            const std::string item(text, len);
            const size_t      tl = tail ? strlen(tail) : 0;
            if (tail ? item.size() > tl && item.compare(item.size() - tl, tl, tail) == 0 : item == name) {
                ref = (uint64_t)start << 16 | u16(e);
                return true;
            }
        }
    }
    return false;
}

// One of a file's blocks, or its fragment's: `word` its size as stored, with
// the bit that says it was kept as it is.
bool data_block(const Image& im, uint64_t at, uint32_t word, std::vector<uint8_t>& out)
{
    const uint32_t size = word & 0x00FFFFFF;
    if (size == 0 || size > im.block_size)
        return false;
    std::vector<uint8_t> raw(size);
    if (!im.src.at(im.base + at, raw.data(), size))
        return false;
    if (word & 0x01000000) {
        out.swap(raw);
        return true;
    }
    return im.unpack(raw, im.block_size, out);
}

bool read_file(const Image& im, const Inode& f, std::string& bytes)
{
    if (f.type != 2)
        return false;
    bytes.clear();
    bytes.reserve((size_t)f.size);
    uint64_t             at = f.start;
    std::vector<uint8_t> block;
    for (const uint32_t word : f.blocks) {
        const size_t want = (size_t)(f.size - bytes.size() < im.block_size ? f.size - bytes.size() : im.block_size);
        if ((word & 0x00FFFFFF) == 0) {   // a hole: nothing stored
            bytes.append(want, '\0');
            continue;
        }
        if (!data_block(im, at, word, block) || block.size() < want)
            return false;
        bytes.append((const char*)block.data(), want);
        at += word & 0x00FFFFFF;
    }
    if (bytes.size() < f.size) {
        // The tail, in a block shared with other files' tails.
        if (f.fragment == kNoFragment || f.fragment >= im.frag_count)
            return false;
        uint8_t where[8];
        if (!im.src.at(im.base + im.frags + (uint64_t)(f.fragment / 512) * 8, where, 8))
            return false;
        Meta    m(im, u64(where), (size_t)(f.fragment % 512) * 16);
        uint8_t e[16];
        if (!m.read(e, 16) || !data_block(im, u64(e), u32(e + 8), block))
            return false;
        const size_t want = (size_t)(f.size - bytes.size());
        if (f.frag_offset > block.size() || block.size() - f.frag_offset < want)
            return false;
        bytes.append((const char*)block.data() + f.frag_offset, want);
    }
    return bytes.size() == f.size;
}

// The file system after the program: where the program's section headers end.
// `head`: the file's first 64 bytes.
bool open_image(Image& im, const uint8_t* head, uint64_t& root)
{
    if (head[4] == 2)
        im.base = u64(head + 0x28) + (uint64_t)u16(head + 0x3A) * u16(head + 0x3C);
    else
        im.base = (uint64_t)u32(head + 0x20) + (uint64_t)u16(head + 0x2E) * u16(head + 0x30);
    uint8_t h[96];
    if (!im.src.at(im.base, h, 96) || memcmp(h, "hsqs", 4) != 0 || u16(h + 28) != 4)
        return false;
    im.block_size = u32(h + 12);
    im.frag_count = u32(h + 16);
    im.compressor = u16(h + 20);
    root          = u64(h + 32);
    im.inodes     = u64(h + 64);
    im.dirs       = u64(h + 72);
    im.frags      = u64(h + 80);
    return im.block_size >= 4096 && im.block_size <= (1u << 20) && (im.compressor == 1 || im.compressor == 6);
}

// The item at `path` from the root, its links followed (a link's target read
// from the folder the link is in).
bool walk(const Image& im, uint64_t root, std::string path, Inode& out)
{
    for (int hops = 0; hops < 8; ++hops) {
        std::vector<std::string> parts;
        size_t                   at = 0;
        while (at <= path.size()) {
            size_t end = path.find('/', at);
            if (end == std::string::npos)
                end = path.size();
            const std::string part = path.substr(at, end - at);
            at                     = end + 1;
            if (part == "..") {
                if (!parts.empty())
                    parts.pop_back();
            } else if (!part.empty() && part != ".")
                parts.push_back(part);
        }
        Inode       node;
        std::string folder;   // of the part being looked at
        if (!read_inode(im, root, node))
            return false;
        bool again = false;
        for (size_t i = 0; i < parts.size(); ++i) {
            uint64_t ref = 0;
            Inode    item;
            if (!find_in(im, node, parts[i], nullptr, ref) || !read_inode(im, ref, item))
                return false;
            if (item.type == 3) {
                // Followed: the link's target, then what was still to come.
                std::string rest;
                for (size_t k = i + 1; k < parts.size(); ++k)
                    rest += "/" + parts[k];
                path  = (item.target[0] == '/' ? std::string() : folder + "/") + item.target + rest;
                again = true;
                break;
            }
            folder += "/" + parts[i];
            node    = std::move(item);
        }
        if (!again) {
            out = std::move(node);
            return true;
        }
    }
    return false;
}

bool appimage_icon(Source& src, const uint8_t* head, std::string& bytes)
{
    Image    im(src);
    uint64_t root = 0;
    if (!open_image(im, head, root))
        return false;
    Inode node;
    if (walk(im, root, ".DirIcon", node) && read_file(im, node, bytes) && !bytes.empty())
        return true;
    // No .DirIcon: the picture the launcher at the root names, beside it.
    Inode       top;
    uint64_t    ref = 0;
    std::string text;
    if (!read_inode(im, root, top) || !find_in(im, top, std::string(), ".desktop", ref) || !read_inode(im, ref, node) ||
        !read_file(im, node, text))
        return false;
    size_t at = text.find("\nIcon=");
    if (at == std::string::npos)
        return false;
    at += 6;
    std::string name = text.substr(at, text.find('\n', at) - at);
    while (!name.empty() && (name.back() == '\r' || name.back() == ' '))
        name.pop_back();
    if (name.empty() || name.find('/') != std::string::npos)
        return false;
    for (const char* ext : { ".png", ".svg" })
        if (walk(im, root, name + ext, node) && read_file(im, node, bytes) && !bytes.empty())
            return true;
    return false;
}

// ---- an APK --------------------------------------------------------------------------

// Bytes of Android's tables, read with every place checked: past the end is 0.
// In memory -- or a part of the file itself, read a page at a time as it is
// asked for: an app's table of resources is megabytes, of which the way to one
// icon touches a few chunks' headers and a handful of entries.
struct Bytes
{
    enum : size_t { kPage = 16384 };

    const uint8_t* p = nullptr;   // in memory...
    size_t         n = 0;
    Source*        src  = nullptr;   // ...or `n` bytes of the file from `base`
    uint64_t       base = 0;
    mutable std::unordered_map<size_t, std::vector<uint8_t>> pages;
    mutable const uint8_t* last = nullptr;   // the page read last, and where it starts
    mutable size_t         last_at = 0, last_n = 0;

    Bytes() {}
    explicit Bytes(const std::string& s) : p((const uint8_t*)s.data()), n(s.size()) {}
    Bytes(Source& file, uint64_t from, size_t size) : n(size), src(&file), base(from) {}
    Bytes(const Bytes&)            = delete;
    Bytes& operator=(const Bytes&) = delete;

    bool has(size_t at, size_t len) const { return at <= n && len <= n - at; }

    // `len` bytes at `at`, as they lie in memory -- for a part of the file, in
    // one page (what crosses two is copied by read()). Null: not there.
    const uint8_t* in_page(size_t at, size_t len) const
    {
        if (p)
            return p + at;
        if (at >= last_at && at + len <= last_at + last_n && last)
            return last + (at - last_at);
        const size_t index = at / kPage;
        if ((at + len - 1) / kPage != index)
            return nullptr;
        auto it = pages.find(index);
        if (it == pages.end()) {
            std::vector<uint8_t> page(std::min<size_t>(kPage, n - index * kPage));
            if (!src->at(base + index * kPage, page.data(), page.size()))
                page.clear();
            it = pages.emplace(index, std::move(page)).first;
        }
        last    = it->second.data();
        last_at = index * kPage;
        last_n  = it->second.size();
        return at + len <= last_at + last_n ? last + (at - last_at) : nullptr;
    }
    bool read(size_t at, void* into, size_t len) const
    {
        if (!has(at, len))
            return false;
        uint8_t* out = (uint8_t*)into;
        while (len > 0) {
            const size_t   take = p ? len : std::min<size_t>(len, kPage - at % kPage);
            const uint8_t* from = in_page(at, take);
            if (!from)
                return false;
            memcpy(out, from, take);
            out += take;
            at  += take;
            len -= take;
        }
        return true;
    }
    uint8_t b8(size_t at) const
    {
        uint8_t v = 0;
        return read(at, &v, 1) ? v : 0;
    }
    uint16_t b16(size_t at) const
    {
        uint8_t v[2];
        return read(at, v, 2) ? u16(v) : 0;
    }
    uint32_t b32(size_t at) const
    {
        uint8_t v[4];
        return read(at, v, 4) ? u32(v) : 0;
    }
};

// The chunks from `from` to `to`: fn(type, at, header size, size) -- false ends it.
template <class F>
void each_chunk(const Bytes& b, size_t from, size_t to, F&& fn)
{
    size_t at = from;
    while (at + 8 <= to && b.has(at, 8)) {
        const uint16_t type = b.b16(at), head = b.b16(at + 2);
        const uint32_t size = b.b32(at + 4);
        if (size < 8 || head < 8 || head > size || !b.has(at, size))
            return;   // (has(): by the sizes alone, nothing of the chunk is read)
        if (!fn(type, at, (size_t)head, (size_t)size))
            return;
        at += size;
    }
}

// The string at `index` of the pool whose chunk starts at `pool`.
std::string pool_string(const Bytes& b, size_t pool, uint32_t index)
{
    const uint32_t count = b.b32(pool + 8), flags = b.b32(pool + 16), strings = b.b32(pool + 20);
    if (index >= count)
        return std::string();
    size_t      at = pool + strings + b.b32(pool + b.b16(pool + 2) + (size_t)index * 4);
    std::string out;
    if (flags & 0x100) {   // UTF-8: its length in characters, then in bytes
        for (int k = 0; k < 2; ++k) {
            const uint8_t first = b.b8(at++);
            uint32_t      len   = first;
            if (first & 0x80)
                len = (uint32_t)(first & 0x7F) << 8 | b.b8(at++);
            if (k == 1 && len <= 4096 && b.has(at, len)) {
                out.resize(len);
                if (len && !b.read(at, &out[0], len))
                    out.clear();
            }
        }
    } else {
        uint32_t len = b.b16(at);
        at          += 2;
        if (len & 0x8000) {
            len = (len & 0x7FFF) << 16 | b.b16(at);
            at += 2;
        }
        if (len <= 4096 && b.has(at, (size_t)len * 2))
            for (uint32_t i = 0; i < len; ++i) {
                const uint16_t ch = b.b16(at + (size_t)i * 2);
                out += ch < 0x80 ? (char)ch : '?';   // (a path in an APK is plain letters)
            }
    }
    return out;
}

struct Attr
{
    uint32_t id   = 0;   // android.R.attr's number for its name (0: it has none)
    uint8_t  type = 0;   // 1 a resource's number, 3 a string, 0x1c..0x1f a colour
    uint32_t data = 0;
};

// A binary XML's elements, in order: fn(name, attributes) -- false ends it.
template <class F>
void each_element(const std::string& xml, F&& fn)
{
    const Bytes b(xml);
    if (b.b16(0) != 0x0003)
        return;
    size_t pool = 0, map = 0, map_count = 0;
    each_chunk(b, b.b16(2), std::min<size_t>(b.b32(4), b.n), [&](uint16_t type, size_t at, size_t head, size_t size) {
        if (type == 0x0001 && !pool)
            pool = at;
        else if (type == 0x0180) {
            map       = at + head;
            map_count = (size - head) / 4;
        } else if (type == 0x0102 && pool) {
            const size_t ext   = at + head;
            const size_t first = ext + b.b16(ext + 8), each = b.b16(ext + 10), count = b.b16(ext + 12);
            if (each < 20 || count > 512)
                return true;
            std::vector<Attr> attrs;
            for (size_t i = 0; i < count; ++i) {
                const size_t   a    = first + i * each;
                const uint32_t name = b.b32(a + 4);
                Attr           t;
                t.id   = name < map_count ? b.b32(map + (size_t)name * 4) : 0;
                t.type = b.b8(a + 15);
                t.data = b.b32(a + 16);
                attrs.push_back(t);
            }
            return (bool)fn(pool_string(b, pool, b.b32(ext + 4)), attrs);
        }
        return true;
    });
}

// What a resource is under one configuration.
struct Value
{
    int      density = 0;   // dots per inch; 0 for any
    uint8_t  type    = 0;
    uint32_t data    = 0;
};

struct Apk
{
    Source&        src;
    mz_zip_archive zip;
    bool           opened = false;
    std::string    table;        // resources.arsc, when it had to be unpacked...
    std::unique_ptr<Bytes> tb;   // ...or where it lies in the file as it is (most are stored so)
    size_t         strings = 0;  // its pool of values

    explicit Apk(Source& s) : src(s) { mz_zip_zero_struct(&zip); }
    ~Apk()
    {
        if (opened)
            mz_zip_reader_end(&zip);
    }
    static size_t read(void* self, mz_uint64 at, void* into, size_t n)
    {
        return ((Source*)self)->at(at, into, n) ? n : 0;
    }
    bool open()
    {
        zip.m_pRead      = &read;
        zip.m_pIO_opaque = &src;
        // (Unsorted: a handful of names are looked for, which costs less than sorting them all.)
        opened = mz_zip_reader_init(&zip, (mz_uint64)src.size, MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY) != 0;
        return opened;
    }
    bool file(const std::string& name, size_t most, std::string& out)
    {
        const int index = mz_zip_reader_locate_file(&zip, name.c_str(), nullptr, 0);
        mz_zip_archive_file_stat st;
        if (index < 0 || !mz_zip_reader_file_stat(&zip, (mz_uint)index, &st) || st.m_uncomp_size == 0 || st.m_uncomp_size > most)
            return false;
        out.resize((size_t)st.m_uncomp_size);
        return mz_zip_reader_extract_to_mem(&zip, (mz_uint)index, &out[0], out.size(), 0) != 0;
    }

    // resources.arsc, to be read: in place where the zip stores it as it is
    // (an app built for Android 11 or later must), else unpacked whole.
    bool open_table()
    {
        const int index = mz_zip_reader_locate_file(&zip, "resources.arsc", nullptr, 0);
        mz_zip_archive_file_stat st;
        if (index < 0 || !mz_zip_reader_file_stat(&zip, (mz_uint)index, &st) || st.m_uncomp_size < 12 || st.m_uncomp_size > kMostTable)
            return false;
        uint8_t local[30];
        if (st.m_method == 0 && st.m_comp_size == st.m_uncomp_size && src.at(st.m_local_header_ofs, local, 30) &&
            memcmp(local, "PK\3\4", 4) == 0) {
            const uint64_t from = st.m_local_header_ofs + 30 + u16(local + 26) + u16(local + 28);
            if (from + st.m_uncomp_size <= (uint64_t)src.size) {
                tb.reset(new Bytes(src, from, (size_t)st.m_uncomp_size));
                return true;
            }
        }
        if (!file("resources.arsc", kMostTable, table))
            return false;
        tb.reset(new Bytes(table));
        return true;
    }

    // Every configuration's value of resource `id` (0xPPTTEEEE: package, type, entry).
    void values(uint32_t id, std::vector<Value>& out) const
    {
        const Bytes&   b = *tb;
        const uint32_t entry = id & 0xFFFF;
        each_chunk(b, b.b16(2), std::min<size_t>(b.b32(4), b.n), [&](uint16_t type, size_t pkg, size_t pkg_head, size_t pkg_size) {
            if (type != 0x0200 || b.b32(pkg + 8) != id >> 24)
                return true;
            each_chunk(b, pkg + pkg_head, pkg + pkg_size, [&](uint16_t kind, size_t c, size_t head, size_t size) {
                if (kind != 0x0201 || b.b8(c + 8) != ((id >> 16) & 0xFF))
                    return true;
                const uint8_t  flags = b.b8(c + 9);
                const uint32_t count = b.b32(c + 12);
                const size_t   offs  = c + head;
                uint32_t       off   = 0xFFFFFFFFu;
                if (flags & 1) {   // sparse: (index, offset / 4) pairs
                    // (No more of them than the chunk has room for: the count is the file's own word.)
                    const uint32_t pairs = (uint32_t)std::min<size_t>(count, (size - head) / 4);
                    for (uint32_t i = 0; i < pairs && off == 0xFFFFFFFFu; ++i)
                        if (b.b16(offs + (size_t)i * 4) == entry)
                            off = (uint32_t)b.b16(offs + (size_t)i * 4 + 2) * 4;
                } else if (entry < count && (flags & 2)) {
                    const uint16_t v = b.b16(offs + (size_t)entry * 2);
                    if (v != 0xFFFF)
                        off = (uint32_t)v * 4;
                } else if (entry < count)
                    off = b.b32(offs + (size_t)entry * 4);
                if (off == 0xFFFFFFFFu)
                    return true;
                const size_t e = c + b.b32(c + 16) + off;
                if (e + 8 > c + size)
                    return true;
                const uint16_t ef = b.b16(e + 2);
                Value          v;
                v.density = b.b16(c + 20 + 14);
                if (v.density >= 0xFFFE)   // "any" and "none": below every real one
                    v.density = 0;
                if (ef & 0x0008) {   // compact: the type in the flags, the value where the name would be
                    v.type = (uint8_t)(ef >> 8);
                    v.data = b.b32(e + 4);
                } else if (!(ef & 0x0001)) {
                    const size_t val = e + b.b16(e);
                    v.type           = b.b8(val + 3);
                    v.data           = b.b32(val + 4);
                } else
                    return true;   // (a bag of values: no file)
                out.push_back(v);
                return true;
            });
            return true;
        });
    }

    // The files resource `id` is: (density, name in the zip).
    //
    // `left`: how many resources may still be looked up for this icon. Each
    // look-up reads every chunk's header, and a resource may name another under
    // every configuration: a table written to do so -- a few hundred chunks
    // each naming the next, four deep -- was billions of them, for a row that
    // only came into view. A real icon is a handful.
    void names(uint32_t id, std::vector<std::pair<int, std::string>>& out, int depth = 0, int* left = nullptr) const
    {
        int budget = 64;
        if (!left)
            left = &budget;
        if (--*left < 0)
            return;
        std::vector<Value> all;
        values(id, all);
        const Bytes& b = *tb;
        for (const Value& v : all) {
            if (v.type == 0x01 && depth < 4 && v.data != id && *left > 0)   // another resource's
                names(v.data, out, depth + 1, left);
            if (v.type != 0x03 || out.size() >= 32)
                continue;
            std::string name = pool_string(b, strings, v.data);
            if (!name.empty())
                out.emplace_back(v.density, std::move(name));
        }
    }

    // Resource `id` as a picture's bytes: of its files, the least dense that
    // is still `want` pixels a side (a launcher icon is 48 at 160 dots an
    // inch), else the densest -- unpacked one at a time, the first that is a
    // picture taken. `good_for`: the side it is good for (0: any, the densest).
    // `xml`: the first of them that is an XML instead (an adaptive icon).
    bool bitmap(uint32_t id, int want, std::string& bytes, int* good_for, std::string* xml)
    {
        std::vector<std::pair<int, std::string>> all;
        names(id, all);
        const auto side = [](int density) { return density * 48 / 160; };
        std::stable_sort(all.begin(), all.end(), [&](const std::pair<int, std::string>& a, const std::pair<int, std::string>& b) {
            const bool ea = side(a.first) >= want, eb = side(b.first) >= want;
            if (ea != eb)
                return ea;
            return ea ? a.first < b.first : a.first > b.first;
        });
        int most = 0;
        for (const auto& f : all)
            most = std::max(most, f.first);
        for (const auto& f : all) {
            std::string got;
            if (!file(f.second, kMostIcon, got))
                continue;
            if (is_bitmap(got)) {
                bytes.swap(got);
                if (good_for)
                    *good_for = f.first >= most ? 0 : side(f.first);
                return true;
            }
            if (xml && xml->empty() && got.size() > 8 && u16((const uint8_t*)got.data()) == 0x0003)
                xml->swap(got);
        }
        return false;
    }
};

// An adaptive icon's two layers put together, and the middle two thirds of it
// kept: what a launcher shows of the 108 units it is drawn on is the 72 in the
// middle.
bool adaptive(Apk& apk, const std::string& xml, int want, std::vector<uint8_t>& rgba, int& width, int& height)
{
    Attr fore, back;
    each_element(xml, [&](const std::string& name, const std::vector<Attr>& attrs) {
        for (const Attr& a : attrs)
            if (a.id == 0x01010199) {   // android:drawable
                if (name == "foreground")
                    fore = a;
                else if (name == "background")
                    back = a;
            }
        return true;
    });
    std::vector<uint8_t> f, g;
    int                  fw = 0, fh = 0, gw = 0, gh = 0;
    // (Half as large again as asked: the middle two thirds are what is kept.)
    const int   layer = want + want / 2;
    std::string bytes;
    if (fore.type != 0x01 || !apk.bitmap(fore.data, layer, bytes, nullptr, nullptr) || !decode(bytes, layer, f, fw, fh))
        return false;
    // The background: a picture, a colour written there, or a colour resource.
    bool     coloured = back.type >= 0x1c && back.type <= 0x1f;
    uint32_t colour   = back.data;   // 0xAARRGGBB
    if (back.type == 0x01 && !(apk.bitmap(back.data, layer, bytes, nullptr, nullptr) && decode(bytes, layer, g, gw, gh))) {
        g.clear();
        std::vector<Value> vs;
        apk.values(back.data, vs);
        for (const Value& v : vs)
            if (!coloured && v.type >= 0x1c && v.type <= 0x1f) {
                coloured = true;
                colour   = v.data;
            }
    }
    const int x0 = fw / 6, y0 = fh / 6, w = fw - 2 * x0, h = fh - 2 * y0;
    if (w <= 0 || h <= 0)
        return false;
    rgba.assign((size_t)w * h * 4, 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const int      sx = x + x0, sy = y + y0;
            const uint8_t* s  = &f[((size_t)sy * fw + sx) * 4];
            uint8_t        under[4] = { 0, 0, 0, 0 };
            if (!g.empty()) {
                const uint8_t* q = &g[((size_t)(sy * gh / fh) * gw + (size_t)(sx * gw / fw)) * 4];
                memcpy(under, q, 4);
            } else if (coloured) {
                under[0] = (uint8_t)(colour >> 16);
                under[1] = (uint8_t)(colour >> 8);
                under[2] = (uint8_t)colour;
                under[3] = (uint8_t)(colour >> 24);
            }
            // (Straight alpha, the top over what is under it.)
            const unsigned a  = s[3], ua = under[3];
            const unsigned oa = a + ua * (255 - a) / 255;
            uint8_t*       o  = &rgba[((size_t)y * w + x) * 4];
            for (int k = 0; k < 3; ++k)
                o[k] = oa ? (uint8_t)((s[k] * a + under[k] * ua * (255 - a) / 255) / oa) : 0;
            o[3] = (uint8_t)oa;
        }
    width  = w;
    height = h;
    return true;
}

// 1: the icon's bytes (`good_for` as Apk::bitmap says); 2: its pixels, put
// together from an adaptive icon's layers; 0: none.
int apk_icon(Source& src, int want, std::string& bytes, int& good_for, std::vector<uint8_t>& rgba, int& width, int& height)
{
    Apk         apk(src);
    std::string manifest;
    if (!apk.open() || !apk.file("AndroidManifest.xml", 16u << 20, manifest) || !apk.open_table())
        return 0;
    {
        const Bytes& b = *apk.tb;
        if (b.b16(0) != 0x0002)
            return 0;
        each_chunk(b, b.b16(2), std::min<size_t>(b.b32(4), b.n), [&](uint16_t type, size_t at, size_t, size_t) {
            if (type == 0x0001)
                apk.strings = at;
            return type != 0x0001;
        });
        if (!apk.strings)
            return 0;
    }
    // android:icon, else android:roundIcon: the application's (the first
    // element that has one; an activity's own comes after it). Not another
    // element's: a permission or an instrumentation written before the
    // application may have a picture too, and that was taken for the app's.
    uint32_t icon = 0, round = 0;
    each_element(manifest, [&](const std::string& name, const std::vector<Attr>& attrs) {
        if (name != "application" && name != "activity" && name != "activity-alias")
            return true;
        for (const Attr& a : attrs) {
            if (a.id == 0x01010002 && a.type == 0x01 && !icon)
                icon = a.data;
            if (a.id == 0x0101052c && a.type == 0x01 && !round)
                round = a.data;
        }
        return !icon && !round;
    });
    std::string xml;
    for (const uint32_t id : { icon, round })
        if (id && apk.bitmap(id, want, bytes, &good_for, &xml))
            return 1;
    return !xml.empty() && adaptive(apk, xml, want, rgba, width, height) ? 2 : 0;
}

// ---- a launcher beside a program -----------------------------------------------------

std::string lower(const std::string& s)
{
    std::string out = s;
    for (char& c : out)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return out;
}

size_t last_sep(const PathStr& path)
{
#ifdef _WIN32
    return path.find_last_of(FX_T("\\/"));
#else
    return path.find_last_of(FX_T('/'));
#endif
}

// "name.ext"'s extension, lower case, with its dot ("" for none; a name that
// only starts with a dot has none).
std::string ext_of(const PathStr& path)
{
    const size_t  sep  = last_sep(path);
    const PathStr leaf = sep == PathStr::npos ? path : path.substr(sep + 1);
    const size_t  dot  = leaf.find_last_of(FX_T('.'));
    return dot == PathStr::npos || dot == 0 ? std::string() : lower(narrow(leaf.substr(dot)));
}

struct Launcher
{
    std::string stem;   // "app" of app.desktop
    std::string runs;   // the name of what its Exec starts
    std::string icon;
};
// A folder's launchers, and how many of its files have no extension: read once
// for a folder as it is (its date), a few folders kept.
struct Beside
{
    PathStr               dir;
    int64_t               stamp = 0;   // the folder's date when it was read
    std::vector<Launcher> launchers;
    int                   bare = 0;
    uint64_t              used = 0;
};
std::mutex          g_beside_m;
std::vector<Beside> g_beside;
uint64_t            g_beside_tick = 0;

std::string trimmed(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t'))
        ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
        --b;
    return s.substr(a, b - a);
}

// One launcher read: what its [Desktop Entry] says of Icon and Exec.
void read_launcher(const PathStr& file, Launcher& l)
{
    std::string text;
    if (!os::read_file(file, text, 1 << 20))
        return;
    bool   entry = false;
    size_t at    = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        const std::string line = trimmed(text.substr(at, end - at));
        at                     = end + 1;
        if (line.empty() || line[0] == '#')
            continue;
        if (line[0] == '[') {
            entry = line == "[Desktop Entry]";
            continue;
        }
        const size_t eq = line.find('=');
        if (!entry || eq == std::string::npos)
            continue;
        const std::string key = trimmed(line.substr(0, eq)), value = trimmed(line.substr(eq + 1));
        if (key == "Icon" && l.icon.empty())
            l.icon = value;
        if (key == "Exec" && l.runs.empty() && !value.empty()) {
            // Its first word, without quotes or the folders before the name.
            std::string first = value[0] == '"' ? value.substr(1, value.find('"', 1) - 1) : value.substr(0, value.find(' '));
            l.runs            = first.substr(first.find_last_of('/') + 1);
        }
    }
}

// The Icon of the launcher that is `path`'s: in its folder (whose date is
// `stamp`), with an Exec that starts it or called as it is. `crowded`: the
// folder has more files with no extension than set_most_bare() allows -- then
// nothing more is looked at.
std::string launcher_of(const PathStr& path, int64_t stamp, bool& crowded)
{
    const size_t                sep    = last_sep(path);
    const PathStr               folder = path.substr(0, sep);
    std::lock_guard<std::mutex> lock(g_beside_m);
    Beside*                     at = nullptr;
    for (Beside& b : g_beside)
        if (b.dir == folder)
            at = &b;
    if (!at) {
        if (g_beside.size() < 8)
            g_beside.emplace_back();
        at = &g_beside[0];
        for (Beside& b : g_beside)   // (the one just made, else the one asked of longest ago)
            if (b.used < at->used)
                at = &b;
        at->dir   = folder;
        at->stamp = stamp - 1;
    }
    at->used = ++g_beside_tick;
    if (at->stamp != stamp) {
        at->stamp = stamp;
        at->bare  = 0;
        at->launchers.clear();
        std::vector<PathStr> names;
        const int            most = g_most_bare;
        os::list_dir(folder + FX_SEP FX_T("*"), 0, [&](const os::DirItem& item) {
            if (item.attrs & os::kAttrDir)
                return true;
            // (By the name as it is: nothing is copied for a file that is neither.)
            const Char* name = item.name;
            if (name[0] == FX_T('.'))
                return true;   // (a hidden file is none of them: ".profile" is no bare name)
            size_t      len = 0, dot = 0;
            for (; name[len]; ++len)
                if (name[len] == FX_T('.'))
                    dot = len;
            if (dot == 0)
                return ++at->bare <= most;   // (one too many: the rest need not be read)
            if (len - dot == 8 && names.size() < 64 && ext_of(name) == ".desktop")
                names.emplace_back(name, len);
            return true;
        });
        if (at->bare <= most)
            for (const PathStr& name : names) {
                Launcher l;
                l.stem = narrow(name.substr(0, name.size() - 8));
                read_launcher(folder + FX_SEP + name, l);
                if (!l.icon.empty())
                    at->launchers.push_back(l);
            }
    }
    crowded = at->bare > g_most_bare;
    if (crowded)
        return std::string();
    const std::string leaf = narrow(path.substr(sep + 1));
    for (const Launcher& l : at->launchers)
        if (l.runs == leaf || l.stem == leaf)
            return l.icon;
    return std::string();
}

// The picture a launcher's Icon is, when it is a file: named by its path, or
// lying in the program's folder. Its bytes.
bool launcher_picture(const PathStr& path, const std::string& icon, std::string& bytes)
{
    // Only a file in the program's own folder (or under it). The launcher is
    // any file that happens to lie there -- out of an archive, off a stick --
    // and what it names was opened wherever it was: "//server/share/x.png" is
    // a share on Windows, and showing the folder then signed the user on to a
    // server of the launcher's choosing. A whole path is taken where it leads
    // into the folder; one that steps out of it ("..") is not.
    const PathStr folder = path.substr(0, last_sep(path));
    PathStr       name   = widen(icon);
    const auto    sep    = [](Char c) {
#ifdef _WIN32
        return c == FX_T('/') || c == FX_T('\\');
#else
        return c == FX_T('/');
#endif
    };
    if (sep(name[0]) || name.find(FX_T(':')) != PathStr::npos) {
        if (name.size() <= folder.size() + 1 || name.compare(0, folder.size(), folder) != 0 || !sep(name[folder.size()])) {
            bytes.clear();
            return false;
        }
        name.erase(0, folder.size() + 1);
    }
    for (size_t at = 0; at <= name.size();) {
        size_t end = at;
        while (end < name.size() && !sep(name[end]))
            ++end;
        if (end == at || (end - at == 2 && name[at] == FX_T('.') && name[at + 1] == FX_T('.'))) {
            bytes.clear();
            return false;   // "", "a//b", "../x"
        }
        at = end + 1;
    }
    for (const PathStr& file : { folder + FX_SEP + name, folder + FX_SEP + name + FX_T(".png"), folder + FX_SEP + name + FX_T(".svg") })
        if (os::read_file(file, bytes, (int64_t)kMostIcon) && (is_bitmap(bytes) || is_svg(bytes)))
            return true;
    bytes.clear();
    return false;
}

// ---- what was found, kept ------------------------------------------------------------
// A file's picture as its bytes (or that it has none), for the file as it was
// -- its date and size, and for a bare name its folder's date, since a launcher
// put beside it changes the answer. A view changed, or a second size asked of
// the same file, opens nothing.
struct Kept
{
    std::vector<uint8_t> drawn;   // an adaptive icon put together: its pixels (then no bytes)
    int                  drawn_w = 0, drawn_h = 0;
    PathStr     path;
    int64_t     mtime = 0, size = 0, dir = 0;
    int         good_for = 0;   // the side the bytes are good for; 0: any
    std::string bytes;          // empty: it has no picture
    std::string theme;          // a launcher's Icon that is no file: a name for the icon theme
    uint64_t    used = 0;
};
const size_t      kMostKept      = 256;
const size_t      kMostKeptBytes = 8u << 20;
std::mutex        g_kept_m;
std::vector<Kept> g_kept;
uint64_t          g_kept_tick  = 0;
size_t            g_kept_bytes = 0;

size_t weight(const Kept& k) { return k.bytes.size() + k.drawn.size(); }

bool kept(const Kept& key, int want, Kept& out)
{
    std::lock_guard<std::mutex> lock(g_kept_m);
    for (Kept& k : g_kept)
        if (k.path == key.path) {
            if (k.mtime != key.mtime || k.size != key.size || k.dir != key.dir || (k.good_for && k.good_for < want))
                return false;
            k.used = ++g_kept_tick;
            out    = k;
            return true;
        }
    return false;
}

void keep(Kept&& k)
{
    if (weight(k) > kMostKeptBytes / 4)
        return;
    std::lock_guard<std::mutex> lock(g_kept_m);
    for (size_t i = 0; i < g_kept.size(); ++i)
        if (g_kept[i].path == k.path) {
            g_kept_bytes -= weight(g_kept[i]);
            g_kept.erase(g_kept.begin() + (long)i);
            break;
        }
    // Too many, or too much: the half not asked for longest goes.
    if (g_kept.size() >= kMostKept || g_kept_bytes + weight(k) > kMostKeptBytes) {
        std::sort(g_kept.begin(), g_kept.end(), [](const Kept& a, const Kept& b) { return a.used > b.used; });
        g_kept.resize(g_kept.size() / 2);
        g_kept_bytes = 0;
        for (const Kept& e : g_kept)
            g_kept_bytes += weight(e);
    }
    k.used        = ++g_kept_tick;
    g_kept_bytes += weight(k);
    g_kept.push_back(std::move(k));
}

void forget_kept()
{
    std::lock_guard<std::mutex> lock(g_kept_m);
    g_kept.clear();
    g_kept_bytes = 0;
}

// `ext` (a file's, or one written out) against ".apk": no letter's case told apart.
bool same_ext(const Char* ext, const char* as, int len)
{
    for (int i = 0; i < len; ++i) {
        Char c = ext[i];
        if (c >= FX_T('A') && c <= FX_T('Z'))
            c = (Char)(c - FX_T('A') + FX_T('a'));
        if (c != (Char)as[i])
            return false;
    }
    return true;
}

// What the file is, by its first bytes: 'A' an AppImage, 'E' another Linux
// program, 'Z' a zip, 0 none of them.
char kind_of(Source& src, uint8_t* head)
{
    if (src.size < 64 || !src.at(0, head, 64))
        return 0;
    if (memcmp(head, "PK\3\4", 4) == 0)
        return 'Z';
    if (memcmp(head, "\177ELF", 4) != 0 || head[5] != 1)
        return 0;
    return memcmp(head + 8, "AI\2", 3) == 0 ? 'A' : 'E';
}

// What a file may be by its name alone, the settings counted in: 0 none of
// them, 'B' a bare name, 'A' an .AppImage, 'Z' an .apk. `sep`: its last separator.
char name_kind(const PathStr& path, size_t& sep)
{
    sep               = last_sep(path);
    const size_t leaf = sep == PathStr::npos ? 0 : sep + 1;
    if (leaf >= path.size() || path[leaf] == FX_T('.'))
        return 0;   // (a hidden file is none of them)
    size_t dot = PathStr::npos;
    for (size_t i = path.size(); i-- > leaf + 1;)
        if (path[i] == FX_T('.')) {
            dot = i;
            break;
        }
    if (dot == PathStr::npos)
        return g_linux ? 'B' : 0;
    const size_t len = path.size() - dot;
    if (len == 4 && same_ext(path.c_str() + dot, ".apk", 4))
        return g_android ? 'Z' : 0;
    return len == 9 && g_linux && same_ext(path.c_str() + dot, ".appimage", 9) ? 'A' : 0;
}

} // namespace

// (Asked for every row, on the frame thread: nothing is made to answer it.)
bool by_ext(const Char* ext, int len)
{
    if (len <= 0)
        return g_linux;
    if (len == 4)
        return g_android && same_ext(ext, ".apk", 4);
    return len == 9 && g_linux && same_ext(ext, ".appimage", 9);
}

void set_shown(bool android, bool linux_programs)
{
    if (g_android.exchange(android) != android || g_linux.exchange(linux_programs) != linux_programs)
        forget_kept();
    g_linux = linux_programs;
}

void set_most_bare(int files)
{
    files = files < 0 ? 0 : files;
    if (g_most_bare.exchange(files) == files)
        return;
    forget_kept();
    std::lock_guard<std::mutex> lock(g_beside_m);
    g_beside.clear();   // (counted up to the old number)
}

int most_bare() { return g_most_bare; }

void set_svg_reader(SvgReader fn) { g_svg = fn; }

bool named(const PathStr& path)
{
    size_t sep = 0;
    return name_kind(path, sep) != 0;
}

bool pixels(const PathStr& path, int want, std::vector<uint8_t>& rgba, int& width, int& height, std::string* theme_icon,
            bool* a_file)
{
    // By the name alone first: any other kind of file costs nothing more.
    size_t     sep  = 0;
    const char name = name_kind(path, sep);
    if (!name)
        return false;
    const bool bare = name == 'B', apk = name == 'Z';
    if (want <= 0)
        want = 48;
    Kept     k;
    os::Info info;
    if (!os::stat(path, info) || (info.attrs & os::kAttrDir))
        return false;
    if (a_file)
        *a_file = true;
    // A cloud file that is not on this computer: reading its picture out of
    // it brought the whole file down (an .apk's list of files is at its end),
    // for every such row that came into view. Its kind's picture, as before
    // these were looked into. And on a share no file with a bare name is
    // opened to see whether it is a program: a round trip for each README.
    if ((info.attrs & os::kAttrNotHere) || (bare && os::on_share(path)))
        return false;
    k.path  = path;
    k.mtime = info.mtime;
    k.size  = info.size;
    if (bare) {
        os::Info dir;
        if (sep == PathStr::npos || !os::stat(sep == 0 ? PathStr(FX_SEP) : path.substr(0, sep), dir))
            return false;
        k.dir = dir.mtime ? dir.mtime : 1;
    }
    Kept had;
    if (kept(k, want, had)) {
        if (theme_icon)
            *theme_icon = had.theme;
        if (!had.drawn.empty()) {
            rgba   = had.drawn;
            width  = had.drawn_w;
            height = had.drawn_h;
            return true;
        }
        return !had.bytes.empty() && decode(had.bytes, want, rgba, width, height);
    }
    // A name with no extension, in a folder with many of them (a system's
    // folder of programs, a tree of sources): not even opened.
    std::string launcher;
    if (bare) {
        bool crowded = false;
        launcher     = launcher_of(path, k.dir, crowded);
        if (crowded) {
            keep(std::move(k));
            return false;
        }
    }
    bool drawn = false;   // put together here: pixels, with no bytes to keep
    {
        Source  src;
        uint8_t head[64];
        if (!src.open(path))
            return false;
        const char kind = kind_of(src, head);
        if (kind == 'Z' && apk) {
            const int got = apk_icon(src, want, k.bytes, k.good_for, rgba, width, height);
            drawn         = got == 2;
            if (got != 1)
                k.bytes.clear();
        } else if (kind == 'A' && !apk) {
            if (!appimage_icon(src, head, k.bytes))
                k.bytes.clear();
        } else if (kind == 'E' && bare && !launcher.empty() && !launcher_picture(path, launcher, k.bytes) &&
                   launcher.find_first_of("/\\:") == std::string::npos)
            k.theme = launcher;   // (a name for the icon theme: never a path, which was refused above)
    }
    if (drawn) {
        // (Kept as it was put together: the file was opened, its table gone
        // through and two layers unpacked again each time it was asked for.)
        k.drawn    = rgba;
        k.drawn_w  = width;
        k.drawn_h  = height;
        k.good_for = want;
        keep(std::move(k));
        return true;
    }
    if (theme_icon)
        *theme_icon = k.theme;
    const bool ok = !k.bytes.empty() && decode(k.bytes, want, rgba, width, height);
    if (!ok)
        k.bytes.clear();
    keep(std::move(k));
    return ok;
}

} // namespace appicons
} // namespace fx
