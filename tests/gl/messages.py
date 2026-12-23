#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""What failing piglit tests printed, grouped by message.

  messages.py RESULTS compare.txt     the regressions that compare.py lists
  messages.py RESULTS --crashes KNOWN every crash and timeout that KNOWN does
                                      not list; exit 1 if any
"""
import bz2
import collections
import glob
import json
import os
import re
import sys


def load(path):
    for name in glob.glob(os.path.join(path, "results.json*")):
        opener = bz2.open if name.endswith("bz2") else open
        with opener(name, "rt") as f:
            return json.load(f)["tests"]
    return {}


tests = load(sys.argv[1])
if sys.argv[2] == "--crashes":
    names = [n for n, t in tests.items() if t["result"] in ("crash", "timeout", "incomplete")]
    known = {x.split("#")[0].strip() for x in open(sys.argv[3])}
    names = [n for n in names if n not in known]
else:
    names = [m.group(1) for m in re.finditer(r"^  (?:fail|crash|timeout|incomplete) +(\S.*)$",
                                             open(sys.argv[2]).read(), re.M)]

groups = collections.defaultdict(list)
for n in names:
    t = tests.get(n)
    if not t:
        continue
    text = (t.get("err") or "") + "\n" + (t.get("out") or "")
    lines = [x for x in text.splitlines()
             if re.search(r"ssert|rror|NIR|nvalid|Unhandled|UNREACHABLE|Probe|Expected|fail", x)]
    key = lines[0] if lines else "(nothing), exit %s" % t.get("returncode")
    key = re.sub(r"0x[0-9a-f]+|\d+\.\d+|\d+", "#", key)[:200]
    groups[(t["result"], key)].append((n, lines[:6]))

for (result, key), items in sorted(groups.items(), key=lambda x: -len(x[1])):
    print("\n%d x %s: %s" % (len(items), result, key))
    for n, _ in items[:6]:
        print("    " + n)
    for line in items[0][1]:
        print("      | " + line[:200])
print("\n%d tests" % len(names))
raise SystemExit(1 if sys.argv[2] == "--crashes" and names else 0)
