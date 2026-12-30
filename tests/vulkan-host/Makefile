# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's default for G610Vulkan (drivers/maliwddm/vulkan_calc.h) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror
INF = ../../drivers/maliwddm/maliwddm.inf

vulkan-host: test.c ../../drivers/maliwddm/vulkan_calc.h ../../include/maliwddm_abi.h
	$(CC) $(CFLAGS) -o $@ test.c

# An INF that wrote the value would undo a user's own at each update.
run: vulkan-host
	./vulkan-host
	! grep -v '^ *;' $(INF) | grep -n G610Vulkan

clean:
	rm -f vulkan-host
