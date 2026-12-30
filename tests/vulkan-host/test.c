/* vulkan_calc.h: Vulkan on or off for each way the setting can be.
 * SPDX-License-Identifier: GPL-2.0-only */
#include <stdio.h>

#include "../../drivers/maliwddm/vulkan_calc.h"

#define UNSET (-1L)

int main(void)
{
    static const struct {
        const char *what;
        int rk3588;
        long set;                       /* the registry, or UNSET */
        unsigned long want;
    } t[] = {
        { "RK3588, nothing set",       1, UNSET, 1 },
        { "RK3588, switched off",      1, 0,     0 },
        { "RK3588, set to 1 by hand",  1, 1,     1 },
        { "RK3588, any other value",   1, 7,     1 },
        { "other chips, nothing set",  0, UNSET, 0 },
        { "other chips, 0",            0, 0,     0 },
        { "other chips, 1",            0, 1,     0 },
    };
    int bad = 0;

    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        /* As command.c does it. */
        unsigned long s = t[i].set == UNSET ? MwVulkanDefault(t[i].rk3588) : (unsigned long)t[i].set;
        unsigned long got = MwVulkanOn(t[i].rk3588, s);

        printf("%s %s: %lu\n", got == t[i].want ? "ok   " : "WRONG", t[i].what, got);
        bad += got != t[i].want;
    }
    return bad != 0;
}
