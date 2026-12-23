# SPDX-License-Identifier: GPL-2.0-only
# maliwddm's escapes write only what the caller sent (gen.py). `make run`.
DRV = ../../drivers/maliwddm

run: check.c
	$(CC) -std=gnu11 -Wall -Werror -I../../include -o escape-host check.c
	./escape-host

check.c: gen.py $(wildcard $(DRV)/*.c)
	python3 gen.py $(DRV) > $@ || { rm -f $@; exit 1; }

clean:
	rm -f check.c escape-host
