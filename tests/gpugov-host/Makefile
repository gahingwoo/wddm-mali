# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's GPU clock governor on replayed load (drivers/maliwddm/gpugov_calc.h) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror

gpugov-host: test.c ../../drivers/maliwddm/r88dvfs_calc.h ../../drivers/maliwddm/gpugov_calc.h ../../drivers/maliwddm/gpuclk_calc.h
	$(CC) $(CFLAGS) -o $@ test.c

run: gpugov-host
	./gpugov-host

clean:
	rm -f gpugov-host
