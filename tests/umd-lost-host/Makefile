# SPDX-License-Identifier: GPL-2.0-only
# The Mali UMD's kernel side (win32-compat/malikm_drm.c) when the adapter
# goes away: every kernel call of a program fails in turn. See test.c.
# `make run UAPI=dir` where dir/drm-uapi holds Mesa's drm.h, drm_mode.h,
# panfrost_drm.h and panthor_drm.h (include/ of a Mesa checkout).
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare \
          -Wno-missing-field-initializers -Wno-unused-variable
UAPI ?= mesa/include
SHIM ?= ../../win32-compat

umd-lost-host: test.c mock/*.h mock/util/*.h $(SHIM)/*.c $(SHIM)/*.h ../../include/*.h
	$(CC) $(CFLAGS) -Imock -iquote $(SHIM) -I../../include -I$(UAPI) -o $@ test.c

run: umd-lost-host
	ASAN_OPTIONS=detect_leaks=0 ./umd-lost-host

clean:
	rm -f umd-lost-host
