/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * dwm.exe's textures for a swap chain in system memory, written whole one
 * after the other. Counted is what each frame costs besides the CPU's copy:
 * bytes the GPU compresses from a staging buffer. The sizes are those of
 * two dumps of Windows' setup.
 */
#include <stdio.h>
#include <string.h>
#include "pan_stream.inc"

static int checks, fails, old;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; \
    printf("FAIL line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

static unsigned threshold(uint64_t bytes, bool rt)
{
    return old ? 8 : pan_stream_threshold(bytes, rt, 8);
}

/* Frames that go through staging, as panfrost_should_linear_convert counts:
 * the overwrite that reaches the threshold keeps the staging buffer. */
static unsigned staged(unsigned w, unsigned h, bool rt, unsigned buffers, unsigned frames)
{
    unsigned updates[16] = {0}, n = 0;
    bool linear[16] = {0};

    for (unsigned f = 0; f < frames; f++) {
        unsigned b = f % buffers;
        if (linear[b])
            continue;
        if (++updates[b] >= threshold((uint64_t)w * h * 4, rt))
            linear[b] = true;
        else
            n++;
    }
    return n;
}

int main(int argc, char **argv)
{
    unsigned n;

    old = argc > 1 && !strcmp(argv[1], "old");
    n = staged(5760, 3840, false, 7, 66);
    CHECK(n == 0, "3840x2160 screen: %u of 66 frames compressed by the GPU", n);
    n = staged(2880, 1920, false, 7, 79);
    CHECK(n == 0, "1920x1080 screen: %u of 79", n);
    n = staged(5760, 3840, true, 7, 66);
    CHECK(n == 7, "as render targets: %u of 66", n);
    n = staged(1280, 720, false, 3, 60);
    CHECK(n == 3, "720p in 3 buffers: %u of 60", n);

    /* A picture written once stays compressed below 16 MiB. */
    CHECK(threshold(3840ull * 1080 * 4, false) > 1, "15.8 MiB");
    CHECK(threshold((16ull << 20) - 1, false) == 2 && threshold(16ull << 20, false) == 1, "16 MiB");
    CHECK(threshold(16ull << 20, true) == 2, "16 MiB render target");
    /* Icons, glyphs and the like: Mesa's number. */
    CHECK(threshold((1ull << 20) - 1, false) == 8 && threshold(1ull << 20, false) == 2, "1 MiB");
    printf("stream-host: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
