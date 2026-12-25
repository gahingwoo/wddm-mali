# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's segment size (drivers/maliwddm/segment_calc.h) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror

segment-host: test.c ../../drivers/maliwddm/segment_calc.h
	$(CC) $(CFLAGS) -o $@ test.c

run: segment-host
	./segment-host

clean:
	rm -f segment-host
