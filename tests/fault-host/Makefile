# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's fault log decisions (drivers/maliwddm/csffault_calc.h) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror

fault-host: test.c ../../drivers/maliwddm/csffault_calc.h
	$(CC) $(CFLAGS) -o $@ test.c

run: fault-host
	./fault-host

clean:
	rm -f fault-host
