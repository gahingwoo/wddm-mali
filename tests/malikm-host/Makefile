# malikm on the host, against a mock WDK and a simulated G52. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-multichar \
          -D_KERNEL_MODE -Imock -I../../include -pthread
DRV = ../../drivers/malikm

COMMON = ../../drivers/common

malikm-host: test.c sim.c mock.c $(DRV)/gpu.c $(DRV)/uapi.c $(DRV)/malikm.h $(COMMON)/maligpu.c $(COMMON)/maligpu.h $(COMMON)/malisoc.c $(COMMON)/malisoc.h mock/ntddk.h sim.h
	$(CC) $(CFLAGS) -o $@ test.c sim.c mock.c $(DRV)/gpu.c $(DRV)/uapi.c $(COMMON)/maligpu.c $(COMMON)/malisoc.c

# An address space for each process, maliwddm's G52ProcessAs.
space-host: space.c sim.c mock.c $(COMMON)/malispace.c $(COMMON)/malispace.h $(COMMON)/maligpu.c $(COMMON)/maligpu.h $(COMMON)/malisoc.c mock/ntddk.h sim.h
	$(CC) $(CFLAGS) -o $@ space.c sim.c mock.c $(COMMON)/malispace.c $(COMMON)/maligpu.c $(COMMON)/malisoc.c

run: malikm-host space-host
	./malikm-host
	./space-host

clean:
	rm -f malikm-host space-host
