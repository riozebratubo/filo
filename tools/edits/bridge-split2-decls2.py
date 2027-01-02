"""The second split of src/bridge.cpp, what the first build of it asked for: purged() is the
windows' own (not in impl), and the fields' names are a table said extern so the part sees it."""
from subst import sub

sub('src/bridge_impl.h', [
    ("""std::function<void(bool)>        purged(int pane);
""",
     """extern const char* const         kFieldNames[12];   // a field's name in "view.columns", by its number
"""),
    ("""} // namespace impl
using namespace impl;
} // namespace bridge
} // namespace fx
""",
     """} // namespace impl
using namespace impl;

// (The windows' own, with no place in src/bridge.h: src/bridge_items.cpp asks for it.)
std::function<void(bool)> purged(int pane);

} // namespace bridge
} // namespace fx
"""),
])
