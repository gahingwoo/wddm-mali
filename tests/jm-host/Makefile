# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's job queue and page tables for the Mali-G52 on the simulated G52
# of tests/malikm-host and a pretend dxgkrnl: devices, contexts, allocations
# that open, map, move and close, submissions, faults, TDRs, with an address
# space for each process (G52ProcessAs) and without. `make run`.
OPT ?= -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment,shift -fno-omit-frame-pointer
KMD = ../../drivers/maliwddm
COMMON = ../../drivers/common
SIM = ../malikm-host
CFLAGS = $(OPT) -std=gnu11 -w -Werror=implicit-function-declaration -D_KERNEL_MODE -I../../include
DRV = $(CFLAGS) -DMW_NO_MEMCOUNT -I../displays4-host/wdk -I$(KMD) -I../../drivers/g610probe
CUT = python3 ../kmd-fuzz/cut.py
GPU = sim.o mock.o maligpu.o malispace.o malisoc.o

jm-host: test.o $(GPU)
	$(CC) $(CFLAGS) -o $@ $^ -lpthread
sim.o mock.o: %.o: $(SIM)/%.c $(SIM)/sim.h $(SIM)/mock/ntddk.h
	$(CC) $(CFLAGS) -I$(SIM)/mock -c -o $@ $<
maligpu.o malispace.o malisoc.o: %.o: $(COMMON)/%.c $(wildcard $(COMMON)/*.h) $(SIM)/mock/ntddk.h
	$(CC) $(CFLAGS) -I$(SIM)/mock -c -o $@ $<
test.o: test.c drv.inc $(wildcard $(KMD)/*.h $(COMMON)/*.h ../displays4-host/wdk/*.h ../kmd-fuzz/wdk/*.h)
	$(CC) $(DRV) -c -o $@ $<
drv.inc: $(KMD)/command.c $(KMD)/memory.c ../kmd-fuzz/cut.py
	$(CUT) $(KMD)/command.c '#defines' type:MW_SYNC type:MW_SPACE_SYNC type:MW_SPACE_DROP Bucket Sample JobEnded \
	    Synchronize SyncSpaceCall SpaceSync MwSpacesStart MwSpacesStop MwDeviceSpace SpaceJoin SyncSpaceDrop SpaceLeave \
	    MwCreateDevice MwDestroyDevice MwCreateContext MwDestroyContext MwAllocLive MwAllocDead MwAllocPinLive \
	    MwAllocUnpin NotifyCompleted FenceBefore FinishPreempt GpuGone GpuThere Kick MaybeStop Reap MwJobInterrupt HitchSubmitted \
	    SyncSubmit SyncPoll SyncReset \
	    SyncPowerDown type:MW_PW_UP SyncPowerUp MwJmPowerDown MwJmPowerUp > $@.new
	$(CUT) $(KMD)/memory.c '#defines' NewAllocation FreeAllocation SpaceOpen MwOpenAllocation MwCloseAllocation \
	    PagesGone BuildPaging1x >> $@.new
	mv $@.new $@

run: jm-host
	./jm-host

clean:
	rm -f *.o drv.inc drv.inc.new jm-host

.PHONY: run clean
