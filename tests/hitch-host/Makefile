# SPDX-License-Identifier: GPL-2.0-only
# The hitch recorder (include/maliwddm_hitch.h) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror -pthread

hitch-host: test.c ../../include/maliwddm_hitch.h ../../include/maliwddm_abi.h
	$(CC) $(CFLAGS) -I../../include -o $@ test.c

run: hitch-host
	./hitch-host

clean:
	rm -f hitch-host
