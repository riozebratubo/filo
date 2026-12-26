#!/usr/bin/env python3
"""Writes src/posix/casetables.inc: the letters' upper case and the letter under
an accent, for the tables names are ordered and searched by off Windows
(src/posix/os_posix.cpp listing_tables). Windows asks its own system for both
(src/win/listing_win.cpp); this is the same two questions answered from the
Unicode data Python carries, so the file says which version it was.

    python3 tools/casetables.py
"""
import os
import unicodedata

upper = []
for cp in range(0x80, 0x10000):
    if 0xD800 <= cp <= 0xDFFF:
        continue
    u = chr(cp).upper()
    if len(u) == 1 and ord(u) != cp and ord(u) < 0x10000:
        upper.append((cp, ord(u)))

# The letter under an accent: a composed letter taken apart, when that is one
# letter followed only by combining marks. Latin, Greek and Cyrillic and their
# additions (below U+2000), as the Windows table has it.
base = []
for cp in range(0x00C0, 0x2000):
    d = unicodedata.normalize("NFD", chr(cp))
    if len(d) < 2 or d[0] == chr(cp):
        continue
    if all(0x0300 <= ord(c) <= 0x036F for c in d[1:]) and ord(d[0]) < 0x10000:
        base.append((cp, ord(d[0])))

here = os.path.dirname(os.path.abspath(__file__))
out = os.path.join(here, "..", "src", "posix", "casetables.inc")
with open(out, "w", newline="\n") as f:
    f.write("// Made by tools/casetables.py from Unicode %s: do not edit.\n" % unicodedata.unidata_version)
    for name, pairs in (("kUpperPairs", upper), ("kBasePairs", base)):
        f.write("static const uint16_t %s[][2] = {\n" % name)
        for i in range(0, len(pairs), 8):
            f.write("    " + " ".join("{0x%04X,0x%04X}," % p for p in pairs[i:i + 8]) + "\n")
        f.write("};\n")
print("%d upper, %d base -> %s" % (len(upper), len(base), os.path.normpath(out)))
