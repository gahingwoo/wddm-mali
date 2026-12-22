#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Two piglit runs side by side.

  compare.py native.csv geom.csv [--known FILE] [--title TEXT]

The CSVs are of `piglit summary csv`: name, time, returncode, result. A
regression is a test that passes on llvmpipe's own stages and not with ours.
The exit code is the number of regressions (at most 1) that are not in FILE,
one name a line, # for comments.
"""
import argparse
import collections
import csv
import re

BAD = ("fail", "crash", "timeout", "incomplete", "dmesg-fail")


def load(path):
    out = {}
    with open(path, newline="") as f:
        for row in csv.reader(f):
            if len(row) < 4 or row[0] == "name":
                continue
            # The order of the columns has changed between versions
            result = next((c for c in row[1:] if re.fullmatch(
                r"pass|fail|skip|crash|timeout|warn|incomplete|notrun|dmesg-\w+", c)), "?")
            out[row[0]] = result
    return out


def group(name):
    parts = name.split("@")
    return "@".join(parts[:2]) if len(parts) > 1 else name


p = argparse.ArgumentParser()
p.add_argument("native")
p.add_argument("geom")
p.add_argument("--known")
p.add_argument("--title", default="u_geom")
a = p.parse_args()

native, geom = load(a.native), load(a.geom)
known = set()
if a.known:
    with open(a.known) as f:
        known = {x.split("#")[0].strip() for x in f} - {""}

rows = collections.defaultdict(collections.Counter)
regressions, skipped = [], []
for name, was in sorted(native.items()):
    now = geom.get(name, "notrun")
    c = rows[group(name)]
    c["native " + was] += 1
    c["geom " + now] += 1
    if was in ("pass", "warn") and now not in ("pass", "warn"):
        (skipped if now in ("skip", "notrun") else regressions).append((name, now))
        c["regressed"] += now not in ("skip", "notrun")

print("%s: %d tests" % (a.title, len(native)))
print("%-52s %7s %7s %6s %6s %6s" % ("group", "native", a.title[:7], "skip", "bad", "regr."))
total = collections.Counter()
for g, c in sorted(rows.items()):
    v = (c["native pass"], c["geom pass"], c["geom skip"] + c["geom notrun"],
         sum(c["geom " + b] for b in BAD), c["regressed"])
    for i, x in enumerate(v):
        total[i] += x
    print("%-52s %7d %7d %6d %6d %6d" % ((g[:52],) + v))
print("%-52s %7d %7d %6d %6d %6d" % (("all",) + tuple(total[i] for i in range(5))))

new = [r for r in regressions if r[0] not in known]
for title, items in (("regressions", new),
                     ("known", [r for r in regressions if r[0] in known]),
                     ("pass natively, skipped with ours", skipped)):
    print("\n%s: %d" % (title, len(items)))
    for name, now in items[:400]:
        print("  %-8s %s" % (now, name))
raise SystemExit(1 if new else 0)
