#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Put dxbc-spirv where mesa-patches/0150 builds it from.

    ci/dxbc-spirv.py <Mesa tree>

dxbc-spirv (MIT, https://github.com/doitsujin/dxbc-spirv) and the
SPIRV-Headers it includes, at fixed commits, without their history.
"""
import os
import subprocess
import sys

DIR = 'src/gallium/frontends/d3d10umd/dxbc_nir/dxbc-spirv'
SOURCES = (
    ('https://github.com/doitsujin/dxbc-spirv.git',
     '2ecf5bc90a18faf8ed54d2e54f5bb973fdfc445f', ''),
    # Its submodule at that commit.
    ('https://github.com/KhronosGroup/SPIRV-Headers.git',
     'c8ad050fcb29e42a2f57d9f59e97488f465c436d', 'submodules/spirv_headers'),
)

for url, commit, where in SOURCES:
    path = os.path.join(sys.argv[1], DIR, where)
    os.makedirs(path, exist_ok=True)
    for args in (['init', '-q'],
                 ['fetch', '-q', '--depth', '1', url, commit],
                 ['-c', 'advice.detachedHead=false', 'checkout', '-q', 'FETCH_HEAD']):
        subprocess.run(['git', '-C', path] + args, check=True)
    print(url, commit)
