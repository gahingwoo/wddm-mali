# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's queue for a job-manager Mali (command.c), its own functions cut
# out by cut.py, over a GPU that comes up after a reset or does not. `make run`.
CFLAGS = -O1 -g -fsanitize=address,undefined -fno-sanitize=alignment -std=gnu11 -w -D_KERNEL_MODE \
	 -DMW_NO_MEMCOUNT -I../displays4-host/wdk -I../../include -I../../drivers/g610probe
KMD = ../../drivers/maliwddm
FUNCS = type:MW_SYNC type:MW_PREEMPT Bucket Sample JobEnded NotifyCompleted FenceBefore FinishPreempt \
	$(shell grep -q '^static void GpuGone' $(KMD)/command.c && echo GpuGone GpuThere) Kick MaybeStop Reap \
	SyncSubmit SyncPoll SyncPreempt SyncReset

run: jobqueue-host
	./jobqueue-host
queue.inc: Makefile ../kmd-fuzz/cut.py $(KMD)/command.c $(KMD)/adapter.c
	python3 ../kmd-fuzz/cut.py $(KMD)/command.c '#defines' $(FUNCS) > $@.new
	python3 ../kmd-fuzz/cut.py $(KMD)/adapter.c GpuStopNow SyncGpuStop >> $@.new
	mv $@.new $@
jobqueue-host: test.c queue.inc $(wildcard $(KMD)/*.h ../kmd-fuzz/wdk/*.h)
	$(CC) $(CFLAGS) -o $@ test.c
clean:
	rm -f jobqueue-host queue.inc queue.inc.new
.PHONY: run clean
