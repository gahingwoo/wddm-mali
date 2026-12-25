#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""table.inc for test.c: the DDI table as DriverEntry in adapter.c fills it.

gen.py adapter.c version.c ENTRY...: a DRIVER_INITIALIZATION_DATA with every
entry DriverEntry sets and every ENTRY named, one address for each function
it sets them to, the levels of version.c, and DriverEntry, unchanged."""
import re
import sys

adapter, version = (open(p, encoding='utf-8').read() for p in sys.argv[1:3])
body = re.search(r'^NTSTATUS DriverEntry\(.*?^\}$', adapter, re.S | re.M).group(0)
sets = re.findall(r'init\.(DxgkDdi\w+) = (\w+);', body)
levels = re.findall(r'\{ (DXGKDDI_WDDMv\w+), +(DXGKDDI_INTERFACE_VERSION_\w+) \}', version)
if len(sets) < 50 or len(levels) < 6:
    sys.exit('gen.py: DriverEntry or the levels of version.c were not found')
names = [n for n, _ in sets]
names += [n for n in sys.argv[3:] if n not in names]
print('typedef struct {\n    unsigned Version;')
for n in names:
    print(f'    const char *{n};')
print('} DRIVER_INITIALIZATION_DATA;\nstatic DRIVER_INITIALIZATION_DATA table;')
for f in sorted({f for _, f in sets}):
    print(f'static const char {f}[] = "{f}";')
print('static const struct { unsigned Wddm, Ddi; } Levels[] = {')
for v, i in levels:
    print(f'    {{ {v}, {i} }},')
print('};')
print(body)
