# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's DDI table at every WDDM version it can report, against what
# dxgkrnl calls without a test for NULL. `make run`; KMD=path for another tree.
KMD ?= ../../drivers/maliwddm
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter
ENTRIES = $(shell grep -oE '\b(NEED|NONE|T)\([A-Z][A-Za-z0-9]+\)' test.c | sed 's/.*(/DxgkDdi/; s/)//' | sort -u)

run: test.c gen.py
	python3 gen.py $(KMD)/adapter.c $(KMD)/version.c $(ENTRIES) > table.inc
	$(CC) $(CFLAGS) -DWDDM2PLAN='"$(KMD)/wddm2plan.h"' -o dditable-host test.c
	./dditable-host

clean:
	rm -f dditable-host table.inc

.PHONY: run clean
