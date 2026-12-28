/* SPDX-License-Identifier: GPL-2.0-only */
/* The smallest and largest index, against the loop it replaces. */
#include <stdio.h>
#include <stdlib.h>
#include "mali_minmax.inc"

#define PLAIN(T, NAME) \
static void NAME(const T *p, unsigned n, bool restart, uint32_t skip, unsigned *lo, unsigned *hi) \
{ \
    T a = (T)~(T)0, b = 0; \
    for (unsigned i = 0; i < n; i++) { \
        if (restart && p[i] == skip) \
            continue; \
        a = p[i] < a ? p[i] : a; \
        b = p[i] > b ? p[i] : b; \
    } \
    *lo = a; \
    *hi = b; \
}
PLAIN(uint16_t, plain16)
PLAIN(uint32_t, plain32)

int main(void)
{
    unsigned checks = 0, fails = 0, took = 0;
    static uint32_t raw[600];

    srand(1);
    for (unsigned t = 0; t < 200000; t++) {
        const unsigned n = (unsigned)rand() % 300, wide = t & 1, kind = (unsigned)rand() % 4;
        const bool restart = rand() & 1;
        const uint32_t skip = rand() % 8 == 0 ? (uint32_t)rand() : kind == 3 ? 7 : wide ? ~0u : 0xffffu;
        unsigned a = 1, b = 2, c = 1, d = 2;
        /* The exact size at the end of the array: a read past it is seen. */
        void *p = malloc(n * (wide ? 4 : 2) + 1);

        for (unsigned i = 0; i < n; i++) {
            raw[i] = kind == 0 ? skip : kind == 1 ? (uint32_t)rand() * 3u : kind == 2 ? 1000 + (uint32_t)rand() % 50 : (uint32_t)rand() % 16;
            if (rand() % 5 == 0)
                raw[i] = skip;
            if (wide)
                ((uint32_t *)p)[i] = raw[i];
            else
                ((uint16_t *)p)[i] = (uint16_t)raw[i];
        }
        if (wide ? mali_minmax_u32(p, n, restart, skip, &a, &b) : mali_minmax_u16(p, n, restart, skip, &a, &b)) {
            took++;
            if (wide)
                plain32(p, n, restart, skip, &c, &d);
            else
                plain16(p, n, restart, skip, &c, &d);
            checks++;
            if (a != c || b != d) {
                if (fails++ < 5)
                    printf("FAIL %u bit, %u indices, restart %d %x: %u..%u, want %u..%u\n", wide ? 32 : 16, n, restart,
                           skip, a, b, c, d);
            }
        } else if (a != 1 || b != 2) {
            fails++;
        }
        free(p);
    }
#if defined(__aarch64__)
    if (took < 100000)
        fails++;
#endif
    printf("minmax-host: %u checks, %u failed\n", checks, fails);
    return fails != 0;
}
