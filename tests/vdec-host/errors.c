/*
 * Pictures that fail (video/vdec.c vdec_result, vdec_get_reports): the fake
 * vdpu383.sys (fakekmd.c) lets chosen decodes fail.
 *
 *   queued         the calls of queued pictures return before they fail;
 *                  which one it was is told, in the DXVA status query's
 *                  order and once
 *   beside         a decoder whose pictures fail does not touch another's
 *   at-once        a picture that is not queued fails its call
 *   in-a-row       three failures: the decoder's state is reset, once, the
 *                  driver is asked to wait less, and the stream decodes
 *                  again from its next key picture
 *   taken-back     a queued picture whose texture is taken back and never
 *                  given again fails; the queue goes on
 *   mixture        N rounds: a stream with changed bytes, missing pictures
 *                  and failing decodes beside a good one, all four codecs'
 *                  way into the backend; the good one stays exact
 *
 *   vdec-errors H264-STREAM VP9-STREAM [--runs N]
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../tools/windows/vdectest/h264parse.h"
#include "../../tools/windows/vdectest/vp9parse.h"
#include "../../video/vdec.h"
#include "fakekmd.h"

#define MAX_PICS 64
#define SLICES   20
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d (%s): %s\n", __FILE__, __LINE__, step, #c); failures++; } } while (0)

typedef struct Pic {
    V383_DXVA_PicParams_H264 h264;
    V383_DXVA_Qmatrix_H264 qm;
    V383_DXVA_PicParams_VP9 vp9;
    uint8_t *data;
    unsigned len;
} Pic;

typedef struct Clip {
    Pic pics[MAX_PICS];
    unsigned n, w, h;
} Clip;

typedef struct Stream {
    vdec *dec;
    uint8_t *mem;
    uint64_t token;
    unsigned stride, rows, pages;
    size_t layer;
} Stream;

static Clip clip[2];                    /* H.264, VP9 */
static unsigned failures, exports_given;
static int give_again;                  /* refresh: a new export */
static fk_process proc = { 100, 1 };
static const char *volatile step = "start";
static uint64_t rng = 0x9E3779B97F4A7C15ull;

static uint32_t rnd(uint32_t n)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return n ? (uint32_t)((rng >> 16) % n) : 0;
}

static void stuck(int sig)
{
    static const char a[] = "FAIL: stuck in step ";
    const char *s = step;

    (void)sig;
    (void)!write(1, a, sizeof(a) - 1);
    (void)!write(1, s, strlen(s));
    (void)!write(1, "\n", 1);
    _exit(1);
}

static Pic *keep(Clip *c, const uint8_t *data, size_t len)
{
    Pic *p;

    if (c->n == MAX_PICS)
        return NULL;
    p = &c->pics[c->n++];
    p->len = (unsigned)len;
    p->data = malloc(len);
    memcpy(p->data, data, len);
    return p;
}

static int h264_cb(void *ctx, const H264Picture *q)
{
    Pic *p = keep(ctx, q->stream, q->stream_len);

    if (p) {
        p->h264 = q->pp;
        p->qm = q->qm;
    }
    ((Clip *)ctx)->w = q->width;
    ((Clip *)ctx)->h = q->height;
    return 0;
}

static int vp9_cb(void *ctx, const Vp9Picture *q)
{
    Pic *p = keep(ctx, q->data, q->len);

    if (p)
        p->vp9 = q->pp;
    return 0;
}

static void h264_out(void *ctx, int slot, unsigned index, int poc)
{
    (void)ctx; (void)slot; (void)index; (void)poc;
}

static void vp9_out(void *ctx, int slot, unsigned w, unsigned h, unsigned index, int existing)
{
    (void)ctx; (void)slot; (void)w; (void)h; (void)index; (void)existing;
}

static uint64_t refresh(void *ctx, unsigned *pages)
{
    Stream *s = ctx;

    exports_given++;
    if (!give_again)
        return 0;
    s->token = fk_export(&proc, s->pages, s->mem);
    *pages = s->pages;
    return s->token;
}

static Stream *stream_new(vdec_codec codec)
{
    const Clip *c = &clip[codec == VDEC_CODEC_VP9];
    Stream *s = calloc(1, sizeof(*s));
    char err[160] = "";

    s->stride = (c->w + 63) & ~63u;
    s->rows = (c->h + 63) & ~63u;
    s->layer = ((size_t)s->stride * s->rows * 3 / 2 + 4095) & ~(size_t)4095;
    s->pages = (unsigned)(s->layer * SLICES / 4096);
    s->mem = calloc(SLICES, s->layer);
    s->token = fk_export(&proc, s->pages, s->mem);
    s->dec = vdec_create(codec, c->w, c->h, NULL, err, sizeof(err));
    CHECK(s->dec != NULL);
    return s;
}

static void stream_free(Stream *s)
{
    vdec_destroy(s->dec);
    vdec_forget(s->token);
    fk_gone(s->token);
    free(s->mem);
    free(s);
}

static int decode(Stream *s, const Pic *p, unsigned status, vdec_picture *out)
{
    int vp9 = vdec_get_codec(s->dec) == VDEC_CODEC_VP9;
    unsigned idx = vp9 ? V383_PIC_INDEX(p->vp9.CurrPic) : V383_PIC_INDEX(p->h264.CurrPic);
    char err[160] = "";
    vdec_target g;

    memset(&g, 0, sizeof(g));
    memset(out, 0, sizeof(*out));
    g.token = s->token;
    g.pages = s->pages;
    g.offset = (idx % SLICES) * s->layer;
    g.stride = s->stride;
    g.luma_rows = s->rows;
    g.fake_map = s->mem;
    g.refresh = refresh;
    g.refresh_ctx = s;
    vdec_set_target(s->dec, &g);
    if (vp9) {
        V383_DXVA_PicParams_VP9 pp = p->vp9;
        pp.StatusReportFeedbackNumber = status;
        return vdec_vp9_decode(s->dec, &pp, p->data, p->len, out, err, sizeof(err));
    } else {
        V383_DXVA_PicParams_H264 pp = p->h264;
        pp.StatusReportFeedbackNumber = status;
        return vdec_h264_decode(s->dec, &pp, &p->qm, p->data, p->len, out, err, sizeof(err));
    }
}

/* The good stream's next picture, and that it is what it should be. */
static void good(Stream *s, unsigned *n)
{
    const Clip *c = &clip[vdec_get_codec(s->dec) == VDEC_CODEC_VP9];
    const Pic *p = &c->pics[*n % c->n];
    unsigned idx = c == &clip[1] ? V383_PIC_INDEX(p->vp9.CurrPic) : V383_PIC_INDEX(p->h264.CurrPic);
    unsigned status = 1 + (*n)++ % 200;
    const uint8_t *m = s->mem + idx * s->layer;
    vdec_picture out;
    size_t i;

    CHECK(decode(s, p, status, &out) == 0 && out.in_target);
    vdec_sync_texture(s->token, idx * s->layer, s->layer, 0);
    CHECK(vdec_result(s->dec, out.number) == VDEC_DECODED);
    for (i = 0; i < (size_t)s->stride * s->rows; i++)
        if (m[i] != vdec_fake_luma(status))
            break;
    CHECK(i == (size_t)s->stride * s->rows);
}

static int load(const char *h264, const char *vp9)
{
    static uint8_t data[1 << 20];
    H264Parser *p = calloc(1, sizeof(*p));
    Vp9Parser *q = calloc(1, sizeof(*q));
    FILE *f;
    size_t n;
    int rc;

    if (!(f = fopen(h264, "rb")))
        return -1;
    n = fread(data, 1, sizeof(data), f);
    fclose(f);
    h264_init(p, h264_out, NULL);
    rc = h264_run(p, data, n, 0, h264_cb, &clip[0]);
    h264_free(p);
    free(p);
    if (rc || !(f = fopen(vp9, "rb")))
        return -1;
    n = fread(data, 1, sizeof(data), f);
    fclose(f);
    vp9_init(q, vp9_out, NULL);
    q->dxva_only = 1;
    rc = vp9_run(q, data, n, 0, vp9_cb, &clip[1]);
    clip[1].w = q->max_width;
    clip[1].h = q->max_height;
    free(q);
    return rc || clip[0].n < 8 || clip[1].n < 8 ? -1 : 0;
}

int main(int argc, char **argv)
{
    unsigned runs = argc > 4 && !strcmp(argv[3], "--runs") ? (unsigned)atoi(argv[4]) : 500, i, k, n, before, gn = 0;
    static vdec_report r[600];
    Stream *a, *b;
    vdec_picture out;
    vdec_stats st;
    fk_counters fk;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3 || load(argv[1], argv[2])) {
        printf("no pictures\n");
        return 1;
    }
    signal(SIGALRM, stuck);
    alarm(120);
    setenv("D3D10UMD_VDEC_FAKE", "1", 1);
    setenv("D3D10UMD_VDEC_ASYNC", "1", 1);
    vdec_set_escape(fk_escape, &proc);
    CHECK(vdec_available());

    step = "queued";
    a = stream_new(VDEC_CODEC_H264);
    before = vdec_error_count();
    fk_fail(a->token, 1, 1, VDPU383_RUN_HW_ERROR);
    for (i = 0; i < 4; i++) {
        CHECK(decode(a, &clip[0].pics[i], 100 + i, &out) == 0);
        CHECK(out.number == i + 1);
    }
    vdec_sync();
    for (i = 0; i < 4; i++)
        CHECK(vdec_result(a->dec, i + 1) == (i == 1 ? VDEC_FAILED : VDEC_DECODED));
    CHECK(vdec_result(a->dec, 5) == VDEC_UNKNOWN && vdec_result(a->dec, 0) == VDEC_UNKNOWN);
    CHECK(vdec_error_count() == before + 1);
    n = vdec_get_reports(a->dec, r, 600);
    CHECK(n == 4);
    for (i = 0; i < n; i++)
        CHECK(r[i].number == 4 - i && r[i].feedback == 103 - i &&
              r[i].index == V383_PIC_INDEX(clip[0].pics[3 - i].h264.CurrPic) &&
              r[i].result == (i == 2 ? VDEC_FAILED : VDEC_DECODED));
    CHECK(vdec_get_reports(a->dec, r, 600) == 0);

    step = "not done yet";              /* the query does not wait */
    fk_hold(a->token, 1);
    CHECK(decode(a, &clip[0].pics[4], 104, &out) == 0 && decode(a, &clip[0].pics[5], 105, &out) == 0);
    vdec_sync_texture(a->token, V383_PIC_INDEX(clip[0].pics[4].h264.CurrPic) * a->layer, a->layer, 0);
    CHECK(vdec_get_reports(a->dec, r, 600) == 1 && r[0].feedback == 104);
    CHECK(vdec_get_reports(a->dec, r, 600) == 0);
    fk_release();
    vdec_sync();
    CHECK(vdec_get_reports(a->dec, r, 600) == 1 && r[0].feedback == 105);
    /* more than are kept, and room for two */
    for (i = 0; i < 700; i++)
        CHECK(decode(a, &clip[0].pics[i % clip[0].n], i, &out) == 0);
    vdec_sync();
    n = vdec_get_reports(a->dec, r, 600);
    CHECK(n >= 500 && n <= 512 && r[0].feedback == 699 && r[n - 1].feedback == 700 - n);
    decode(a, &clip[0].pics[0], 1, &out);
    decode(a, &clip[0].pics[1], 2, &out);
    decode(a, &clip[0].pics[2], 3, &out);
    vdec_sync();
    CHECK(vdec_get_reports(a->dec, r, 2) == 2 && r[0].feedback == 3 && r[1].feedback == 2);
    CHECK(vdec_get_reports(a->dec, r, 2) == 0);

    step = "beside";
    b = stream_new(VDEC_CODEC_H264);
    fk_fail(a->token, 0, 1000000, VDPU383_RUN_TIMEOUT);
    for (i = 0; i < 24; i++) {
        CHECK(decode(a, &clip[0].pics[i % clip[0].n], i, &out) == 0);
        good(b, &gn);
        vdec_sync();
        CHECK(vdec_result(a->dec, out.number) == VDEC_FAILED);
    }
    fk_fail(0, 0, 0, 0);
    vdec_get_stats(&st);
    CHECK(st.resets >= 7);
    stream_free(a);

    step = "at-once";
    a = stream_new(VDEC_CODEC_VP9);     /* never queued */
    before = vdec_error_count();
    CHECK(decode(a, &clip[1].pics[0], 1, &out) == 0);
    fk_fail(a->token, 0, 1, VDPU383_RUN_MMU_FAULT);
    CHECK(decode(a, &clip[1].pics[1], 2, &out) == -1);
    CHECK(vdec_error_count() == before + 1 && vdec_result(a->dec, 2) == VDEC_FAILED);
    CHECK(vdec_get_reports(a->dec, r, 600) == 2 && r[0].result == VDEC_FAILED && r[0].feedback == 2 &&
          r[1].result == VDEC_DECODED);

    step = "in-a-row";
    vdec_get_stats(&st);
    n = st.resets;
    CHECK(decode(a, &clip[1].pics[0], 1, &out) == 0);
    CHECK(decode(a, &clip[1].pics[0], 1, &out) == 0);
    fk_get(&fk);
    CHECK(fk.last_timeout_ms == 2000);
    fk_fail(a->token, 0, 3, VDPU383_RUN_HW_ERROR);
    for (i = 1; i < 4; i++) {
        CHECK(decode(a, &clip[1].pics[i], 1 + i, &out) == -1);
        fk_get(&fk);
        CHECK(fk.last_timeout_ms == (i == 1 ? 2000u : 250u));
    }
    vdec_get_stats(&st);
    CHECK(st.resets == n);              /* with the next picture */
    k = 0;
    for (i = 0; i < clip[1].n; i++)
        good(a, &k);
    fk_get(&fk);
    CHECK(fk.last_timeout_ms == 2000);
    vdec_get_stats(&st);
    CHECK(st.resets == n + 1);
    stream_free(a);

    step = "taken-back";
    a = stream_new(VDEC_CODEC_H264);
    CHECK(decode(a, &clip[0].pics[0], 1, &out) == 0);
    vdec_sync();
    before = vdec_error_count();
    fk_gone(a->token);                  /* and the display driver exports it no more */
    CHECK(decode(a, &clip[0].pics[1], 2, &out) == 0);
    k = out.number;
    vdec_sync();
    CHECK(vdec_result(a->dec, k) == VDEC_FAILED && vdec_error_count() == before + 1);
    CHECK(exports_given >= 1);
    good(b, &gn);
    give_again = 1;                     /* now it does */
    CHECK(decode(a, &clip[0].pics[0], 3, &out) == 0);
    vdec_sync();
    CHECK(vdec_result(a->dec, out.number) == VDEC_DECODED);
    stream_free(a);

    step = "mixture";
    alarm(300);
    before = vdec_error_count();
    for (i = 0; i < runs; i++) {
        vdec_codec c = rnd(2) ? VDEC_CODEC_H264 : VDEC_CODEC_VP9;
        const Clip *cl = &clip[c == VDEC_CODEC_VP9];

        a = stream_new(c);
        for (k = 0; k < 12; k++) {
            Pic p = cl->pics[rnd(8) ? k % cl->n : rnd(cl->n)];
            unsigned m, at;

            p.data = malloc(p.len + 1);
            memcpy(p.data, cl->pics[k % cl->n].data, p.len < cl->pics[k % cl->n].len ? p.len : cl->pics[k % cl->n].len);
            for (m = rnd(6); m; m--)
                p.data[rnd(p.len)] = (uint8_t)rnd(256);
            at = rnd(p.len);
            if (!rnd(6) && p.len - at > 32)
                memmove(p.data + at, p.data + at + 16, p.len - at - 16);        /* bytes missing */
            if (!rnd(6))
                p.len = 1 + rnd(p.len);                                         /* the end missing */
            if (!rnd(4))
                fk_fail(a->token, 0, 1 + rnd(5), VDPU383_RUN_TIMEOUT + rnd(2));
            (void)decode(a, &p, k, &out);
            free(p.data);
            good(b, &gn);
        }
        vdec_sync();
        stream_free(a);
    }
    fk_fail(0, 0, 0, 0);
    vdec_get_stats(&st);
    fk_get(&fk);
    printf("errors: %u broken streams beside a good one of %u pictures; %u pictures failed, %u decoder states "
           "reset, %u failures\n", runs, gn, vdec_error_count() - before, st.resets, failures);
    CHECK(vdec_error_count() > before);
    stream_free(b);
    for (i = 0; i < 2; i++)
        for (k = 0; k < clip[i].n; k++)
            free(clip[i].pics[k].data);
    return failures ? 1 : 0;
}
