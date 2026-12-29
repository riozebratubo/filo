// The search's matching and scoring (src/listing.cpp match, match_score) held
// to what it was: every result over a made corpus of names and needles --
// held as written, letters in order, patterns, the letters matched -- folded
// into one number, compared with the number the code gave before its engine
// became DIL's shared one (dil/search). A change of any score, kind, place or
// matched letter moves it.
//
// When a change of behaviour is meant: run the test, read the number it
// prints, and put it here with a word on what changed.

#include "dil/test/dil_test.h"

#include "src/listing.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

const bool g_tables = (fx::listing_init(), true);

struct Rng
{
    uint64_t s = 0x9E3779B97F4A7C15ull;
    uint32_t next()
    {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return (uint32_t)(s >> 16);
    }
    int upto(int n) { return (int)(next() % (uint32_t)n); }   // 0 .. n-1
};

struct Hash
{
    uint64_t h = 1469598103934665603ull;
    void     add(int v)
    {
        for (int k = 0; k < 4; ++k) {
            h ^= (uint8_t)(v >> (k * 8));
            h *= 1099511628211ull;
        }
    }
};

const wchar_t* const kWords[] = { L"report", L"Report", L"REPORT", L"img", L"IMG", L"photo", L"Photo", L"my", L"notes", L"Notes",
                                  L"visual", L"Visual", L"Studio", L"code", L"Code", L"a", L"b", L"x", L"2024", L"01", L"7",
                                  L"A\u00E7\u00E3o", L"caf\u00E9", L"Configura\u00E7\u00F5es", L"\u00DCber", L"na\u00EFve",
                                  L"backup", L"Final", L"final", L"v2", L"copy", L"Copy", L"of", L"the", L"draft" };
const wchar_t* const kSeps[]  = { L" ", L"_", L"-", L".", L"", L"", L" - ", L"(", L")" };
const wchar_t* const kExts[]  = { L".txt", L".mp3", L".JPG", L".tar.gz", L"", L"", L".docx" };

std::wstring a_name(Rng& r, int words)
{
    std::wstring s;
    for (int i = 0; i < words; ++i) {
        if (i)
            s += kSeps[r.upto((int)(sizeof kSeps / sizeof kSeps[0]))];
        s += kWords[r.upto((int)(sizeof kWords / sizeof kWords[0]))];
    }
    return s + kExts[r.upto((int)(sizeof kExts / sizeof kExts[0]))];
}

// A needle for `name`: a piece of it, some of its letters in order, a
// pattern, or letters of no relation to it.
std::wstring a_needle(Rng& r, const std::wstring& name)
{
    const int    how = r.upto(10);
    const int    n   = (int)name.size();
    std::wstring s;
    if (how < 3 && n > 0) {
        const int from = r.upto(n), len = 1 + r.upto(6);
        s = name.substr((size_t)from, (size_t)len);
    } else if (how < 6 && n > 0) {
        for (int i = r.upto(3); i < n && s.size() < 7; i += 1 + r.upto(4))
            s += name[(size_t)i];
    } else if (how == 6) {
        s = std::wstring(L"*") + kExts[r.upto(4)];
    } else if (how == 7 && n > 2) {
        s = name.substr(0, 2) + L"?*";
    } else if (how == 8 && n > 0) {
        s = name;   // the whole name
        if (r.upto(2))
            s = s.substr(0, s.find_last_of(L'.'));
    } else {
        for (int i = 1 + r.upto(4); i > 0; --i)
            s += (wchar_t)(L'a' + r.upto(26));
    }
    fx::fold_search(s);
    return s;
}

void fold_in(Hash& h, const std::wstring& name, const std::wstring& needle)
{
    const int len = (int)name.size(), n = (int)needle.size();
    for (int partial = 0; partial < 2; ++partial) {
        std::vector<int> hits;
        h.add(fx::match_score(name.c_str(), len, needle.c_str(), n, partial != 0));
        h.add(fx::match_score(name.c_str(), len, needle.c_str(), n, partial != 0, &hits));
        for (int x : hits)
            h.add(x);
        int at = -7;
        hits.clear();
        h.add(fx::match(name.c_str(), len, needle.c_str(), n, partial != 0, &at, &hits));
        h.add(at);
        for (int x : hits)
            h.add(x);
        h.add(fx::match(name.c_str(), len, needle.c_str(), n, partial != 0));
    }
}

} // namespace

DIL_TEST(SearchGolden, every_result_over_the_corpus_is_what_it_was)
{
    Rng  r;
    Hash h;
    int  pairs = 0;
    for (int i = 0; i < 40000; ++i) {
        const std::wstring name = a_name(r, 1 + r.upto(5));
        for (int k = 0; k < 4; ++k, ++pairs)
            fold_in(h, name, a_needle(r, name));
    }
    // Long names: past where the letters-in-order pass takes the first way found.
    for (int i = 0; i < 60; ++i) {
        const std::wstring name = a_name(r, 90 + r.upto(60));
        for (int k = 0; k < 6; ++k, ++pairs)
            fold_in(h, name, a_needle(r, name));
    }
    // The empty needle, and the empty name.
    fold_in(h, L"notes.txt", L"");
    fold_in(h, L"", L"A");
    const unsigned long long got = h.h;
    std::printf("search corpus: %d pairs, 0x%016llxull\n", pairs + 2, got);
    // 2026-12-29: src/listing.cpp's own engine, before dil/search.
    COMPARE(got, 0xe81acbb409cd21b3ull);
}
