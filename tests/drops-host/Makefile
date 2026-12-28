# SPDX-License-Identifier: GPL-2.0-only
# tools/video-drops/drops.js: the counting, without a browser. `make run`;
# needs node, and says so where there is none.
run:
	@if command -v node > /dev/null; then node test.js; else echo "drops: no node here, not run"; fi
clean:
.PHONY: run clean
