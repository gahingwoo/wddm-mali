# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's one memory segment (memory.c, segment_calc.h): its size on
# boards with different amounts of memory, what the driver tells dxgkrnl, and
# whether the working sets of Windows' setup at 3840x2160 fit. `make run`.
OPT ?= -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment,shift -fno-omit-frame-pointer
KMD = ../../drivers/maliwddm
CFLAGS = $(OPT) -std=gnu11 -w -Werror=implicit-function-declaration -D_KERNEL_MODE -DMW_NO_MEMCOUNT \
	 -I../../include -I../displays4-host/wdk -I$(KMD) -I../../drivers/g610probe

segment-host: test.c drv.inc $(wildcard $(KMD)/*.h ../displays4-host/wdk/*.h)
	$(CC) $(CFLAGS) -o $@ $<
drv.inc: Makefile $(KMD)/memory.c ../kmd-fuzz/cut.py
	python3 ../kmd-fuzz/cut.py $(KMD)/memory.c MwSegmentSize MwQuerySegment MwQuerySegment4 > $@.new
	mv $@.new $@

run: segment-host
	./segment-host

clean:
	rm -f drv.inc drv.inc.new segment-host

.PHONY: run clean
