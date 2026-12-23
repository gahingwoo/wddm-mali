# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's HDMI outputs (drivers/maliwddm/hdmi.c, hdmiport.c) on the host.
# legacy-host: with one output every register access is what it was before
# there were two (golden.txt). four-host: Displays4's two ports at once.
# `make run`; `./legacy-host -v` for the whole log.
OPT ?= -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment -fno-omit-frame-pointer
CFLAGS = $(OPT) -std=gnu11 -w -D_KERNEL_MODE -DMW_NO_MEMCOUNT -I../../include -I../kmd-fuzz/wdk -I../../drivers/g610probe
KMD = ../../drivers/maliwddm
HDRS = world.h $(wildcard $(KMD)/*.h)

all: legacy-host four-host

legacy-host: legacy.c $(KMD)/hdmi.c $(HDRS)
	$(CC) $(CFLAGS) -DFOUR -o $@ legacy.c
# hdmiport.c whole, without its #include, whose names hdmi.c has too.
port.inc: $(KMD)/hdmiport.c
	sed 's/^#include "maliwddm.h"//; s/^static KDEFERRED_ROUTINE HpdDpc;//' $< > $@
four-host: four.c port.inc $(KMD)/hdmi.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ four.c

run: all
	./legacy-host > legacy.txt
	diff golden.txt legacy.txt
	@echo "one output: `wc -l < golden.txt` steps, every register access as before"
	./four-host

clean:
	rm -f legacy-host four-host legacy.txt port.inc

.PHONY: all run clean
