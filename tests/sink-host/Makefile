# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's ELD and DDC/CI arithmetic (drivers/maliwddm/sink_calc.h) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror

sink-host: test.c ../../drivers/maliwddm/sink_calc.h ../../drivers/maliwddm/hdmi_calc.h
	$(CC) $(CFLAGS) -o $@ test.c

run: sink-host
	./sink-host

clean:
	rm -f sink-host
