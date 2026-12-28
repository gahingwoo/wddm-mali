# SPDX-License-Identifier: GPL-2.0-only
# mali_minmax.h as mesa-patches/0271 adds it against the plain loop.
# `make run`; on other than arm64 it only has to decline.
CFLAGS ?= -O2 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror
P = $(wildcard ../../mesa-patches/0271-*.patch)

run: minmax-host
	./minmax-host
mali_minmax.inc: $(P)
	sed -n '/^+++ .*mali_minmax\.h/,/^diff /p' $< | sed -n 's/^+\([^+].*\)*$$/\1/p' > $@
	grep -q mali_minmax_u16 $@
minmax-host: test.c mali_minmax.inc
	$(CC) $(CFLAGS) -o $@ test.c

clean:
	rm -f minmax-host mali_minmax.inc

.PHONY: run clean
