"""Review round 3 (2027-01-01), part h: what src/bridge.cpp's parts ask of it,
declared in src/bridge_impl.h (after review3-g.py split); the three small
types they share moved there with it."""
import io
import os

from subst import ROOT, sub

P = os.path.join(ROOT, 'src/bridge.cpp')
s = io.open(P, encoding='utf-8', newline='').read()


def take(text, what):
    what = what.replace('\n', '\r\n')
    assert text.count(what) == 1, what
    return text.replace(what, '')


s = take(s, '''struct Changes
{
    std::vector<uint32_t> removed;   // gone
    std::vector<uint32_t> added;     // new
    std::vector<uint32_t> moved;     // changed in what the folder is sorted by
    std::vector<uint32_t> changed;   // changed in what it is not
};
''')
s = take(s, 'using Runs = std::vector<std::pair<int, int>>;   // rows [first, last], in order\n')
s = take(s, 'const uint32_t kNone = 0xFFFFFFFFu;\n')
io.open(P, 'w', encoding='utf-8', newline='').write(s)

sub('src/bridge_impl.h', [('// @@PROTOS@@\n', '''// What a batch of changes did to the entries (commit()).
struct Changes
{
    std::vector<uint32_t> removed;   // gone
    std::vector<uint32_t> added;     // new
    std::vector<uint32_t> moved;     // changed in what the folder is sorted by
    std::vector<uint32_t> changed;   // changed in what it is not
};
using Runs = std::vector<std::pair<int, int>>;   // rows [first, last], in order
const uint32_t kNone = 0xFFFFFFFFu;               // lookup(): no such entry

// A window's record by its number (null: none), the list it shows, an entry's path.
Pane*                    find(int pane);
bool                     deep_view(const Pane& p);
const Listing&           shown(const Pane& p);
fx::PathStr              entry_path(const Pane& p, const Listing& l, uint32_t index);
fx::PathStr              folder_of(const Pane& p, const Listing& l, uint32_t index);
std::vector<fx::PathStr> paths_of(const Pane& p, const std::vector<int>& rows);

// Paths.
fx::PathStr leaf_name(const fx::PathStr& path);
fx::PathStr parent_of(const fx::PathStr& p);
fx::PathStr join(const fx::PathStr& dir, const fx::Char* name, int len);
fx::PathStr clean_path(const fx::PathStr& in, const fx::PathStr& base, bool typed);
fx::PathStr real_case(const fx::PathStr& p);
bool        is_server(const fx::PathStr& p);
bool        can_make_in(const fx::PathStr& path);

// The list: sorted again, its entries looked up and changed, its rows and selection.
void     resort(Pane& p);
void     ensure_index(Pane& p);
uint32_t lookup(const Pane& p, const fx::Char* name, int len);
Listing& writable(Pane& p);
void     commit(Pane& p, Changes& ch, bool on_disk);
void     table_selection(Pane& p, Runs& runs, int& current);
void     arm_selection(Pane& p, const Runs& runs, int current);
void     repaint(Pane& p, int first, int last);
void     say_picked(Pane& p);
void     navigate(Pane& p, const fx::PathStr& path, bool remember);
void     reread_unwatched();
void     quit();

// ---- src/bridge_open.cpp ------------------------------------------------------------------

// Before a folder asked for, how its window opens ('?' is in no path).
extern const fx::Char kMinimizedMark[];
extern const fx::Char kFrontMark[];
extern fx::PathStr               g_start_dir;      // where Filo was started: a relative path's base
extern std::vector<std::string>  g_windows_held;   // asked about, not opened yet

bool                     take_mark(fx::PathStr& asked, const fx::Char* mark);
std::vector<fx::PathStr> take_names(fx::PathStr& asked);
void                     want_names(Pane& p, const std::vector<fx::PathStr>& names);
bool                     too_many_windows(size_t n);
void                     ask_windows(const std::vector<std::string>& requests);
void                     say_missing(const std::vector<std::string>& missing);
void                     open_asked(const std::string& asked);
std::vector<fx::PathStr> argument_requests(std::vector<std::string>* missing = nullptr);
std::string              requests_text();

// ---- src/bridge_marks.cpp -----------------------------------------------------------------

void marks_loaded();
void marks_refresh(Pane& p);
''')])

sub('src/bridge_open.cpp', [
    ('''const fx::Char kMinimizedMark[] = FX_T("?minimized:");
const fx::Char kFrontMark[]     = FX_T("?in-front:");''',
     '''extern const fx::Char kMinimizedMark[] = FX_T("?minimized:");
extern const fx::Char kFrontMark[]     = FX_T("?in-front:");'''),
    ('''std::vector<fx::PathStr> argument_requests(std::vector<std::string>* missing = nullptr)
{''', '''std::vector<fx::PathStr> argument_requests(std::vector<std::string>* missing)
{'''),
])
