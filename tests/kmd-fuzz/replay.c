// SPDX-License-Identifier: GPL-2.0
/*
 * fuzz.c without libFuzzer, for a compiler that has none: runs the files
 * given, or with `-runs=N [-seed=S] files...` changed copies of them. The
 * input in use is in ./replay-last when a run stops.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define MAX 4096
static uint8_t seeds[64][MAX];
static size_t sizes[64];
static uint64_t x = 88172645463325252ull;

static uint32_t rnd(uint32_t n)
{
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return (uint32_t)(x >> 16) % n;
}

static void run(const uint8_t *b, size_t n, int keep)
{
    uint8_t *p = malloc(n ? n : 1);

    if (keep) {
        FILE *f = fopen("replay-last", "wb");
        if (f) {
            fwrite(b, 1, n, f);
            fclose(f);
        }
    }
    if (!p)
        return;
    memcpy(p, b, n);
    alarm(20);                  /* a run that hangs ends too */
    LLVMFuzzerTestOneInput(p, n);
    free(p);
}

int main(int argc, char **argv)
{
    static const uint32_t words[] = { 0, 1, 2, 3, 7, 8, 16, 24, 32, 0xff, 4096, 65536, 0x20000, 0x200000,
                                      0x2000000, 0x7fffffff, 0x80000000u, 0xffffffffu };
    unsigned long runs = 0, i;
    int n = 0, a;

    for (a = 1; a < argc; a++) {
        FILE *f;
        if (sscanf(argv[a], "-runs=%lu", &runs) == 1)
            continue;
        if (sscanf(argv[a], "-seed=%lu", &i) == 1) {
            x ^= (uint64_t)i * 0x9E3779B97F4A7C15ull;
            continue;
        }
        if (n == 64 || !(f = fopen(argv[a], "rb")))
            continue;
        sizes[n] = fread(seeds[n], 1, MAX, f);
        fclose(f);
        run(seeds[n], sizes[n], 0);
        n++;
    }
    for (i = 0; n && i < runs; i++) {
        static uint8_t b[MAX];
        uint32_t s = rnd((uint32_t)n), k, m = 1 + rnd(8);
        size_t len = sizes[s];

        memcpy(b, seeds[s], len);
        for (k = 0; k < m && len > 8; k++) {
            uint32_t at = 1 + rnd((uint32_t)len - 5), w = words[rnd(sizeof(words) / sizeof(words[0]))];

            switch (rnd(5)) {
            case 0: b[at] = (uint8_t)rnd(256); break;
            case 1: b[at] ^= (uint8_t)(1u << rnd(8)); break;
            case 2: memcpy(b + at, &w, 4); break;
            case 3: {                   /* a piece again at the end */
                uint32_t c = 1 + rnd((uint32_t)len - at);
                if (len + c <= MAX) {
                    memmove(b + len, b + at, c);
                    len += c;
                }
                break;
            }
            default: b[at] = (uint8_t)rnd(16); break;
            }
        }
        run(b, len, 1);
    }
    remove("replay-last");
    printf("%d files, %lu changed copies: no fault\n", n, runs);
    return 0;
}
