# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's display half on a pretend RK3588 and a pretend dxgkrnl: hpd.c,
# four.c, scanout.c, hdmi.c, dp.c, display.c and what they need, whole.
# `make run`. KMD=path builds another tree's driver (make golden).
OPT ?= -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment,shift -fno-omit-frame-pointer
KMD ?= ../../drivers/maliwddm
CFLAGS = $(OPT) -std=gnu11 -w -D_KERNEL_MODE -DMW_NO_MEMCOUNT '-DKEEP_KERNEL(v)=1' -Iwdk -DKMD_H='"$(KMD)/maliwddm.h"' -DKMD_H2='"$(KMD)/wddm2.h"' -I$(KMD) -I$(KMD)/../../include -I$(KMD)/../g610probe
CUT = python3 ../kmd-fuzz/cut.py
OUT ?= .
DRV = hpd.c scanout.c hdmi.c dp.c display.c vop2x.c afbc.c backlight.c fbkeep.c usbcport.c hdmisink.c rk356x.c \
      $(notdir $(wildcard $(KMD)/four.c $(KMD)/outwin.c $(KMD)/hdmiport.c))
OBJ = $(DRV:%.c=$(OUT)/%.drv.o)
HDR = $(wildcard $(KMD)/*.h wdk/*.h ../kmd-fuzz/wdk/*.h) host.h board.h lit.h ../four-model/vop2_model.h

$(OUT)/%.drv.o: $(KMD)/%.c $(HDR)
	$(CC) $(CFLAGS) -c -o $@ $<
$(OUT)/cmd.inc: $(KMD)/command.c $(KMD)/memory.c
	$(CUT) $(KMD)/command.c type:MW_VSYNC '#defines' PtMs PtPa PtNonZero PtBefore PtAfter Synchronize $(shell grep -q "void VsyncNotify" $(KMD)/command.c && echo VsyncNotify) $(shell grep -q "void DupVsync" $(KMD)/command.c && echo DupVsync) SyncVsync \
	    $(shell grep -q MwFlipDegreesX $(KMD)/command.c && echo MwFlipDegreesX FourDue) MwFlipDegrees FlushGpuCaches ShowPrimary MwShowSave VsyncTick VsyncDpc VsyncWant VsyncExNext VsyncExArm \
	    VsyncExCancel VsyncExCallback CopyThread MwCopyForget MwControlInterrupt > $@.new
	$(CUT) $(KMD)/memory.c MwDescribeAllocation >> $@.new
	mv $@.new $@
$(OUT)/cmd.o: cmd.c $(OUT)/cmd.inc $(HDR)
	$(CC) $(CFLAGS) -I$(OUT) -c -o $@ $<
$(OUT)/host.o $(OUT)/legacy.o $(OUT)/late.o $(OUT)/test.o $(OUT)/dup.o $(OUT)/starts.o $(OUT)/rk3576.o: $(OUT)/%.o: %.c $(HDR)
	$(CC) $(CFLAGS) -c -o $@ $<
$(OUT)/legacy: $(OUT)/legacy.o $(OUT)/host.o $(OUT)/cmd.o $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lpthread
$(OUT)/displays4-host: $(OUT)/test.o $(OUT)/host.o $(OUT)/cmd.o $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lpthread
$(OUT)/starts: $(OUT)/starts.o $(OUT)/host.o $(OUT)/cmd.o $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lpthread
$(OUT)/dup: $(OUT)/dup.o $(OUT)/host.o $(OUT)/cmd.o $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lpthread
$(OUT)/late: $(OUT)/late.o $(OUT)/host.o $(OUT)/cmd.o $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lpthread

$(OUT)/rk3576: $(OUT)/rk3576.o $(OUT)/host.o $(OUT)/cmd.o $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lpthread

# The pretend adapter is thrown away between two scenarios.
run golden: export ASAN_OPTIONS = detect_leaks=0
run: $(OUT)/legacy $(OUT)/late $(OUT)/displays4-host $(OUT)/dup $(OUT)/starts $(OUT)/rk3576
	$(OUT)/legacy | diff legacy.txt - && echo "Displays4 0: every register write as before"
	$(OUT)/legacy 4m | diff legacy.txt - && echo "the same on the TaishanPi 4M with its defaults set to 0"
	$(OUT)/late
	$(OUT)/displays4-host
	$(OUT)/dup
	$(OUT)/starts
	$(OUT)/rk3576
	@echo "the same as from a reported WDDM 2.3 on"
	WDDM24=1 $(OUT)/late
	WDDM24=1 $(OUT)/displays4-host
	WDDM24=1 $(OUT)/dup
	WDDM24=1 $(OUT)/rk3576

# legacy.txt again, from a tree of the driver before Displays4 and
# DisplayOffSignal (a cmd.inc here would be taken instead of OUT's):
#   make clean
#   git archive 3fd04ff drivers include video | tar x -C /tmp/base
#   make golden KMD=/tmp/base/drivers/maliwddm OUT=/tmp/base
golden: $(OUT)/legacy
	$(OUT)/legacy > legacy.txt

clean:
	rm -f *.o *.inc *.inc.new legacy late displays4-host dup starts rk3576

.PHONY: run golden clean
