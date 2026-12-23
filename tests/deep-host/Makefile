# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's 10-bit output arithmetic (drivers/maliwddm/deep_calc.h) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror

deep-host: test.c ../../drivers/maliwddm/deep_calc.h ../../drivers/maliwddm/hdmi_calc.h
	$(CC) $(CFLAGS) -o $@ test.c

run: deep-host
	./deep-host

clean:
	rm -f deep-host
