# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's own framebuffers across restarts: drivers/maliwddm/fbkeep.c and
# hpd.c's MwHpdReserve and MwHpdDisplayStop, unchanged, on a pretend VOP2,
# physical memory and registry. `make run`.
CC = gcc
KMD = ../../drivers/maliwddm
FUZZ = ../kmd-fuzz
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment -fno-sanitize-recover=undefined -fno-omit-frame-pointer
# The driver's own files are held to MSVC's warnings, not to these.
CFLAGS += -std=gnu11 -w -D_KERNEL_MODE -I../../include -I$(FUZZ)/wdk -I../../drivers/g610probe

hpd.inc: $(FUZZ)/cut.py $(KMD)/hpd.c
	python3 $(FUZZ)/cut.py $(KMD)/hpd.c InFb ReserveOne MwHpdReserve MwHpdDisplayStop > $@.new
	mv $@.new $@

fbkeep-host: test.c hpd.inc $(wildcard $(KMD)/*.h ../../drivers/common/*.h $(FUZZ)/wdk/*.h) $(KMD)/fbkeep.c
	$(CC) $(CFLAGS) -o $@ test.c

run: fbkeep-host
	./fbkeep-host

clean:
	rm -f fbkeep-host hpd.inc hpd.inc.new

.PHONY: run clean
