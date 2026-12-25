# SPDX-License-Identifier: GPL-2.0
# The firmware's "GPU clock limit" as the driver takes it
# (drivers/maliwddm/gpufw_calc.h) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror

gpufw-host: test.c ../../drivers/maliwddm/gpufw_calc.h
	$(CC) $(CFLAGS) -o $@ test.c

run: gpufw-host
	./gpufw-host

clean:
	rm -f gpufw-host
