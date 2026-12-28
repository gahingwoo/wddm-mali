# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's scan-out slots and windows (drivers/maliwddm/scanout.c) on the
# host: the driver's own functions, cut out of the file as tests/kmd-fuzz
# does, over a display that latches a window's address at the frame start.
# `make run`. scan-old is the same test with the unmap as it was until
# 2026-12-23, which moved every window; it has to fail.
OPT ?= -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment -fno-omit-frame-pointer
CFLAGS = $(OPT) -std=gnu11 -w -D_KERNEL_MODE -DMW_NO_MEMCOUNT -I../../include -I../kmd-fuzz/wdk -I../../drivers/g610probe
KMD = ../../drivers/maliwddm
CUT = ../kmd-fuzz/cut.py

all: scan-host scan-old copy-host sig-host

scan.inc: $(CUT) $(KMD)/scanout.c $(KMD)/hpd.c
	python3 $(CUT) $(KMD)/scanout.c '#defines' W CfgDone Entry Table TableFor Enter Zap SlotLeft WinMoves WinShows AnyShows MwDupPush Leads \
	    IsTen TenWindow WinFormat MwScanToFb MwScanWhy MwScanUsable MwScanFlip MwScanXWhy MwScanXFlip MwScanXToFb \
	    ScaledPrimary SlotFor MwScanMap FlippedMeanwhile XFlippedMeanwhile LeaveX CopyOwed MwScanLeave MwScanUnmap > $@.new
	python3 $(CUT) $(KMD)/hpd.c MwRepaint >> $@.new
	mv $@.new $@

scan-host: test.c scan.inc
	$(CC) $(CFLAGS) -o $@ test.c
scan-old: test.c scan.inc
	$(CC) $(CFLAGS) -DOLD_UNMAP -o $@ test.c

copy.inc: $(CUT) $(KMD)/command.c $(KMD)/hpd.c
	python3 $(CUT) $(KMD)/command.c '#defines' AllocationVa PtMs PtPa PtNonZero PtBefore PtAfter FlushGpuCaches \
	    DoPresentPinned ShowPrimary > $@.new
	python3 $(CUT) $(KMD)/hpd.c DualPixels >> $@.new
	mv $@.new $@

# What the CPU copies of a primary show, for a job-manager Mali and a CSF one.
copy-host: copy.c copy.inc
	$(CC) $(CFLAGS) -o $@ copy.c

sig.inc: $(CUT) $(KMD)/hpd.c
	python3 $(CUT) $(KMD)/hpd.c '#defines' Indicate DpHold DpBusy DpPoll HpdThread UseFb MwDualSrc BindX BindFb \
	    MwHpdBaseline WireAgain SinkSound Restore ApplyHdmi ApplyDp DualDp SigSrc SigRes SigOff SigOn SigWake MwHpdOutputPower \
	    MwHpdSourceVisible SigPoll SigKeep > $@.new
	mv $@.new $@

sigoff.inc: $(CUT) $(KMD)/hdmi.c
	python3 $(CUT) $(KMD)/hdmi.c '#defines' PhyW PhyRst PhyApbRst VopW VpStandby DclkToCru R88CfgDoneVp R88VpStandbyOn \
	    R88DclkOn PhyDisable MwHdmiSignalOff MwHdmiScrambleAdopt MwHdmiScrambleMissing > $@.new
	mv $@.new $@

# The display switched off and on, DisplayOffSignal.
sig-host: sig.c sig.inc sigoff.inc $(KMD)/dispoff_calc.h
	$(CC) $(CFLAGS) -o $@ sig.c

run: scan-host scan-old copy-host sig-host
	./copy-host
	./sig-host
	./scan-host
	@if ./scan-old > scan-old.txt 2>&1; then cat scan-old.txt; echo "scan-old passed: the test does not see the bug"; exit 1; fi
	@grep -m 3 FAIL scan-old.txt
	@echo "scan-old fails, as it has to"

clean:
	rm -f scan-host scan-old copy-host sig-host sig.inc sig.inc.new sigoff.inc sigoff.inc.new scan.inc scan.inc.new copy.inc copy.inc.new scan-old.txt

.PHONY: all run clean
