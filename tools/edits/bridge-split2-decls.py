"""The second split of src/bridge.cpp, its other half (tools/edits/bridge-split2.py): what the
two new parts ask of src/bridge.cpp, declared in src/bridge_impl.h. A default argument is said
once, where it is declared: taken off the three definitions that had one."""
from subst import sub

sub('src/bridge_impl.h', [
    ("""// ---- src/bridge_marks.cpp -----------------------------------------------------------------
""",
     """// ---- for src/bridge_columns.cpp and src/bridge_items.cpp (all in src/bridge.cpp) --------------

extern bool                            g_show_ext;     // "list.showExtensions"
extern std::unordered_set<fx::PathStr> g_cut;          // the paths cut, drawn faint
extern uint32_t                        g_cut_serial;   // the clipboard's number when they were cut

void                             keep_cols(Pane& p);
int                              default_width(int field);
std::vector<std::pair<int, int>> default_cols(const Pane* fit = nullptr);
void                             say_cols(Pane& p);
void                             say_sort(Pane& p);
void                             rows_again(Pane& p);
void                             hash_soon(Pane& p, bool full = true);
void                             resort(Pane& p);
int                              hash_algo(const Pane& p);
ops::Done                        after(int pane, fx::PathStr name, bool then_rename, fx::PathStr full = fx::PathStr());
void                             rename_to(int pane, const fx::PathStr& path, const fx::PathStr& name);
std::function<void(bool)>        purged(int pane);
void                             remove_these(int pane, const std::vector<fx::PathStr>& paths, bool permanent);
void                             clip_these(const std::vector<fx::PathStr>& paths, bool cut);
void                             cut_changed();
bool                             is_root(const fx::PathStr& p);
void                             transfer_into(int pane, const std::vector<fx::PathStr>& paths, const fx::PathStr& dest, bool move,
                                               std::function<void(bool)> then, bool restoring = false);

// ---- src/bridge_marks.cpp -----------------------------------------------------------------
"""),
])

sub('src/bridge.cpp', [
    ("""void hash_soon(Pane& p, bool full = true);
void resort(Pane& p);
""", ""),
    ("""std::vector<std::pair<int, int>> default_cols(const Pane* fit = nullptr)
""",
     """std::vector<std::pair<int, int>> default_cols(const Pane* fit)
"""),
    ("""ops::Done after(int pane, fx::PathStr name, bool then_rename, fx::PathStr full = fx::PathStr())
""",
     """ops::Done after(int pane, fx::PathStr name, bool then_rename, fx::PathStr full)
"""),
    ("""                   std::function<void(bool)> then, bool restoring = false)
{""",
     """                   std::function<void(bool)> then, bool restoring)
{"""),
])
