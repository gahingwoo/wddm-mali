# SPDX-License-Identifier: GPL-2.0-only
# When a texture the CPU overwrites becomes linear: pan_stream.h as
# mesa-patches/0260 adds it, over frames as dwm.exe gets them. `make run`;
# `make run OLD=1` with Mesa's own 8 for comparison, which has to fail.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror
P = $(wildcard ../../mesa-patches/0260-*.patch)

run: stream-host
	./stream-host $(if $(OLD),old)
pan_stream.inc: $(P)
	sed -n '/^+++ .*pan_stream\.h/,/^diff /p' $< | sed -n 's/^+\([^+].*\)*$$/\1/p' > $@
	grep -q pan_stream_threshold $@
stream-host: test.c pan_stream.inc
	$(CC) $(CFLAGS) -o $@ test.c

clean:
	rm -f stream-host pan_stream.inc

.PHONY: run clean
