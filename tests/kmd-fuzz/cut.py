#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Functions of a driver source file, for a host test that cannot build the
whole file: cut.py FILE NAME... prints them in the order given, unchanged,
with #line so that a report names the driver's own line. NAME "#defines"
prints every #define of the file, "type:NAME" the typedef struct that ends
in NAME. A name that is not there is an error: the test follows the driver.
"""
import re
import sys


def function(lines, name):
    start = re.compile(r'^[A-Za-z_][^;]*\b' + re.escape(name) + r'\(')
    for i, line in enumerate(lines):
        if not start.match(line):
            continue
        for k in range(i, min(i + 12, len(lines))):
            if lines[k].rstrip().endswith(';'):
                break
            if lines[k].rstrip() == '{':
                end = next(e for e in range(k, len(lines)) if lines[e].rstrip() == '}')
                return i, end
    return None


def typedef(lines, name):
    for i, line in enumerate(lines):
        if re.match(r'^\} ' + re.escape(name) + r';', line):
            start = next(s for s in range(i, -1, -1) if lines[s].startswith('typedef struct'))
            return start, i
    return None


def main():
    path, names = sys.argv[1], sys.argv[2:]
    lines = open(path, encoding='utf-8').read().split('\n')
    out = []
    for name in names:
        if name == '#defines':
            i = 0
            while i < len(lines):
                if lines[i].startswith('#define '):
                    while lines[i].endswith('\\'):
                        out.append(lines[i])
                        i += 1
                    out.append(lines[i])
                i += 1
            continue
        found = typedef(lines, name[5:]) if name.startswith('type:') else function(lines, name)
        if not found:
            sys.exit('%s: no %s' % (path, name))
        out.append('#line %d "%s"' % (found[0] + 1, path))
        out += lines[found[0]:found[1] + 1]
    print('\n'.join(out))


main()
