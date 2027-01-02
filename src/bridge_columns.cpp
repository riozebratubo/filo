// See src/bridge.h. A folder's columns and what it is sorted by, as the windows ask for them.
// (Cut out of src/bridge.cpp as it was; what it shares with that file is
// src/bridge_impl.h.)

#include "src/bridge_impl.h"

namespace fx {
namespace bridge {

// ---- the folder's columns ---------------------------------------------------------------

void set_column_width(int pane, int column, int width)
{
    Pane* p = find(pane);
    if (!p || column < 1 || column > (int)p->cols.size())
        return;
    width = width < 48 ? 48 : width > 900 ? 900 : width;
    if (p->cols[(size_t)column - 1].second == width)
        return;
    p->cols[(size_t)column - 1].second = width;
    keep_cols(*p);
}

void toggle_field(int pane, int field)
{
    Pane* p = find(pane);
    if (!p || field < 1 || (field > 6 && field != (int)SortKey::Mark))
        return;
    bool was = false;
    for (size_t i = 0; i < p->cols.size(); ++i)
        if (p->cols[i].first == field) {
            p->cols.erase(p->cols.begin() + (ptrdiff_t)i);
            was = true;
            break;
        }
    if (!was)
        p->cols.push_back({ field, default_width(field) });
    keep_cols(*p);
    rows_again(*p);
}

// The Hash column on (in the settings' algorithm, last) or off.
void toggle_hash(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    bool was = false;
    for (size_t i = 0; i < p->cols.size(); ++i)
        if (is_hash_field(p->cols[i].first)) {
            p->cols.erase(p->cols.begin() + (ptrdiff_t)i);
            was = true;
            break;
        }
    if (!was) {
        const int algo  = cfg::i("hashes.algorithm");
        const int field = hashes::field_of(algo >= 0 && algo < hashes::kAlgos ? algo : 0);
        p->cols.push_back({ field, default_width(field) });
    }
    keep_cols(*p);
    rows_again(*p);
    if (was && is_hash_field((int)p->sort.key))
        sort_by_field(pane, 0);   // (sorted by what is no longer there: by name)
    hash_soon(*p);
}

// The Hash column in another algorithm (field 7..10): put where it is, or last.
void set_hash_field(int pane, int field)
{
    Pane* p = find(pane);
    if (!p || !is_hash_field(field))
        return;
    bool placed = false;
    for (auto& c : p->cols)
        if (is_hash_field(c.first)) {
            if (c.first == field)
                return;
            c      = { field, default_width(field) };
            placed = true;
        }
    if (!placed)
        p->cols.push_back({ field, default_width(field) });
    keep_cols(*p);
    rows_again(*p);
    if (is_hash_field((int)p->sort.key) && (int)p->sort.key != field) {
        p->sort.key = (SortKey)field;
        say_sort(*p);
        session::set_sort(p->path, field, p->sort.descending);
    }
    hash_soon(*p);
}

void move_column(int pane, int column, int by)
{
    Pane* p = find(pane);
    const int to = column + by;
    if (!p || column < 1 || column > (int)p->cols.size() || to < 1 || to > (int)p->cols.size())
        return;
    std::swap(p->cols[(size_t)column - 1], p->cols[(size_t)to - 1]);
    keep_cols(*p);
    rows_again(*p);
}

void reset_layout(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    session::forget_layout(p->path);
    p->cols = default_cols(p);
    say_cols(*p);
    const int key      = cfg::i("list.sort");
    p->sort.key        = (SortKey)(key < 0 || key > kLastField ? 0 : key);
    p->sort.descending = cfg::b("list.sortDescending");
    say_sort(*p);
    rows_again(*p);
    resort(*p);
}

void layout_as_default(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    std::string text;
    for (const auto& c : p->cols) {
        if (!text.empty())
            text += ", ";
        text += std::string(kFieldNames[c.first]) + "=" + std::to_string(c.second);
    }
    cfg::set_text("view.columns", text, "column header: make default");
    // (The setting has no hash and no mark: by name then.)
    cfg::set_int("list.sort", is_hash_field((int)p->sort.key) || p->sort.key == SortKey::Mark ? 0 : (int)p->sort.key,
                 "column header: make default");
    cfg::set_bool("list.sortDescending", p->sort.descending, "column header: make default");
}

// `column` is the table's: 0 the name, then the folder's columns in their order.
void sort_by(int pane, int column)
{
    Pane* p = find(pane);
    if (!p || column < 0 || column > (int)p->cols.size())
        return;
    const int key = column == 0 ? 0 : p->cols[(size_t)column - 1].first;
    if ((int)p->sort.key == key)
        sort_reverse(pane);
    else
        sort_by_field(pane, key);
}

void sort_by_field(int pane, int field)
{
    Pane* p = find(pane);
    if (!p || field < 0 || field > kLastField || (int)p->sort.key == field)
        return;
    p->sort.key = (SortKey)field;
    // Newest and largest first is what those fields are sorted for.
    p->sort.descending = field == (int)SortKey::Modified || field == (int)SortKey::Size || field == (int)SortKey::Created;
    say_sort(*p);
    session::set_sort(p->path, (int)p->sort.key, p->sort.descending);
    resort(*p);
}

void sort_reverse(int pane)
{
    Pane* p = find(pane);
    if (!p)
        return;
    p->sort.descending = !p->sort.descending;
    say_sort(*p);
    session::set_sort(p->path, (int)p->sort.key, p->sort.descending);
    resort(*p);
}

} // namespace bridge
} // namespace fx
