"""Exact replacements in CRLF sources, each text found exactly once or nothing is written.

Import it from an edit script kept beside it:

    from subst import sub
    sub('src/x.cpp', [("old text\\n", "new text\\n"), ...])

The texts are written with \\n; they are matched and written with the file's own
line ends (CRLF here). Paths are taken from the repository's root, wherever the
script is run from. A text found no times or more than once stops the script
before that file is written. Run `git diff --numstat` afterwards all the same.
"""
import io
import os
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))


def sub(path, pairs, root=ROOT):
    full = os.path.join(root, path)
    text = io.open(full, encoding='utf-8', newline='').read()
    crlf = '\r\n' in text
    for old, new in pairs:
        if crlf:
            old = old.replace('\r\n', '\n').replace('\n', '\r\n')
            new = new.replace('\r\n', '\n').replace('\n', '\r\n')
        found = text.count(old)
        if found != 1:
            print('NOT WRITTEN %s: found %d times: %r' % (path, found, old[:70]))
            sys.exit(1)
        text = text.replace(old, new)
    io.open(full, 'w', encoding='utf-8', newline='').write(text)
    print('ok %s (%d)' % (path, len(pairs)))


def to_crlf(path, root=ROOT):
    """A file written with bare LF given the repository's CRLF."""
    full = os.path.join(root, path)
    text = io.open(full, encoding='utf-8', newline='').read()
    fixed = text.replace('\r\n', '\n').replace('\n', '\r\n')
    if fixed != text:
        io.open(full, 'w', encoding='utf-8', newline='').write(fixed)
        print('crlf %s' % path)
