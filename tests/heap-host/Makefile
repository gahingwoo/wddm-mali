# SPDX-License-Identifier: GPL-2.0-only
# When Panfrost makes the tiler heap, and how large: pan_tiler_heap.h as
# mesa-patches/0250 adds it, over a pretend buffer allocator. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror -Wno-unused-function
P = $(wildcard ../../mesa-patches/0250-*.patch)

run: linux windows
	./linux
	./windows

pan_tiler_heap.inc: $(P)
	sed -n '/^+++ .*pan_tiler_heap\.h/,/^diff /p' $< | sed -n 's/^+\([^+].*\)*$$/\1/p' | grep -v '^#include "' > $@
	grep -q pan_tiler_heap_get $@
linux: test.c pan_tiler_heap.inc
	$(CC) $(CFLAGS) -o $@ test.c -lpthread
windows: test.c pan_tiler_heap.inc
	$(CC) $(CFLAGS) -DAS_WINDOWS -o $@ test.c -lpthread

clean:
	rm -f linux windows pan_tiler_heap.inc

.PHONY: run clean
