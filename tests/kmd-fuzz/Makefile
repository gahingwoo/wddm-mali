# SPDX-License-Identifier: GPL-2.0-only
# The checks at the kernel drivers' boundary with user mode, on the host.
# Three programs, each with a fuzzer's entry (NAME-fuzz, clang), the same
# without libFuzzer (NAME-replay, any compiler) and fixed tests (NAME-test):
#   kmd  malicsf's Panthor requests, maliwddm's CSF backend, the checks of
#        bounds.h and the video decoder's calls (fuzz.c)
#   jm   malikm's Panfrost requests (jm.c)
#   esc  every escape of maliwddm (esc.c, esc_csf.c)
#
#   make test          the fixed tests
#   make replay        the seeds and RUNS changed copies
#   make ci            libFuzzer, RUNS inputs for each (CC=clang)
#   make fuzz          libFuzzer for SECS seconds each (CC=clang): by hand,
#                      SECS=3600 or more
#   make corpus-files  writes the kmd seeds again
# Not pointer-overflow: an array of no elements may name any offset, and is
# never read. ASan sees every access.
SAN ?= -fsanitize=address,undefined -fno-sanitize=alignment,pointer-overflow -fno-sanitize-recover=undefined
OPT ?= -O1 -g -fno-omit-frame-pointer
COMMON = $(OPT) -std=gnu11 -D_KERNEL_MODE -I../../include $(SAN)
WARN = -Wall -Wextra -Werror -Wno-unused-parameter -Wno-missing-field-initializers
CFLAGS += $(COMMON) $(WARN) -I../g610-host/mock -I../../drivers/g610probe
# The driver's own files are held to MSVC's warnings, not to these.
JMFLAGS = $(COMMON) -w -I../malikm-host/mock
ESCFLAGS = $(COMMON) -w -DMW_NO_MEMCOUNT -Iwdk -I../../drivers/g610probe
CSF = ../../drivers/malicsf
KMD = ../../drivers/maliwddm
CORE = csf_core.o csf_sched.o csf_uapi.o csf_wddm.o g610_core.o g610_m2.o stub.o
HDRS = stub.h shape.h shape_csf.h esc.h $(wildcard $(CSF)/*.h $(KMD)/*.h ../../drivers/common/*.h \
       ../../drivers/malikm/*.h ../../include/*.h ../../video/*.h ../../video/vdpu383/*.h wdk/*.h)
SECS ?= 60
RUNS ?= 20000
LIBFUZZER = -fsanitize=fuzzer
LIMITS = -max_len=4096 -timeout=20 -rss_limit_mb=2048 -print_final_stats=1
vpath %.c $(CSF) ../../drivers/g610probe

all: test replay

# stub.c has the csf_init that needs no firmware.
csf_core.o: CFLAGS += -Dcsf_init=csf_init_firmware
%.o: %.c $(HDRS)
	$(CC) $(CFLAGS) $(FUZZ) -c -o $@ $<

kmd-test: test.o $(CORE)
	$(CC) $(CFLAGS) -o $@ $^
kmd-replay: replay.o fuzz.o $(CORE)
	$(CC) $(CFLAGS) -o $@ $^
kmd-fuzz: fuzz.o $(CORE)
	$(CC) $(CFLAGS) $(LIBFUZZER) -o $@ $^

# ---- jm: the job-manager driver ----
JM = uapi.jm.o gpu.jm.o maligpu.jm.o malisoc.jm.o
uapi.jm.o gpu.jm.o: %.jm.o: ../../drivers/malikm/%.c $(HDRS)
	$(CC) $(JMFLAGS) $(FUZZ) -c -o $@ $<
maligpu.jm.o malisoc.jm.o: %.jm.o: ../../drivers/common/%.c $(HDRS)
	$(CC) $(JMFLAGS) $(FUZZ) -c -o $@ $<
jm.jm.o: jm.c $(HDRS)
	$(CC) $(JMFLAGS) $(FUZZ) -c -o $@ $<
jm-test: jm.c $(JM)
	$(CC) $(JMFLAGS) -DJM_TEST -o $@ $^
jm-replay: replay.o jm.jm.o $(JM)
	$(CC) $(JMFLAGS) -o $@ $^
jm-fuzz: jm.jm.o $(JM)
	$(CC) $(JMFLAGS) $(LIBFUZZER) -o $@ $^

# ---- esc: the escapes ----
esc.inc: cut.py $(KMD)/adapter.c $(KMD)/command.c $(KMD)/memory.c $(KMD)/scanout.c $(KMD)/afbc.c
	python3 cut.py $(KMD)/adapter.c '#defines' TicksToUs GpuClk GpuInfo UmdFlags UmdReport ScanState Stats \
	    TempRead > $@.new
	python3 cut.py $(KMD)/command.c type:MW_PERF_SNAP SyncPerf MwPerfSnapshot >> $@.new
	python3 cut.py $(KMD)/memory.c MwEscapeMemory MwEscapeUmdMem MwEscapeAllocInfo >> $@.new
	python3 cut.py $(KMD)/scanout.c '#defines' W R Entry WaitStatus MwScanSet >> $@.new
	python3 cut.py $(KMD)/afbc.c SameWindow MwAfbcEscape >> $@.new
	python3 cut.py $(KMD)/adapter.c EscapePerf MwEscape >> $@.new
	mv $@.new $@
esc_csf.inc: cut.py $(KMD)/csfgpu.c
	python3 cut.py $(KMD)/csfgpu.c MwCsfEscape > $@.new
	mv $@.new $@
ESC = hitch.esc.o vdecexport.esc.o vdecproxy.esc.o esc_csf.esc.o
hitch.esc.o vdecexport.esc.o vdecproxy.esc.o: %.esc.o: $(KMD)/%.c $(HDRS)
	$(CC) $(ESCFLAGS) $(FUZZ) -c -o $@ $<
esc_csf.esc.o: esc_csf.c esc_csf.inc $(HDRS)
	$(CC) $(ESCFLAGS) $(FUZZ) -c -o $@ $<
esc.esc.o: esc.c esc.inc $(HDRS)
	$(CC) $(ESCFLAGS) $(FUZZ) -c -o $@ $<
esc-test: esc.c esc.inc $(ESC) $(CORE)
	$(CC) $(ESCFLAGS) -DESC_TEST -o $@ esc.c $(ESC) $(CORE)
esc-replay: replay.o esc.esc.o $(ESC) $(CORE)
	$(CC) $(ESCFLAGS) -o $@ $^
esc-fuzz: esc.esc.o $(ESC) $(CORE)
	$(CC) $(ESCFLAGS) $(LIBFUZZER) -o $@ $^

test: run-kmd-test run-jm-test run-esc-test
run-kmd-test run-jm-test run-esc-test: run-%: %
	./$<
replay: kmd-replay jm-replay esc-replay
	./kmd-replay -runs=$(RUNS) corpus/*
	./jm-replay -runs=$(RUNS) corpus-jm/*
	./esc-replay -runs=$(RUNS) corpus-esc/*
# Built apart: the objects carry libFuzzer's coverage.
fuzzers: clean
	$(MAKE) kmd-fuzz jm-fuzz esc-fuzz FUZZ=-fsanitize=fuzzer-no-link
	mkdir -p found found-jm found-esc
ci: fuzzers
	./kmd-fuzz -runs=$(RUNS) $(LIMITS) found corpus
	./jm-fuzz -runs=$(RUNS) $(LIMITS) found-jm corpus-jm
	./esc-fuzz -runs=$(RUNS) $(LIMITS) found-esc corpus-esc
fuzz: fuzzers
	./kmd-fuzz -max_total_time=$(SECS) $(LIMITS) found corpus
	./jm-fuzz -max_total_time=$(SECS) $(LIMITS) found-jm corpus-jm
	./esc-fuzz -max_total_time=$(SECS) $(LIMITS) found-esc corpus-esc
corpus-files: kmd-test
	./kmd-test corpus corpus

clean:
	rm -rf *.o *.inc *.inc.new kmd-test kmd-replay kmd-fuzz jm-test jm-replay jm-fuzz esc-test esc-replay esc-fuzz \
	    found found-jm found-esc replay-last

.PHONY: all test run-kmd-test run-jm-test run-esc-test replay fuzz fuzzers ci corpus-files clean
