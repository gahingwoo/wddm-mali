# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's compressed scan-out arithmetic (drivers/maliwddm/afbc_calc.h) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror

afbc-host: test.c ../../drivers/maliwddm/afbc_calc.h ../../include/maliwddm_abi.h ../../drivers/maliwddm/vop2x_calc.h ../../drivers/maliwddm/rk3588_hdmi_calc.h ../../drivers/maliwddm/dual_calc.h ../../drivers/maliwddm/hdmi_calc.h
	$(CC) $(CFLAGS) -o $@ test.c

run: afbc-host
	./afbc-host

clean:
	rm -f afbc-host
