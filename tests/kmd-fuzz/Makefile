# The checks at the kernel driver's boundary with user mode, on the host.
#   make test          one test per defect found (any compiler)
#   make replay        the corpus and RUNS changed copies (any compiler)
#   make fuzz          libFuzzer for SECS seconds (CC=clang)
#   make corpus-files  writes the seeds again
# Not pointer-overflow: an array of no elements may name any offset, and is
# never read. ASan sees every access.
SAN ?= -fsanitize=address,undefined -fno-sanitize=alignment,pointer-overflow -fno-sanitize-recover=undefined
CFLAGS ?= -O1 -g -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -D_KERNEL_MODE \
          -I../g610-host/mock -I../../drivers/g610probe -I../../include $(SAN)
CSF = ../../drivers/malicsf
CORE = csf_core.o csf_sched.o csf_uapi.o csf_wddm.o g610_core.o g610_m2.o stub.o
HDRS = stub.h $(wildcard $(CSF)/*.h ../../drivers/maliwddm/bounds.h ../../drivers/maliwddm/rotate.h \
       ../../include/*.h ../../video/*.h ../../video/vdpu383/*.h)
SECS ?= 60
RUNS ?= 20000
LIBFUZZER = -fsanitize=fuzzer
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

test: kmd-test
	./kmd-test
replay: kmd-replay
	./kmd-replay -runs=$(RUNS) corpus/*
# Built apart: the objects carry libFuzzer's coverage.
fuzz: clean
	$(MAKE) kmd-fuzz FUZZ=-fsanitize=fuzzer-no-link
	mkdir -p found
	./kmd-fuzz -max_total_time=$(SECS) -max_len=4096 -timeout=20 -rss_limit_mb=2048 -print_final_stats=1 found corpus
corpus-files: kmd-test
	./kmd-test corpus corpus

clean:
	rm -rf *.o kmd-test kmd-replay kmd-fuzz found replay-last

.PHONY: all test replay fuzz corpus-files clean
