"""Review round 3 (2027-01-01), part b: the marks' cache told a listing by its
address alone; a zip's folder never made through a link that is in the way."""
from subst import sub

sub('src/listing.h', [
    ('''struct Listing
{
    fx::PathStr          dir;       // the folder, without a trailing separator (but "C:\\")
''', '''// A number no other Listing made in this run has (Listing::serial).
inline uint64_t next_listing_serial()
{
    static std::atomic<uint64_t> next{ 1 };
    return next.fetch_add(1, std::memory_order_relaxed);
}

struct Listing
{
    // Which listing this is: its address says so only while it lives -- the
    // next one made may be given the same memory (src/marks.cpp's cache took
    // a new search's listing for the one before it). A copy has its source's.
    uint64_t             serial = next_listing_serial();
    fx::PathStr          dir;       // the folder, without a trailing separator (but "C:\\")
'''),
])

sub('src/marks.cpp', [
    ('''    uint64_t            gen = 0;
    const Listing*      l   = nullptr;
''', '''    uint64_t            gen = 0;
    const Listing*      l   = nullptr;
    uint64_t            serial = 0;      // l's own: another listing at the same address is another
'''),
    ('''    const bool     same = c.gen == g && c.l == &l && c.dir == l.dir;
    if (same && c.unders == l.under.size())
        return c;''', '''    // (Fewer folders under it than were looked up: not the list that was.)
    const bool     same = c.gen == g && c.l == &l && c.serial == l.serial && c.dir == l.dir && c.unders <= l.under.size();
    if (same && c.unders == l.under.size())
        return c;'''),
    ('''        c.l      = &l;
        c.dir    = l.dir;''', '''        c.l      = &l;
        c.serial = l.serial;
        c.dir    = l.dir;'''),
])

sub('src/zip.cpp', [
    ('''                const uint32_t at = os::attrs(long_path(p));
                return at != os::kAttrNone && !(at & os::kAttrDir);   // a file there before''',
     '''                const uint32_t at = os::attrs(long_path(p));
                if (at == os::kAttrNone)
                    return false;
                // A link there before (one tree: a link is only ever a link):
                // never made into -- its folder may be anywhere, and what the
                // archive holds would be written there. (Where the mark also
                // says a cloud folder, kDrivePaths, it is a folder as any.)
                if (!fx::kDrivePaths && (at & os::kAttrLink))
                    return true;
                return !(at & os::kAttrDir);   // a file there before'''),
])
