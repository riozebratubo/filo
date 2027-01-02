// See src/barkeys.h. (Moved here as they were, from src/barorder.cpp.)
#include "src/barkeys.h"

#include <algorithm>
#include <unordered_set>

namespace fx {
namespace bar {

namespace {

// The built-in pieces in the default order: today's bar. A "div" is a divider.
const char* const kDefault[] = {
    "tree", "back", "forward", "up", "path", "pin", "search", "view", "sort", "refresh", "div",
    "newFolder", "newFile", "rename", "delete", "div", "cut", "copy", "paste", "div",
};

// The built-in keys by Slot, for the fixed buttons that are pieces of their
// own (the bin's buttons go with "delete").
const char* const kSlotKey[SCount] = {
    "tree", "back", "forward", "up", "path", "pin", "search", "view", "sort", "refresh",
    "newFolder", "newFile", "rename", "delete", "cut", "copy", "paste",
    "delete", "delete", "delete", "delete",
};

} // namespace

bool is_div(const std::string& k) { return k == "div"; }
bool is_cmd(const std::string& k) { return k.size() > 4 && k.compare(0, 4, "cmd:") == 0; }

// The Slot of a built-in piece's own button, -1 for a key that is none.
int slot_of(const std::string& k)
{
    for (int s = 0; s < SRestore; ++s)
        if (k == kSlotKey[s])
            return s;
    return -1;
}

bool builtin(const std::string& k) { return slot_of(k) >= 0; }

std::vector<std::string> split(const std::string& text)
{
    std::vector<std::string> out;
    std::string              cur;
    for (char c : text) {
        if (c == ',') {
            if (!cur.empty())
                out.push_back(cur);
            cur.clear();
        } else if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
            cur += c;
    }
    if (!cur.empty())
        out.push_back(cur);
    return out;
}

std::string join(const std::vector<std::string>& v)
{
    std::string out;
    for (const std::string& k : v) {
        if (!out.empty())
            out += ',';
        out += k;
    }
    return out;
}

int index_of(const std::vector<std::string>& v, const std::string& k)
{
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i] == k)
            return (int)i;
    return -1;
}

// ---- the order ---------------------------------------------------------------

std::vector<std::string> defaults(const std::vector<std::string>& cmd_ids)
{
    std::vector<std::string> out(std::begin(kDefault), std::end(kDefault));
    for (const std::string& id : cmd_ids)
        out.push_back("cmd:" + id);
    return out;
}

std::vector<std::string> merge(const std::string& order, const std::string& known_text,
                               const std::vector<std::string>& cmd_ids)
{
    const std::vector<std::string> saved = split(order);
    if (saved.empty())
        return defaults(cmd_ids);
    std::unordered_set<std::string> known;
    for (const std::string& k : split(known_text))
        known.insert(k);
    std::unordered_set<std::string> cmds;
    for (const std::string& id : cmd_ids)
        cmds.insert(id);

    std::vector<std::string>        out;
    std::unordered_set<std::string> have;
    for (const std::string& k : saved) {
        if (is_div(k))
            out.push_back(k);
        else if ((builtin(k) || (is_cmd(k) && cmds.count(k.substr(4)))) && have.insert(k).second)
            out.push_back(k);
    }
    // Built-in pieces it never knew of (a later Filo's): after the piece before
    // them in the default order, or first. Path and search are never deleted:
    // missing (a hand edit), they come back the same way.
    for (size_t d = 0; d < sizeof kDefault / sizeof *kDefault; ++d) {
        const std::string k = kDefault[d];
        if (is_div(k) || have.count(k))
            continue;
        if (known.count(k) && k != "path" && k != "search")
            continue;   // deleted
        int at = 0;
        for (size_t p = d; p-- > 0;) {
            const int i = is_div(kDefault[p]) ? -1 : index_of(out, kDefault[p]);
            if (i >= 0) {
                at = i + 1;
                break;
            }
        }
        out.insert(out.begin() + at, k);
        have.insert(k);
    }
    // Commands put on the toolbar since: after the last command placed, or at the end.
    for (const std::string& id : cmd_ids) {
        const std::string k = "cmd:" + id;
        if (have.count(k) || known.count(k))
            continue;
        int at = (int)out.size();
        for (size_t i = out.size(); i-- > 0;)
            if (is_cmd(out[i])) {
                at = (int)i + 1;
                break;
            }
        out.insert(out.begin() + at, k);
        have.insert(k);
    }
    return out;
}

std::vector<std::string> known_of(const std::vector<std::string>& cmd_ids)
{
    std::vector<std::string> known;
    for (const char* k : kDefault)
        if (!is_div(k))
            known.push_back(k);
    for (const std::string& id : cmd_ids)
        known.push_back("cmd:" + id);
    return known;
}

std::vector<std::string> moved(const std::vector<std::string>& keys, int from, int to)
{
    if (from < 0 || from >= (int)keys.size())
        return keys;
    std::vector<std::string> out = keys;
    const std::string        k   = out[(size_t)from];
    out.erase(out.begin() + from);
    to = std::max(0, std::min(to, (int)out.size()));
    out.insert(out.begin() + to, k);
    return out;
}

std::vector<std::string> removed(const std::vector<std::string>& keys, int at)
{
    if (at < 0 || at >= (int)keys.size() || !deletable(keys[(size_t)at]))
        return keys;
    std::vector<std::string> out = keys;
    out.erase(out.begin() + at);
    return out;
}

std::vector<std::string> inserted(const std::vector<std::string>& keys, int at, const std::string& key)
{
    std::vector<std::string> out = keys;
    if (!is_div(key) && index_of(out, key) >= 0)
        return out;   // there already
    const int pos = at < 0 || at >= (int)out.size() ? (int)out.size() : at + 1;
    out.insert(out.begin() + pos, key);
    return out;
}

std::vector<std::string> deleted(const std::vector<std::string>& keys, const std::vector<std::string>& cmd_ids)
{
    std::vector<std::string> out;
    for (const char* k : kDefault)
        if (!is_div(k) && deletable(k) && index_of(keys, k) < 0)
            out.push_back(k);
    for (const std::string& id : cmd_ids) {
        const std::string k = "cmd:" + id;
        if (index_of(keys, k) < 0)
            out.push_back(k);
    }
    return out;
}

bool deletable(const std::string& key) { return key != "path" && key != "search" && !key.empty(); }

int divs(const std::vector<std::string>& keys)
{
    int n = 0;
    for (const std::string& k : keys)
        n += is_div(k) ? 1 : 0;
    return n;
}

int cmd_index(const std::string& key, const std::vector<std::string>& cmd_ids)
{
    return is_cmd(key) ? index_of(cmd_ids, key.substr(4)) : -1;
}

} // namespace bar
} // namespace fx
