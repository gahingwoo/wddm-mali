# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's defaults for the Direct3D 11 corrections (drivers/maliwddm/umdfix_calc.h) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror

umdfix-host: test.c ../../drivers/maliwddm/umdfix_calc.h ../../include/maliwddm_abi.h
	$(CC) $(CFLAGS) -o $@ test.c

run: umdfix-host
	./umdfix-host

clean:
	rm -f umdfix-host
