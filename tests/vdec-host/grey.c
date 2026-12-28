/*
 * vdec_large_tried (video/vdec.c): a decoder is not given to an application
 * for pictures above 4096x2304 before it has decoded one of that size.
 *
 *   vdec-grey ok           the decoder works: yes, asked once per size
 *   vdec-grey fail         every picture fails: no
 *   vdec-grey silent       it never answers (fails after the 2 s limit): no, within 3 s
 *   vdec-grey FILE.264     the picture as a stream of its own, for a player:
 *                          4512x3008, every sample 128
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../video/vdec.h"

static unsigned failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static uint8_t bits[64];
static unsigned at;

static void u(unsigned n, unsigned v)
{
    while (n--) {
        bits[at / 8] |= (uint8_t)((v >> n & 1) << (7 - at % 8));
        at++;
    }
}

static void ue(unsigned v)
{
    unsigned n = 0;

    while ((v + 1) >> (n + 1))
        n++;
    u(n, 0);
    u(n + 1, v + 1);
}

static size_t nal(uint8_t *o, uint8_t type)
{
    size_t n;

    u(1, 1);
    n = (at + 7) / 8;
    memcpy(o, "\0\0\1", 3);
    o[3] = type;
    memcpy(o + 4, bits, n);
    memset(bits, 0, sizeof(bits));
    at = 0;
    return n + 4;
}

/* the parameter sets vdec.c's picture parameters stand for, then the slice */
static size_t stream(uint8_t *o, size_t cap, unsigned w, unsigned h)
{
    size_t n;

    u(8, 100); u(8, 0); u(8, 60); ue(0);                    /* High, level 6.0 */
    ue(1); ue(0); ue(0); u(1, 0); u(1, 0);                  /* 4:2:0, 8 bit, no bypass, no matrices */
    ue(0); ue(2); ue(1); u(1, 0);                           /* frame_num 4 bits, order type 2, 1 reference */
    ue(w / 16 - 1); ue(h / 16 - 1); u(1, 1); u(1, 1); u(1, 0); u(1, 0);
    n = nal(o, 0x67);
    ue(0); ue(0); u(1, 0); u(1, 0); ue(0); ue(0); ue(0);    /* CAVLC */
    u(1, 0); u(2, 0); ue(0); ue(0); ue(0); u(1, 0); u(1, 0); u(1, 0);
    n += nal(o + n, 0x68);
    return n + vdec_grey_slice(w / 16 * (h / 16), o + n, (unsigned)(cap - n));
}

int main(int argc, char **argv)
{
    static uint8_t o[1 << 17];
    const char *mode = argc > 1 ? argv[1] : "ok";
    int ok = !strcmp(mode, "ok"), fail = !strcmp(mode, "fail"), silent = !strcmp(mode, "silent");
    struct timespec a, b;
    char err[160] = "";
    vdec_stats st;
    double s;

    if (!ok && !fail && !silent) {
        FILE *f = fopen(mode, "wb");
        size_t n = stream(o, sizeof(o), 4512, 3008);

        CHECK(f && fwrite(o, 1, n, f) == n && !fclose(f));
        return failures != 0;
    }
    setenv("D3D10UMD_VDEC_FAKE", "1", 1);
    if (!ok)
        setenv("D3D10UMD_VDEC_FAKE_FAIL", "1", 1);
    if (silent)
        setenv("D3D10UMD_VDEC_FAKE_DELAY_US", "2000000", 1);
    CHECK(vdec_available());
    CHECK(vdec_grey_slice(100, o, 100) == 0 && vdec_grey_slice(0, o, 100) == 0);
    /* what was always offered is not tried */
    CHECK(vdec_large_tried(VDEC_CODEC_H264, 4096, 2304, err, sizeof err) == 1);
    CHECK(vdec_large_tried(VDEC_CODEC_HEVC, 7680, 4320, err, sizeof err) == 1);
    vdec_get_stats(&st);
    CHECK(st.pictures + st.errors == 0);
    clock_gettime(CLOCK_MONOTONIC, &a);
    CHECK(vdec_large_tried(VDEC_CODEC_H264, 4500, 3000, err, sizeof err) == ok);
    clock_gettime(CLOCK_MONOTONIC, &b);
    s = (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9;
    printf("%s: %.0f ms %s\n", mode, s * 1000, err);
    CHECK(s < 3 && (ok || err[0]));
    if (silent)
        CHECK(s >= 2);
    /* the size rounded up to macroblocks is the same one: not tried again */
    CHECK(vdec_large_tried(VDEC_CODEC_H264, 4512, 3008, err, sizeof err) == ok);
    vdec_get_stats(&st);
    CHECK(st.pictures + st.errors == 1 && st.mem == 0);
    CHECK(vdec_large_tried(VDEC_CODEC_H264, 7680, 4320, err, sizeof err) == ok);
    printf("%s: %u failures\n", mode, failures);
    return failures != 0;
}
