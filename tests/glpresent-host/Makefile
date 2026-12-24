CC ?= cc
CFLAGS ?= -O1 -g -Wall -Wextra -Werror -std=c11

test: test.c ../../win32-compat/wgl_present_pick.h
	$(CC) $(CFLAGS) -I../../win32-compat -o $@ test.c

run: test
	./test

clean:
	rm -f test

.PHONY: run clean
