# The .dil functions that only pass their parameters on to one C++ function,
#
#     function cancel(id: int) native { fx::jobs::cancel(id); }
#
# written as DIL's direct binding instead: body-less in a global that names
# where its functions are (`global Ops native "fx::jobs::{snake}"`), and with
# the function's own `native "fx::bridge::undo"` where it is another one.
# The C++ dilc writes for either is the same call, so the program is the same.
#
#   python tools/edits/native-bind.py            what it would do, per file
#   python tools/edits/native-bind.py --write    do it
#
# Only a function whose body is exactly `[return] callee(its parameters, in
# order);` is touched; one with a comment after it, a cast, another argument
# or a second statement stays as it is.
import re
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WRITE = '--write' in sys.argv

HEAD = (r'^(?P<ind>[ \t]*)function (?P<name>\w+)\((?P<params>[^)]*)\)'
        r'(?P<ret> -> [^{]*?)?(?P<reads> reads\([^)]*\))? native \{')
ONE = re.compile(HEAD + r' (?P<return>return )?(?P<callee>[\w:]+)\((?P<args>[^;]*)\); \}$')
FIRST = re.compile(HEAD + r'$')
BODY = re.compile(r'^[ \t]*(?P<return>return )?(?P<callee>[\w:]+)\((?P<args>[^;]*)\);$')
GLOBAL = re.compile(r'^global (?P<name>\w+)(?P<mods>(?: (?:reflect|controller))*)$')


def snake(n):
    s = ''
    for i, ch in enumerate(n):
        if ch.isupper():
            after_small = i > 0 and (n[i - 1].islower() or n[i - 1].isdigit())
            word_start = i > 0 and n[i - 1].isupper() and i + 1 < len(n) and n[i + 1].islower()
            if after_small or word_start:
                s += '_'
            s += ch.lower()
        else:
            s += ch
    return s


def param_names(params):
    names = []
    for p in params.split(','):
        p = p.strip()
        if not p:
            continue
        names.append(re.split(r'[:=]', p)[0].strip())
    return names


def forwarder(m, body):
    """The callee when the function only passes its parameters on; else None."""
    args = [a.strip() for a in body.group('args').split(',')] if body.group('args').strip() else []
    if args != param_names(m.group('params')):
        return None
    if bool(body.group('return')) != bool(m.group('ret')):
        return None
    if '::' not in body.group('callee'):
        return None
    return body.group('callee')


def convert(path):
    text = path.read_text(encoding='utf-8', newline='')
    eol = '\r\n' if '\r\n' in text else '\n'
    lines = text.split(eol)

    # Pass 1: the forwarders, and the global each is in.
    found = []      # (first line, last line, match, callee, global line or None)
    current = None  # the line of the global we are in
    i = 0
    while i < len(lines):
        line = lines[i]
        if GLOBAL.match(line):
            current = i
        elif line.startswith('}'):
            current = None
        elif re.match(r'^\w', line):
            current = None   # a component, a struct: not a global
        m = ONE.match(line)
        if m:
            callee = forwarder(m, m)
            if callee:
                found.append((i, i, m, callee, current))
        else:
            m = FIRST.match(line)
            if m and i + 2 < len(lines) and lines[i + 2].strip() == '}':
                b = BODY.match(lines[i + 1])
                if b:
                    callee = forwarder(m, b)
                    if callee:
                        found.append((i, i + 2, m, callee, current))
                        i += 2
        i += 1

    # Pass 2: per global, where most of its functions are and how they are spelt.
    heads = {}   # global line -> (pattern text, namespace, rule)
    for g in {f[4] for f in found if f[4] is not None}:
        votes = Counter()
        for (_, _, m, callee, gl) in found:
            if gl != g:
                continue
            ns, last = callee.rsplit('::', 1)
            if last == snake(m.group('name')):
                votes[(ns, 'snake')] += 1
            if last == m.group('name'):
                votes[(ns, 'name')] += 1
        if not votes:
            continue
        # The most functions; of two that take as many, the plain name.
        (ns, rule), n = max(votes.items(), key=lambda kv: (kv[1], kv[0][1] == 'name'))
        if n >= 2:
            heads[g] = (ns if rule == 'name' else ns + '::{snake}', ns, rule)

    bodyless = own = 0
    out = list(lines)
    for (a, b, m, callee, g) in found:
        sig = '%sfunction %s(%s)%s%s' % (m.group('ind'), m.group('name'), m.group('params'),
                                         m.group('ret') or '', m.group('reads') or '')
        fits = False
        if g in heads:
            _, ns, rule = heads[g]
            want = snake(m.group('name')) if rule == 'snake' else m.group('name')
            fits = callee == ns + '::' + want
        if fits:
            out[a] = sig
            bodyless += 1
        else:
            out[a] = sig + ' native "%s"' % callee
            own += 1
        for k in range(a + 1, b + 1):
            out[k] = None
    for g, (pattern, _, _) in heads.items():
        out[g] = out[g] + ' native "%s"' % pattern

    new = eol.join(l for l in out if l is not None)
    print('%-20s %3d body-less, %3d with their own native "...", %2d globals named, %+d lines'
          % (path.name, bodyless, own, len(heads), new.count(eol) - text.count(eol)))
    if WRITE and new != text:
        path.write_text(new, encoding='utf-8', newline='')


for p in sorted((ROOT / 'ui').glob('*.dil')):
    convert(p)
