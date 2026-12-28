# SPDX-License-Identifier: GPL-2.0-only
# Pushed constants from write-combined memory: pan_wc_read.h as
# mesa-patches/0273 adds it. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror
P = $(wildcard ../../mesa-patches/0273-*.patch)

run: wcread-host
	./wcread-host
pan_wc_read.inc: $(P)
	sed -n '/^+++ .*pan_wc_read\.h/,/^diff /p' $< | sed -n 's/^+\([^+].*\)*$$/\1/p' > $@
	grep -q pan_wc_read32 $@
wcread-host: test.c pan_wc_read.inc
	$(CC) $(CFLAGS) -o $@ test.c

clean:
	rm -f wcread-host pan_wc_read.inc

.PHONY: run clean
