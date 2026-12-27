"""wayland-notices.py <dil>/dil/third_party/wayland-protocols [--cpp > src/posix/wayland_notice.inc]

The copyright notices of the Wayland protocol files a Linux Filo is built from
(DIL makes its bindings from them), grouped by the words of their permission
notice: what src/posix/os_posix.cpp's notices() carries for the About page.
Run again when DIL takes a protocol more.
"""
import glob
import io
import os
import re
import sys


def notice_of(path):
    s = io.open(path, encoding='utf-8').read()
    m = re.search(r'<copyright>(.*?)</copyright>', s, re.S)
    text = m.group(1)
    for a, b in (('&lt;', '<'), ('&gt;', '>'), ('&amp;', '&'), ('&quot;', '"')):
        text = text.replace(a, b)
    lines = [l.strip() for l in text.strip().splitlines()]
    holders, k = [], 0
    while k < len(lines) and (lines[k].lower().startswith('copyright') or not lines[k]):
        if lines[k]:
            holders.append(re.sub(r'\s+', ' ', lines[k]))
        k += 1
    # The permission notice as paragraphs, each one line.
    paras, cur = [], []
    for l in lines[k:]:
        if l:
            cur.append(l)
        elif cur:
            paras.append(re.sub(r'\s+', ' ', ' '.join(cur)))
            cur = []
    if cur:
        paras.append(re.sub(r'\s+', ' ', ' '.join(cur)))
    return holders, '\n\n'.join(paras)


def cpp(s):
    out = ''
    for ch in s:
        if ch == '\\':
            out += '\\\\'
        elif ch == '"':
            out += '\\"'
        elif ch == '\n':
            out += '\\n'
        elif ord(ch) < 128:
            out += ch
        else:
            # (An escape ends the literal: a hex digit after it would be read into it.)
            out += ''.join('\\x%02X' % b for b in ch.encode('utf-8')) + '" "'
    return out


def main():
    folder = sys.argv[1]
    groups = {}   # permission text -> [(file, holders)]
    shown = {}    # ...-> the text in its paragraphs
    order = []
    for path in sorted(glob.glob(os.path.join(folder, '*.xml'))):
        holders, perm = notice_of(path)
        key = perm.replace('\n\n', ' ')   # the same words in other paragraphs are one notice
        if key not in groups:
            groups[key] = []
            shown[key] = perm
            order.append(key)
        elif perm.count('\n') > shown[key].count('\n'):
            shown[key] = perm
        groups[key].append((os.path.basename(path)[:-4], holders))
    blocks = []
    for key in order:
        perm = shown[key]
        head = []
        for name, holders in groups[key]:
            head.append(name + ':')
            head.extend('  ' + h for h in holders)
        blocks.append('\n'.join(head) + '\n\n' + perm)
    text = '\n\n----\n\n'.join(blocks)
    if '--cpp' in sys.argv:
        for line in text.split('\n'):
            print('    "' + cpp(line + '\n').replace('" "\\n', '\\n') + '"')
        print('    ;')
    else:
        sys.stdout.buffer.write((text + '\n').encode('utf-8'))
        sys.stderr.write('%d files, %d different permission notices\n' % (sum(len(g) for g in groups.values()), len(order)))


main()
