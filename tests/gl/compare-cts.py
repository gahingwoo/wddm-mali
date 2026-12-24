#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Two deqp-runner results of the OpenGL conformance tests, compared.

  compare-cts.py native.csv geom.csv [--known FILE --again again.csv]
  compare-cts.py --known FILE --again again.csv      only the last of these

Exit 1 if a test passes natively, fails with u_geom, and FILE does not say why,
if one that FILE names does not pass in again.csv, where its reason is gone,
or if a tenth of the tests of a version have no result: then nothing was shown.
"""
import argparse
import collections

GOOD = {"Pass", "QualityWarning", "CompatibilityWarning", "Warn"}
SKIP = {"NotSupported", "Skip", "Waiver"}


def load(name):
    with open(name) as f:
        return dict(x.split(",")[:2] for x in f if x.count(",") >= 1)


p = argparse.ArgumentParser()
p.add_argument("native", nargs="?")
p.add_argument("geom", nargs="?")
p.add_argument("--known")
p.add_argument("--again")
a = p.parse_args()
native, geom = (load(a.native), load(a.geom)) if a.native else ({}, {})
known = set()
if a.known:
    with open(a.known) as f:
        known = {x.split("#")[0].strip() for x in f} - {""}

rows = collections.defaultdict(collections.Counter)
regressions, skipped, both = [], [], []
for name, was in sorted(native.items()):
    now = geom.get(name, "Missing")
    c = rows[name.split(".")[0]]
    c["n"] += was in GOOD
    c["g"] += now in GOOD
    c["s"] += now in SKIP
    c["b"] += now not in GOOD | SKIP
    if now in GOOD | SKIP:
        if was in GOOD and now in SKIP:
            skipped.append((name, now))
    elif was in GOOD:
        regressions.append((name, now))
        c["r"] += 1
    else:
        both.append((name, now))
if native:
    print("%-12s %8s %8s %8s %8s %8s" % ("", "native", "u_geom", "skip", "bad", "regr."))
for g, c in sorted(rows.items()):
    print("%-12s %8d %8d %8d %8d %8d" % (g, c["n"], c["g"], c["s"], c["b"], c["r"]))
empty = [g for g in ("KHR-GL32", "KHR-GL33", "KHR-GL40") if rows[g]["n"] + rows[g]["s"] < 9 * rows[g]["b"] + 1]
if not a.native:
    empty = []
if empty:
    print("\nno useful result: " + ", ".join(empty))
new = [r for r in regressions if r[0] not in known]
for title, items in () if not a.native else (("regressions", new), ("known", [r for r in regressions if r[0] in known]),
                     ("pass natively, not supported with ours", skipped), ("do not pass natively either", both)):
    print("\n%s: %d" % (title, len(items)))
    for name, now in items[:300]:
        print(("  %-8s %s" if title == "regressions" else "  - %-8s %s") % (now, name))
still = []
if a.again:
    again = load(a.again)
    still = [(n, again.get(n, "Missing")) for n in sorted(known) if again.get(n) not in GOOD]
    print("\nknown, and pass without the reason: %d of %d" % (len(known) - len(still), len(known)))
    for name, now in still:
        print("  %-8s %s" % (now, name))
raise SystemExit(1 if new or empty or still else 0)
