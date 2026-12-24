/* umdfix_calc.h: what the UMD is told for each way the two settings can be.
 * SPDX-License-Identifier: GPL-2.0-only */
#include <stdio.h>

#include "../../drivers/maliwddm/umdfix_calc.h"

#define UNSET (-1L)

int main(void)
{
    static const struct {
        const char *what;
        int rk3588;
        long fixes, compute;            /* the registry, or UNSET */
        unsigned long want_fixes, want_compute;
    } t[] = {
        { "RK3588, nothing set",               1, UNSET, UNSET, 111, 1 },
        { "RK3588, the one value to go back",  1, 0,     UNSET, 0,   0 },
        { "RK3588, compute off by hand",       1, UNSET, 0,     7,   0 },
        { "RK3588, both by hand",              1, 0,     1,     0,   1 },
        { "RK3588, 11_0 for applications",     1, 127,   UNSET, 127, 1 },
        { "RK3588, corrections of 10_1 only",  1, 7,     UNSET, 7,   0 },
        { "RK3588, bits that are none",        1, 0x16F, UNSET, 111, 1 },
        { "other chips, nothing set",          0, UNSET, UNSET, 0,   0 },
        { "other chips, as on the test sheet", 0, 111,   1,     111, 1 },
        { "other chips, fixes without compute", 0, 111,  UNSET, 7,   0 },
        { "compute 2 is not 1",                1, 111,   2,     7,   0 },
    };
    int bad = 0;

    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        /* As adapter.c does it. */
        unsigned long f = t[i].fixes == UNSET ? MwUmdFixesDefault(t[i].rk3588) : (unsigned long)t[i].fixes;
        unsigned long c = t[i].compute == UNSET ? MwUmdComputeDefault(t[i].rk3588, f) : (unsigned long)t[i].compute;
        unsigned long got = MwUmdFixes(f, c), comp = c == 1 ? 1 : 0;
        int ok = got == t[i].want_fixes && comp == t[i].want_compute;

        printf("%s %s: fixes %lu, compute %lu\n", ok ? "ok   " : "WRONG", t[i].what, got, comp);
        bad += !ok;
    }
    if (MW_UMD_FIX_DEFAULT_RK3588 & 16) {
        puts("WRONG feature level 11_0 for applications is in the default");
        bad++;
    }
    static const struct { unsigned long set, want; } gl[] = {
        { 0, 0 }, { 31, 0x100 }, { 33, 0x200 }, { 40, 0x300 }, { 32, 0 }, { 46, 0 }, { 0x300, 0 },
    };
    for (unsigned i = 0; i < sizeof gl / sizeof gl[0]; i++) {
        unsigned long got = MwUmdGlFlags(gl[i].set);
        printf("%s UmdGlVersion %lu: 0x%lx\n", got == gl[i].want ? "ok   " : "WRONG", gl[i].set, got);
        bad += got != gl[i].want || (got & ~(unsigned long)MW_UMD_FLAG_GL_MASK) != 0;
    }
    return bad != 0;
}
