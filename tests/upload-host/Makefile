# SPDX-License-Identifier: GPL-2.0-only
# Which uploads into a compressed texture share a batch: pan_upload.h as
# mesa-patches/0272 adds it. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror
P = $(wildcard ../../mesa-patches/0272-*.patch)

run: upload-host
	./upload-host
pan_upload.inc: $(P)
	sed -n '/^+++ .*pan_upload\.h/,/^diff /p' $< | sed -n 's/^+\([^+].*\)*$$/\1/p' > $@
	grep -q pan_upload_joins $@
upload-host: test.c pan_upload.inc
	$(CC) $(CFLAGS) -o $@ test.c

clean:
	rm -f upload-host pan_upload.inc

.PHONY: run clean
