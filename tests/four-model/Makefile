# SPDX-License-Identifier: GPL-2.0-only
# The RK3588 VOP2 register model (vop2_model.h) and its tests, with the driver's own arithmetic. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror
D = ../../drivers/maliwddm

four-model: test.c vop2_model.h $(D)/rk3588_dp_calc.h $(D)/rk3588_hdmi_calc.h $(D)/dp_calc.h $(D)/dual_calc.h $(D)/hdmi_calc.h
	$(CC) $(CFLAGS) -o $@ test.c

run: four-model
	./four-model

clean:
	rm -f four-model
