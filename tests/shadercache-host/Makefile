# SPDX-License-Identifier: GPL-2.0-only
# The shader cache on disk (win32-compat/mali_shader_cache.c) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -Wno-format-truncation -iquote ../../win32-compat

SRC = test.c ../../win32-compat/mali_shader_cache.c

shadercache-host: $(SRC) ../../win32-compat/mali_shader_cache.h
	$(CC) $(CFLAGS) -o $@ $(SRC)

run: shadercache-host
	./shadercache-host

clean:
	rm -f shadercache-host
