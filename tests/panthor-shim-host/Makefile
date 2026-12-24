# SPDX-License-Identifier: GPL-2.0-only
# The Panthor shim (win32-compat/malikm_panthor.c, its maliwddm side) on
# maliwddm's CSF backend (drivers/malicsf/csf_wddm.c) and the simulated G610:
# what panvk's CSF queue does, call by call.
# `make run FW=path/to/mali_csffw.bin UAPI=dir` where dir/drm-uapi holds
# Mesa's panthor_drm.h, panfrost_drm.h, drm.h and drm_mode.h (include/ of a
# Mesa checkout).
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Wno-unused-parameter
G610 = ../g610-host
DRV = ../../drivers/g610probe
CSF = ../../drivers/malicsf
FW ?= mali_csffw.bin
UAPI ?= mesa/include
KFLAGS = $(CFLAGS) -Werror -D_KERNEL_MODE -I$(G610)/mock -I$(DRV) -I../../include

panthor-shim-host: test.c kmd.c kmd.h mock/windows.h ../../win32-compat/malikm_panthor.c $(G610)/kmd_os.c \
                   $(G610)/sim.c $(CSF)/*.c $(CSF)/*.h ../../include/*.h
	for f in kmd.c $(G610)/kmd_os.c $(G610)/sim.c $(CSF)/csf_core.c $(CSF)/csf_sched.c $(CSF)/csf_uapi.c \
	         $(CSF)/csf_wddm.c $(DRV)/g610_core.c $(DRV)/g610_m2.c; do \
	    $(CC) $(KFLAGS) -c -o k_$$(basename $$f .c).o $$f || exit 1; done
	$(CC) $(CFLAGS) -Wno-unused-function -Wno-sign-compare -Imock -I../../include -I$(UAPI) \
	    -o $@ test.c k_*.o

run: panthor-shim-host
	./panthor-shim-host $(FW)
	PROCESS_AS=1 ./panthor-shim-host $(FW)
	SKIP_STATE=1 ./panthor-shim-host $(FW)
	PROCESS_AS=1 SKIP_STATE=1 ./panthor-shim-host $(FW)

clean:
	rm -f panthor-shim-host k_*.o
