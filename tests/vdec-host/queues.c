/*
 * Queued pictures (video/vdec.c "async"): who waits for whom. The fake
 * vdpu383.sys (fakekmd.c) holds the decodes of one texture back, and
 * everything that has no business with that texture has to go on:
 *
 *   other-decoder    a second decoder's pictures are decoded, waited for and
 *                    the decoder destroyed while the first one's are held
 *   other-slice      a wait for a slice nothing is queued for returns
 *   the-slice        a wait for a slice that is being decoded does not
 *                    return before it is
 *   references       a picture that is done and only referred to can be
 *                    read, but not written
 *   taken-over       a decoder given a slice another decoder is still
 *                    writing decodes after it
 *   forget           a texture is let go of only when nothing queued uses it
 *   shared           a wait for shared textures leaves the others alone
 *   threads          four decoders in four threads, every picture checked
 *                    after a wait for its slice alone
 *
 * A wait that should have returned and did not ends in the alarm: FAIL.
 *
 *   vdec-queues STREAM(H.264)
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../tools/windows/vdectest/h264parse.h"
#include "../../video/vdec.h"
#include "fakekmd.h"

#define MAX_PICS 64
#define SLICES   20
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d (%s): %s\n", __FILE__, __LINE__, step, #c); __atomic_fetch_add(&failures, 1, __ATOMIC_SEQ_CST); } } while (0)

typedef struct Pic {
    V383_DXVA_PicParams_H264 pp;
    V383_DXVA_Qmatrix_H264 qm;
    uint8_t *data;
    unsigned len;
} Pic;

/* a decoder and the texture array its pictures go into */
typedef struct Stream {
    vdec *dec;
    uint8_t *mem;
    uint64_t token;
    unsigned stride, rows, pages, next, tag;
    size_t layer;
} Stream;

static Pic pics[MAX_PICS];
static unsigned num_pics, width, height, failures;
static fk_process proc = { 100, 1 };
static const char *volatile step = "start";

static void stuck(int sig)
{
    static const char a[] = "FAIL: stuck in step ", b[] = "\n";
    const char *s = step;

    (void)sig;
    (void)!write(1, a, sizeof(a) - 1);
    (void)!write(1, s, strlen(s));
    (void)!write(1, b, 1);
    _exit(1);
}

static int record(void *ctx, const H264Picture *p)
{
    Pic *q = &pics[num_pics];

    (void)ctx;
    if (num_pics == MAX_PICS)
        return 0;
    q->pp = p->pp;
    q->qm = p->qm;
    q->len = (unsigned)p->stream_len;
    q->data = malloc(q->len);
    memcpy(q->data, p->stream, q->len);
    width = p->width;
    height = p->height;
    num_pics++;
    return 0;
}

static void drop_output(void *ctx, int slot, unsigned index, int poc)
{
    (void)ctx; (void)slot; (void)index; (void)poc;
}

static Stream *stream_new(unsigned tag)
{
    Stream *s = calloc(1, sizeof(*s));
    char err[160] = "";

    s->tag = tag;
    s->stride = (width + 63) & ~63u;
    s->rows = (height + 15) & ~15u;
    s->layer = ((size_t)s->stride * s->rows * 3 / 2 + 4095) & ~(size_t)4095;
    s->pages = (unsigned)(s->layer * SLICES / 4096);
    s->mem = calloc(SLICES, s->layer);
    s->token = fk_export(&proc, s->pages, s->mem);
    s->dec = vdec_create(VDEC_CODEC_H264, width, height, NULL, err, sizeof(err));
    if (!s->dec)
        printf("create: %s\n", err);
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

static unsigned status_of(const Stream *s, unsigned n)
{
    return s->tag + n % num_pics + 1;
}

/* The next picture into a slice of texture t (the surface index, unless
 * slice says otherwise); its slice. */
static unsigned decode_into(Stream *s, const Stream *t, int slice, unsigned shared)
{
    const Pic *p = &pics[s->next % num_pics];
    V383_DXVA_PicParams_H264 pp = p->pp;
    vdec_target g;
    vdec_picture out;
    char err[160] = "";
    unsigned idx = V383_PIC_INDEX(pp.CurrPic), sl = slice < 0 ? idx : (unsigned)slice;

    CHECK(idx < SLICES);
    pp.StatusReportFeedbackNumber = status_of(s, s->next);
    memset(&g, 0, sizeof(g));
    g.token = t->token;
    g.pages = t->pages;
    g.offset = sl * t->layer;
    g.stride = t->stride;
    g.luma_rows = t->rows;
    g.fake_map = t->mem;
    g.shared = shared;
    vdec_set_target(s->dec, &g);
    if (vdec_h264_decode(s->dec, &pp, &p->qm, p->data, p->len, &out, err, sizeof(err))) {
        printf("decode: %s\n", err);
        CHECK(!"decode");
    }
    CHECK(out.in_target);
    s->next++;
    return sl;
}

static unsigned decode(Stream *s)
{
    return decode_into(s, s, -1, 0);
}

static void sync_slice(const Stream *s, unsigned slice, int write)
{
    vdec_sync_texture(s->token, slice * s->layer, s->layer, write);
}

static int has(const Stream *s, unsigned slice, unsigned status)
{
    const uint8_t *p = s->mem + slice * s->layer;
    size_t i, n = (size_t)s->stride * s->rows;

    for (i = 0; i < n; i++)
        if (p[i] != vdec_fake_luma(status))
            return 0;
    return 1;
}

/* A wait on another thread: has it come back? */
typedef struct Waiter {
    pthread_t t;
    const Stream *s;
    unsigned slice;
    int write;                  /* 2: vdec_forget, 3: decode into it, 4: vdec_sync, 5: vdec_sync_shared */
    Stream *by;
    int back;
} Waiter;

static void *waiter(void *arg)
{
    Waiter *w = arg;

    switch (w->write) {
    case 2: vdec_forget(w->s->token); break;
    case 3: decode_into(w->by, w->s, (int)w->slice, 0); break;
    case 4: vdec_sync(); break;
    case 5: vdec_sync_shared(); break;
    default: sync_slice(w->s, w->slice, w->write); break;
    }
    __atomic_store_n(&w->back, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void waiter_start(Waiter *w, const Stream *s, unsigned slice, int write, Stream *by)
{
    memset(w, 0, sizeof(*w));
    w->s = s;
    w->slice = slice;
    w->write = write;
    w->by = by;
    CHECK(pthread_create(&w->t, NULL, waiter, w) == 0);
}

/* It must still be waiting now, and come back once the decodes go on. */
static void waiter_held(Waiter *w)
{
    usleep(50000);
    CHECK(__atomic_load_n(&w->back, __ATOMIC_SEQ_CST) == 0);
    fk_release();
    pthread_join(w->t, NULL);
}

static void *one_of_four(void *arg)
{
    Stream *s = arg;
    unsigned i, sl;

    for (i = 0; i < 8 * num_pics; i++) {
        sl = decode(s);
        sync_slice(s, sl, 0);
        CHECK(has(s, sl, status_of(s, i)));
    }
    return NULL;
}

int main(int argc, char **argv)
{
    static uint8_t file[1 << 20];
    H264Parser *p = calloc(1, sizeof(*p));
    FILE *f = fopen(argc > 1 ? argv[1] : "../data/testsrc-176x144-high.264", "rb");
    Stream *a, *b, *four[4];
    pthread_t th[4];
    vdec_stats st;
    Waiter w;
    unsigned sl, sl2, i;
    size_t n;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (!f || !p)
        return 1;
    n = fread(file, 1, sizeof(file), f);
    fclose(f);
    h264_init(p, drop_output, NULL);
    if (h264_run(p, file, n, 0, record, NULL) || num_pics < 6) {
        printf("no pictures: %s\n", p->err);
        return 1;
    }
    h264_free(p);
    free(p);

    signal(SIGALRM, stuck);
    alarm(20);
    setenv("D3D10UMD_VDEC_FAKE", "1", 1);
    setenv("D3D10UMD_VDEC_ASYNC", "1", 1);
    vdec_set_escape(fk_escape, &proc);
    CHECK(vdec_available());

    step = "other-decoder";
    a = stream_new(0x10);
    b = stream_new(0x60);
    fk_hold(a->token, 0);
    sl = decode(a);
    decode(a);
    for (i = 0; i < 6; i++) {
        sl2 = decode(b);
        sync_slice(b, sl2, 0);
        CHECK(has(b, sl2, status_of(b, i)));
    }
    stream_free(b);
    b = NULL;
    CHECK(!has(a, sl, status_of(a, 0)));

    step = "other-slice";
    sync_slice(a, SLICES - 1, 0);
    sync_slice(a, SLICES - 1, 1);

    step = "the-slice";
    waiter_start(&w, a, sl, 0, NULL);
    waiter_held(&w);
    CHECK(has(a, sl, status_of(a, 0)));
    vdec_sync();
    CHECK(!vdec_busy());

    step = "references";
    stream_free(a);
    a = stream_new(0x10);
    fk_hold(a->token, 1);               /* the key picture is decoded, the next one held */
    sl = decode(a);
    sl2 = decode(a);
    CHECK(sl != sl2);
    sync_slice(a, sl, 0);
    CHECK(has(a, sl, status_of(a, 0)));
    waiter_start(&w, a, sl, 1, NULL);
    waiter_held(&w);
    CHECK(has(a, sl2, status_of(a, 1)));

    step = "taken-over";
    vdec_sync();
    b = stream_new(0x60);
    fk_hold(a->token, 0);
    sl = decode(a);
    waiter_start(&w, a, sl, 3, b);      /* b decodes into the same slice */
    waiter_held(&w);
    vdec_sync();
    CHECK(has(a, sl, status_of(b, 0)));
    stream_free(b);

    step = "shared";
    b = stream_new(0x60);
    fk_hold(a->token, 0);
    decode(a);                          /* not shared */
    sl2 = decode_into(b, b, -1, 1);
    vdec_sync_shared();
    CHECK(has(b, sl2, status_of(b, 0)));
    decode_into(a, a, -1, 1);
    waiter_start(&w, a, 0, 5, NULL);
    waiter_held(&w);

    step = "all";
    vdec_sync();
    fk_hold(a->token, 0);
    decode(a);
    waiter_start(&w, a, 0, 4, NULL);
    waiter_held(&w);
    CHECK(!vdec_busy());

    step = "forget";
    fk_hold(a->token, 0);
    decode(a);
    waiter_start(&w, a, 0, 2, NULL);
    waiter_held(&w);
    vdec_get_stats(&st);
    CHECK(st.errors == 0);
    stream_free(a);
    stream_free(b);

    step = "threads";
    fk_set_run_delay_us(200);
    for (i = 0; i < 4; i++)
        four[i] = stream_new(0x40 * i);
    for (i = 0; i < 4; i++)
        CHECK(pthread_create(&th[i], NULL, one_of_four, four[i]) == 0);
    for (i = 0; i < 4; i++)
        pthread_join(th[i], NULL);
    for (i = 0; i < 4; i++)
        stream_free(four[i]);

    step = "statistics";
    vdec_get_stats(&st);
    CHECK(st.errors == 0 && st.pictures == st.async && st.waits > 0);
    CHECK(st.wait_us_max >= 50000 && vdec_wait_p99_us(&st) > 0 && vdec_wait_p99_us(&st) <= st.wait_us_max);
    printf("queues: %u pictures, %u waits, mean %u us, 99%% under %u us, longest %u us; %u failures\n", st.pictures,
           st.waits, st.waits ? (unsigned)(st.wait_us_total / st.waits) : 0, vdec_wait_p99_us(&st), st.wait_us_max,
           failures);
    for (i = 0; i < num_pics; i++)
        free(pics[i].data);
    return failures ? 1 : 0;
}
