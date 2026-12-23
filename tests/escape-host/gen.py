#!/usr/bin/env python3
# gen.py - does a message handler write only what the caller sent?
#
#   gen.py [--selftest] <drivers/maliwddm>  >  check.c
#
# A handler that takes (T *D, ULONG Size) fills the newer fields of T only
# when Size says the caller has them: if (Size >= X) { D->Field = ...; }.
# The clock report once asked for 80 bytes and wrote 96: any program could
# make the driver write past the message. This reads those blocks out of the
# source and writes a C file with one static assertion per field: the field
# ends inside X. The compiler does the arithmetic, on the real header.
#
# Not seen: writes through another pointer, and the fields before the first
# "if (Size", which the callers' own check covers.
#
# SPDX-License-Identifier: GPL-2.0-only

import glob
import os
import re
import sys

HEAD = re.compile(r'\b(\w+)\s*\([^;{}()]*?\b(\w+)\s*\*\s*(\w+)\s*,\s*ULONG\s+(\w*Size)\s*\)\s*\{')


def block(text, i, a='{', b='}'):
    """The end of the block whose opening sign is at i."""
    depth = 0
    for j in range(i, len(text)):
        depth += {a: 1, b: -1}.get(text[j], 0)
        if not depth:
            return j
    return len(text)


def found(path, text):
    """[(file, function, type, field, limit)]"""
    text = re.sub(r'/\*.*?\*/|//[^\n]*', ' ', text, flags=re.S)
    out = []
    for m in HEAD.finditer(text):
        body = text[m.end() - 1:block(text, m.end() - 1)]
        for g in re.finditer(r'\bif\s*\(', body):
            end = block(body, g.end() - 1, '(', ')')
            cond = body[g.end():end]
            lim = re.match(r'\s*' + m[4] + r'\s*>=\s*(.+)$', cond.split('&&')[0], re.S)
            if not lim:
                continue
            rest = body[end + 1:]
            s = len(rest) - len(rest.lstrip())
            part = rest[s:block(rest, s)] if rest[s:s + 1] == '{' else rest[:rest.index(';')]
            # A nested "if (Size >= more)" is looked at on its own.
            for n in reversed(list(re.finditer(r'\bif\s*\(\s*' + m[4] + r'\s*>=', part))):
                b = part.find('{', n.end())
                part = part[:n.start()] + (part[block(part, b) + 1:] if b >= 0 else '')
            for f in dict.fromkeys(re.findall(r'\b' + m[3] + r'\s*->\s*(\w+)(?:\s*\[[^]]*\])?\s*(?:=(?!=)|\+=|\|=|\+\+)', part)):
                out.append((os.path.basename(path), m[1], m[2], f, ' '.join(lim[1].split())))
    return out


def selftest():
    t = '''static void F(A *a, T *D, ULONG Size) {
        D->Old = 1;
        if (Size >= V2) { D->X = 1; if (Size >= V3) { D->Y = 2; } D->Z[1] = 3; if (D->Q == 4) D->R = 1; }
        if (Size >= sizeof(T) && a->On) D->W = 1; }'''
    got = [(f, l) for _, _, _, f, l in found('a.c', t)]
    assert got == [('X', 'V2'), ('Z', 'V2'), ('R', 'V2'), ('Y', 'V3'), ('W', 'sizeof(T)')], got


def main():
    selftest()
    a = [x for x in sys.argv[1:] if x != '--selftest']
    if not a:
        return
    rows = [r for p in sorted(glob.glob(os.path.join(a[0], '*.c'))) for r in found(p, open(p, encoding='utf-8').read())]
    if not rows:
        sys.exit('gen.py: no handler with "if (Size >= ...)" found')
    print('/* Written by gen.py. */\n#include <stddef.h>\n#include <stdio.h>\n#include "maliwddm_abi.h"\n'
          '#define END(T, f) (offsetof(T, f) + sizeof(((T *)0)->f))\n#define RTL_SIZEOF_THROUGH_FIELD(T, f) END(T, f)\n'
          '#define FIELD_OFFSET(T, f) offsetof(T, f)')
    for file, fn, t, f, lim in rows:
        print(f'_Static_assert(END({t}, {f}) <= ({lim}), "{file}, {fn}: writes {t}.{f} for a caller that sent less");')
    print(f'int main(void) {{ puts("{len(rows)} fields behind a length check, all inside it"); return 0; }}')


if __name__ == '__main__':
    main()
