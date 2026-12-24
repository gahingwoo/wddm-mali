# SPDX-License-Identifier: GPL-2.0-only
# The RK3576 Cluster window choice for compressed scan-out
# (drivers/maliwddm/afbc76_calc.h) on the host. `make run`.
OPT ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS = $(OPT) -std=gnu11 -Wall -Wextra -I../../drivers/maliwddm

all: afbc76-host

afbc76-host: test.c ../../drivers/maliwddm/afbc76_calc.h
	$(CC) $(CFLAGS) -o $@ test.c

run: afbc76-host
	./afbc76-host

clean:
	rm -f afbc76-host

.PHONY: all run clean
