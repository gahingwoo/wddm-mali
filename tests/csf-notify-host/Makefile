# SPDX-License-Identifier: GPL-2.0-only
# How a CSF Mali's finished DMA buffers get to dxgkrnl: csfgpu.c's worker,
# whole, and command.c's half of it, against a pretend dxgkrnl that holds the
# driver to the scheduler's rules. `make run`.
OPT ?= -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment,shift -fno-omit-frame-pointer
KMD ?= ../../drivers/maliwddm
WDK = ../displays4-host/wdk
CFLAGS = $(OPT) -std=gnu11 -w -ffunction-sections -D_KERNEL_MODE -DMW_NO_MEMCOUNT -I$(WDK) -I$(KMD) \
         -I$(KMD)/../../include -I$(KMD)/../g610probe
CUT = python3 ../kmd-fuzz/cut.py
HDR = $(wildcard $(KMD)/*.h $(KMD)/../malicsf/*.h $(WDK)/*.h ../kmd-fuzz/wdk/*.h)

csf-notify-host: worker.o test.o stub.o
	$(CC) $(OPT) -Wl,--gc-sections -o $@ $^

cmd.inc: $(KMD)/command.c
	$(CUT) $< type:MW_SYNC type:MW_DESK_ONE type:MW_CSF_PREEMPTED type:MW_PREEMPT NotifyCompleted FenceBefore \
	    FinishPreempt Synchronize HitchSubmitted SyncCsfSubmitted SyncDeskSubmitted CsfSubmit NotifyDeskCompleted \
	    FinishDeskPreempt SyncDeskCompleted SyncDeskPreempt SyncCsfCompleted CsfCompleted SyncCsfIdle \
	    SyncCsfPreempted CsfPreempted CsfIdle SyncCsfPreempt > $@.new
	mv $@.new $@

worker.o: worker.c $(KMD)/csfgpu.c $(HDR)
	$(CC) $(CFLAGS) -c -o $@ worker.c
stub.o: stub.c $(HDR)
	$(CC) $(CFLAGS) -c -o $@ stub.c
test.o: test.c cmd.inc $(HDR)
	$(CC) $(CFLAGS) -c -o $@ test.c

run: csf-notify-host
	./csf-notify-host

clean:
	rm -f *.o *.inc *.inc.new csf-notify-host

.PHONY: run clean
