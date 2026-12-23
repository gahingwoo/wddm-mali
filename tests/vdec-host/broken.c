/*
 * Broken streams for the UMD's video backend (video/vdec.c) and the
 * register builders: a web page chooses the bytes a browser hands to the
 * decoder, so no size, reference index, offset or tile count that comes
 * with a picture may reach a buffer or a register unchecked.
 *
 * The pictures of a good stream are recorded as the application hands them
 * over (DXVA parameters, matrix, tiles, bytes), then handed over again,
 * out of order (a seek), with values of the parameters, of the tile list
 * and of the bitstream replaced by edges and noise, cut short and mixed, to
 * two decoders at the same time. Every call goes through the fake KMD
 * (fakekmd.c), and what would reach the decoder is looked at first:
 *
 * - every address register is in a live buffer of the process (what
 *   vdpu383.sys checks: a refusal there is a frame lost for no reason);
 * - the picture, its chroma and the bitstream lie whole in the buffer they
 *   start in, so a decode cannot write over its neighbour;
 * - AV1 on the RK3588: every tile of the tile table is inside the stream.
 *
 * Built with ASan and UBSan, so the CPU side is checked by them. After all
 * of it an unbroken stream must still decode, in the decoder that was given
 * the broken ones.
 *
 *   vdec-broken STREAM [--runs N] [--seed N] [--ip 381|981] [--ten-bit]
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../tools/windows/vdectest/h264parse.h"
#include "../../tools/windows/vdectest/hevcparse.h"
#include "../../tools/windows/vdectest/vp9parse.h"
#include "../../tools/windows/vdectest/av1parse.h"
#include "../../video/vdec.h"
#include "../../video/vdpu383/lib/vdpu383_av1.h"
#include "../../video/vdpu383/lib/vdpu381_h264.h"
#include "../../video/vdpu383/lib/vpu981_av1_regs.h"
#include "fakekmd.h"

#define MAX_PICS    64
#define MAX_TILES   256
#define MAX_BUFS    1024

typedef union Params {
    V383_DXVA_PicParams_H264 h264;
    V383_DXVA_PicParams_HEVC hevc;
    V383_DXVA_PicParams_VP9 vp9;
    V383_DXVA_PicParams_AV1 av1;
} Params;

typedef union Matrix {
    V383_DXVA_Qmatrix_H264 h264;
    V383_DXVA_Qmatrix_HEVC hevc;
} Matrix;

typedef struct Picture {
    Params pp;
    Matrix qm;
    int have_qm;
    V383_DXVA_Tile_AV1 tiles[MAX_TILES];
    unsigned num_tiles;
    uint8_t *data;
    unsigned len;
} Picture;

static Picture pics[MAX_PICS];
static unsigned num_pics;
static unsigned codec, pp_size, ip = 383, max_w, max_h;
static vdec_options opts;
static fk_process proc = { 100, 1 };
static unsigned failures, runs_seen, refused, accepted;
static uint64_t rng = 0x9E3779B97F4A7C15ull;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static uint32_t rnd(uint32_t n)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return n ? (uint32_t)((rng >> 16) % n) : 0;
}

/* ------------------------------------------------ what the decoder gets */

static struct buf { unsigned dev, handle; uint32_t dma, size; uint8_t *cpu; } bufs[MAX_BUFS];

static struct buf *buf_of(unsigned dev, uint32_t a)
{
    unsigned i;

    for (i = 0; i < MAX_BUFS; i++)
        if (bufs[i].handle && bufs[i].dev == dev && a >= bufs[i].dma && a - bufs[i].dma < bufs[i].size)
            return &bufs[i];
    return NULL;
}

static int whole(unsigned dev, uint32_t a, uint64_t len, const char *what)
{
    const struct buf *b = buf_of(dev, a);

    if (b && (uint64_t)(a - b->dma) + len <= b->size)
        return 1;
    printf("FAIL %s: 0x%x + %llu bytes are not inside one buffer (%s)\n", what, a, (unsigned long long)len,
           b ? "runs past its end" : "in none");
    failures++;
    return 0;
}

static uint32_t rd32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void look_at_run(unsigned dev, const VDPU383_RUN_IN *in)
{
    unsigned i;

    runs_seen++;
    if (dev == 981) {
        const struct buf *t = buf_of(981, in->regs[AV1_TILE_BASE]);
        uint32_t strm = in->regs[AV1_INPUT_STREAM];
        uint32_t len = in->regs[6];

        whole(981, strm, 1, "AV1 stream");
        if (!t)
            return;
        for (i = 0; i < 128; i++) {
            const uint8_t *e = t->cpu + (in->regs[AV1_TILE_BASE] - t->dma) + 16 * i;
            uint32_t start = rd32(e + 8), end = rd32(e + 12);

            if (!e[0] && !e[4] && !end)
                break;
            CHECK(e[0] && e[4]);                /* a tile has superblocks */
            CHECK(end > start && end <= len);   /* and bytes, in the stream */
            if (end > start)
                whole(981, strm + start, end - start, "AV1 tile");
        }
        return;
    }
    if (ip == 381) {
        whole(0, in->regs[128], in->regs[V381_REG_STRM_LEN], "stream");
        CHECK(in->regs[V381_REG_STRM_LEN] != 0);
        whole(0, in->regs[130], in->regs[20] * 16ull * 3 / 2, "picture");
        if (codec == VDEC_CODEC_VP9)
            for (i = 0; i < 3; i++) {
                if (!(in->write_mask[(106 + 2 * i) / 32] & 1u << (106 + 2 * i) % 32) || !in->regs[106 + 2 * i])
                    continue;
                /* a reference is read as far as its size says: in rows of
                 * register 18, register 20 bytes in all */
                CHECK(in->regs[106 + 2 * i] * (opts.ten_bit ? 10ull : 8ull) <= in->regs[18] * 128ull);
                CHECK((uint64_t)in->regs[107 + 2 * i] * in->regs[18] <= in->regs[20]);
                whole(0, in->regs[164 + i], in->regs[20] * 16ull * 3 / 2, "reference");
            }
        else
            for (i = 0; i < 16; i++)
                whole(0, in->regs[164 + i], in->regs[20] * 16ull * 3 / 2, "reference");
    } else {
        whole(0, in->regs[128], in->regs[66], "stream");
        CHECK(in->regs[66] != 0);
        whole(0, in->regs[168], in->regs[70] * 16ull * 3 / 2, "picture");
        for (i = 0; i < 16; i++)
            if (codec != VDEC_CODEC_AV1 && codec != VDEC_CODEC_VP9)
                whole(0, in->regs[170 + i], in->regs[70] * 16ull * 3 / 2, "reference");
    }
}

/*
 * A decode that fails (fail_run counts down to it): the decoder reports an
 * error, and the probabilities it was to write are not there but NOT_THERE
 * in every byte. No later frame may be given that as what it starts from.
 */
#define NOT_THERE 0xEE
static unsigned fail_run, failed_runs;

static uint8_t *table(unsigned dev, const VDPU383_RUN_IN *in, int write)
{
    unsigned r;
    struct buf *b;

    if (codec == VDEC_CODEC_AV1)
        r = dev == 981 ? (write ? AV1_PROP_TABLE_OUT : AV1_PROP_TABLE) : write ? 185 : 184;
    else if (codec == VDEC_CODEC_VP9)
        r = ip == 381 ? (write ? 172 : 162) : write ? 185 : 184;
    else
        return NULL;
    b = buf_of(dev, in->regs[r]);
    return b ? b->cpu + (in->regs[r] - b->dma) : NULL;
}

static int probabilities(unsigned dev, const VDPU383_RUN_IN *in)
{
    uint8_t *from = table(dev, in, 0), *to = table(dev, in, 1);
    unsigned i, n = 0;

    if (!from || !to)
        return 0;
    for (i = 0; i < 1024; i++)
        n += from[i] == NOT_THERE;
    if (n > 512) {
        printf("FAIL a frame starts from probabilities no decode has written\n");
        failures++;
    }
    if (fail_run && --fail_run == 0) {
        if (from != to)                 /* else it was there before */
            memset(to, NOT_THERE, 1024);
        failed_runs++;
        return 1;
    }
    memset(to, 0x40, 1024);
    return 0;
}

static long escape(void *ctx, int with_device, void *data, unsigned size)
{
    VDEC_KMD_CALL *c = (VDEC_KMD_CALL *)data;
    unsigned dev = c->Version == VDEC_KMD_VERSION_VPU981 ? 981u : 0u, code = c->Ioctl, i, h = 0;
    long st;
    int fails = 0;

    if (code == IOCTL_VDPU383_FREE)
        h = ((VDPU383_FREE_IN *)(void *)c->Data)->handle;
    if (code == IOCTL_VDPU383_RUN) {
        look_at_run(dev, (const VDPU383_RUN_IN *)(const void *)c->Data);
        fails = probabilities(dev, (const VDPU383_RUN_IN *)(const void *)c->Data);
    }
    st = fk_escape(ctx, with_device, data, size);
    if (st || c->Status)
        return st;
    if (code == IOCTL_VDPU383_ALLOC) {
        const VDPU383_ALLOC_OUT *o = (const VDPU383_ALLOC_OUT *)(const void *)c->Data;
        for (i = 0; i < MAX_BUFS && bufs[i].handle; i++)
            ;
        CHECK(i < MAX_BUFS);
        if (i < MAX_BUFS) {
            bufs[i].dev = dev;
            bufs[i].handle = o->handle;
            bufs[i].dma = o->dma;
            bufs[i].size = o->size;
            bufs[i].cpu = (uint8_t *)(uintptr_t)o->user_va;
        }
    } else if (code == IOCTL_VDPU383_FREE) {
        for (i = 0; i < MAX_BUFS; i++)
            if (bufs[i].handle == h && bufs[i].dev == dev)
                memset(&bufs[i], 0, sizeof(bufs[i]));
    } else if (code == IOCTL_VDPU383_RUN) {
        VDPU383_RUN_OUT *o = (VDPU383_RUN_OUT *)(void *)c->Data;
        if (o->result == VDPU383_RUN_BAD_ADDRESS) {
            printf("FAIL register %u names memory outside the buffers\n", o->bad_reg);
            failures++;
        }
        if (fails)
            o->result = VDPU383_RUN_HW_ERROR;
    }
    return st;
}

/* ------------------------------------------------------ the good stream */

static Picture *record(const void *pp, const void *data, size_t len)
{
    Picture *p;

    if (num_pics == MAX_PICS)
        return NULL;
    p = &pics[num_pics++];
    memcpy(&p->pp, pp, pp_size);
    p->data = malloc(len ? len : 1);
    memcpy(p->data, data, len);
    p->len = (unsigned)len;
    return p;
}

static int h264_cb(void *ctx, const H264Picture *pic)
{
    Picture *p = record(&pic->pp, pic->stream, pic->stream_len);

    (void)ctx;
    if (p) {
        p->qm.h264 = pic->qm;
        p->have_qm = 1;
    }
    max_w = pic->width;
    max_h = pic->height;
    return 0;
}

static int hevc_cb(void *ctx, const HevcPicture *pic)
{
    Picture *p = record(&pic->pp, pic->stream, pic->stream_len);

    (void)ctx;
    if (p) {
        p->qm.hevc = pic->qm;
        p->have_qm = V383_HEVC_SCALING_LIST_ENABLED(&pic->pp);
    }
    max_w = pic->width;
    max_h = pic->height;
    return 0;
}

static int vp9_cb(void *ctx, const Vp9Picture *pic)
{
    (void)ctx;
    record(&pic->pp, pic->data, pic->len);
    return 0;
}

static int av1_cb(void *ctx, const Av1Picture *pic)
{
    unsigned i, end = 0;
    Picture *p;

    (void)ctx;
    for (i = 0; i < pic->num_tiles; i++)
        if (pic->tiles[i].DataOffset + pic->tiles[i].DataSize > end)
            end = pic->tiles[i].DataOffset + pic->tiles[i].DataSize;
    p = record(&pic->pp, pic->tile_data, end);
    if (p) {
        p->num_tiles = pic->num_tiles < MAX_TILES ? pic->num_tiles : MAX_TILES;
        memcpy(p->tiles, pic->tiles, p->num_tiles * sizeof(p->tiles[0]));
    }
    return 0;
}

static void h264_out(void *ctx, int slot, unsigned decode_index, int poc)
{
    (void)ctx; (void)slot; (void)decode_index; (void)poc;
}

static void vpx_out(void *ctx, int slot, unsigned w, unsigned h, unsigned decode_index, int existing)
{
    (void)ctx; (void)slot; (void)w; (void)h; (void)decode_index; (void)existing;
}

static int read_stream(const char *path)
{
    FILE *f = fopen(path, "rb");
    static uint8_t data[1 << 20];
    size_t n;
    int rc = 0;

    if (!f)
        return -1;
    n = fread(data, 1, sizeof(data), f);
    fclose(f);
    codec = av1_probe(data, n) ? VDEC_CODEC_AV1 : vp9_probe(data, n) ? VDEC_CODEC_VP9 :
            hevc_probe(data, n) ? VDEC_CODEC_HEVC : VDEC_CODEC_H264;
    pp_size = codec == VDEC_CODEC_H264 ? sizeof(V383_DXVA_PicParams_H264) :
              codec == VDEC_CODEC_HEVC ? sizeof(V383_DXVA_PicParams_HEVC) :
              codec == VDEC_CODEC_VP9 ? sizeof(V383_DXVA_PicParams_VP9) : sizeof(V383_DXVA_PicParams_AV1);
    if (codec == VDEC_CODEC_H264) {
        H264Parser *p = calloc(1, sizeof(*p));
        h264_init(p, h264_out, NULL);
        rc = h264_run(p, data, n, 0, h264_cb, NULL);
        h264_free(p);
        free(p);
    } else if (codec == VDEC_CODEC_HEVC) {
        HevcParser *p = calloc(1, sizeof(*p));
        hevc_init(p, h264_out, NULL);
        rc = hevc_run(p, data, n, 0, hevc_cb, NULL);
        hevc_free(p);
        free(p);
    } else if (codec == VDEC_CODEC_VP9) {
        Vp9Parser *p = calloc(1, sizeof(*p));
        vp9_init(p, vpx_out, NULL);
        p->dxva_only = 1;
        rc = vp9_run(p, data, n, 0, vp9_cb, NULL);
        max_w = p->max_width;
        max_h = p->max_height;
        free(p);
    } else {
        Av1Parser *p = calloc(1, sizeof(*p));
        av1_init(p, vpx_out, NULL);
        rc = av1_run(p, data, n, 0, av1_cb, NULL);
        max_w = p->max_width;
        max_h = p->max_height;
        av1_free(p);
        free(p);
    }
    return rc;
}

/* ------------------------------------------------------------- breaking */

static uint32_t edge(void)
{
    static const uint32_t e[] = { 0, 1, 2, 3, 4, 7, 8, 9, 15, 16, 31, 32, 63, 64, 0x7E, 0x7F, 0x80, 0xFE, 0xFF,
                                  0x100, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000u, 0xFFFFFF00u,
                                  0xFFFFFFFCu, 0xFFFFFFFFu };

    return rnd(4) ? e[rnd(sizeof(e) / sizeof(e[0]))] : rnd(0xFFFFFFFFu);
}

static void put(uint8_t *p, size_t n, size_t at, unsigned w, uint32_t v)
{
    while (w-- && at < n) {
        p[at++] = (uint8_t)v;
        v >>= 8;
    }
}

/* One to four values of a structure or of the bitstream replaced. */
static void damage(uint8_t *p, size_t n)
{
    unsigned k = 1 + rnd(4);

    while (k-- && n) {
        size_t at = rnd((uint32_t)n);

        switch (rnd(6)) {
        case 0: p[at] ^= (uint8_t)(1u << rnd(8)); break;
        case 1: p[at] = (uint8_t)edge(); break;
        case 2: put(p, n, at & ~(size_t)1, 2, edge()); break;
        case 3: put(p, n, at & ~(size_t)3, 4, edge()); break;
        case 4: p[at] = (uint8_t)rnd(256); break;
        default: {
            size_t len = 1 + rnd(24);
            while (len-- && at < n)
                p[at++] = (uint8_t)rnd(256);
        }
        }
    }
}

static int decode(vdec *d, const Picture *p, int good)
{
    vdec_picture out;
    char err[160] = "";
    uint8_t *data = malloc(p->len ? p->len : 1);    /* exactly its bytes, for ASan */
    V383_DXVA_Tile_AV1 *tiles = malloc((p->num_tiles + 1) * sizeof(*tiles));
    Params *pp = malloc(pp_size);
    int rc;

    memcpy(data, p->data, p->len);
    memcpy(tiles, p->tiles, p->num_tiles * sizeof(*tiles));
    memcpy(pp, &p->pp, pp_size);
    memset(&out, 0, sizeof(out));
    if (codec == VDEC_CODEC_H264)
        rc = vdec_h264_decode(d, &pp->h264, p->have_qm ? &p->qm.h264 : NULL, data, p->len, &out, err, sizeof(err));
    else if (codec == VDEC_CODEC_HEVC)
        rc = vdec_hevc_decode(d, &pp->hevc, p->have_qm ? &p->qm.hevc : NULL, data, p->len, &out, err, sizeof(err));
    else if (codec == VDEC_CODEC_VP9)
        rc = vdec_vp9_decode(d, &pp->vp9, data, p->len, &out, err, sizeof(err));
    else
        rc = vdec_av1_decode(d, &pp->av1, tiles, p->num_tiles, data, p->len, &out, err, sizeof(err));
    if (rc) {
        refused++;
        if (good) {
            printf("FAIL an unbroken picture is refused: %s\n", err);
            failures++;
        }
    } else {
        unsigned x = opts.ten_bit && out.format == VDEC_FMT_P010 ? 2 : 1;

        accepted++;
        /* what the caller now reads is in the surface (ASan), and the
         * picture is not larger than the rows it was given */
        CHECK(out.width && out.height && out.height <= out.luma_rows);
        CHECK(opts.ten_bit && out.format == VDEC_FMT_NV15 ? out.width * 10ull <= out.stride * 8ull
                                                          : (uint64_t)out.width * x <= out.stride);
        if (out.data) {
            volatile uint8_t sum = 0;
            size_t n = (size_t)out.stride * out.luma_rows * 3 / 2;
            sum = (uint8_t)(out.data[0] + out.data[n - 1]);
            (void)sum;
        }
    }
    free(data);
    free(tiles);
    free(pp);
    return rc;
}

/* ---------------------------------------------- one fault at a time */

/* A picture of the good stream with one value changed must be refused
 * before the decoder is given anything of it. */
static void refuse(vdec *d, const Picture *p, const char *what)
{
    unsigned before = runs_seen;

    if (!decode(d, p, 0) || runs_seen != before) {
        printf("FAIL taken: %s\n", what);
        failures++;
    }
}

#define BREAK(what, stmt) do { *q = pics[k]; stmt; refuse(d, q, what); } while (0)

static void one_fault_each(vdec *d)
{
    static Picture broken;
    Picture *q = &broken;
    unsigned k = num_pics - 1, n;
    char err[160];
    vdec *x;

    /* the size an application gives with a decoder buffer (Video.cpp) */
    CHECK(vdec_buffer_bytes(1 << 20, 0, 0xFFFFFFFFu) == 1 << 20 && vdec_buffer_bytes(1 << 20, 16, 1 << 20) == (1 << 20) - 16);
    CHECK(vdec_buffer_bytes(1 << 20, 0xFFFFFFF0u, 0x20) == 0 && vdec_buffer_bytes(1 << 20, 1 << 20, 1) == 0);
    CHECK(vdec_buffer_bytes(1 << 20, 100, 50) == 50 && vdec_buffer_bytes(0, 0, 10) == 0);

    /* a decoder whose surfaces do not fit in 32 bits: 65536 x 65536 is 0 */
    x = vdec_create((vdec_codec)codec, 65536, 65536, &opts, err, sizeof(err));
    CHECK(x == NULL);
    vdec_destroy(x);
    x = vdec_create((vdec_codec)codec, 65520, 65520, &opts, err, sizeof(err));
    CHECK(x == NULL);
    vdec_destroy(x);

    if (codec == VDEC_CODEC_H264) {
        BREAK("log2_max_frame_num 260", q->pp.h264.log2_max_frame_num_minus4 = 255);
        BREAK("num_ref_frames 31", q->pp.h264.num_ref_frames = 31);
        BREAK("a picture larger than the decoder", q->pp.h264.wFrameWidthInMbsMinus1 = 0xFFFF);
        BREAK("no slice", memset(q->data = malloc(q->len), 0xFF, q->len));
        free(q->data);
    } else if (codec == VDEC_CODEC_HEVC) {
        BREAK("minimum coding block 2^258", q->pp.hevc.log2_min_luma_coding_block_size_minus3 = 255);
        BREAK("coding tree block 2^38", q->pp.hevc.log2_diff_max_min_luma_coding_block_size = 32);
        BREAK("coding tree block 2^9", q->pp.hevc.log2_diff_max_min_luma_coding_block_size = 6);
        BREAK("no width", q->pp.hevc.PicWidthInMinCbsY = 0);
        BREAK("65 short-term sets", q->pp.hevc.num_short_term_ref_pic_sets = 65);
        BREAK("256 tile columns", q->pp.hevc.dwCodingSettingPicturePropertyFlags |= 1u << 7;
              q->pp.hevc.num_tile_columns_minus1 = 255);
        BREAK("a tile column wider than the picture", q->pp.hevc.dwCodingSettingPicturePropertyFlags |= 1u << 7;
              q->pp.hevc.num_tile_columns_minus1 = 1; q->pp.hevc.column_width_minus1[0] = 0xFFFF);
    } else if (codec == VDEC_CODEC_VP9) {
        V383_DXVA_PicParams_VP9 *v = &q->pp.vp9;

        while (k && !V383_VP9_FRAME_TYPE(&pics[k].pp.vp9))
            k--;
        BREAK("references of 65535 x 65535",
              for (n = 0; n < 8; n++) v->ref_frame_coded_width[n] = v->ref_frame_coded_height[n] = 65535);
        BREAK("64 tile columns", v->log2_tile_cols = 6);
        BREAK("a compressed header past the end", v->first_partition_size = 0xFFFF);
        BREAK("no compressed header", v->first_partition_size = 0);
        BREAK("an uncompressed header past the end", v->uncompressed_header_size_byte_aligned = 0xFFFF);
        BREAK("a frame larger than the decoder", v->width = 0xFFFFFFF0u);
    } else {
        V383_DXVA_PicParams_AV1 *a = &q->pp.av1;
        unsigned l = pics[k].num_tiles - 1;         /* the last tile */

        BREAK("a tile whose end wraps", q->tiles[l].DataOffset = 0xFFFFFFF0u; q->tiles[l].DataSize = 0x20);
        BREAK("a tile past the end", q->tiles[l].DataSize = q->len - q->tiles[l].DataOffset + 1);
        BREAK("a tile of no bytes", q->tiles[l].DataSize = 0);
        BREAK("a tile missing", q->num_tiles = l);
        BREAK("a tile column of no width", a->tiles.widths[0] = 0);
        BREAK("tile columns wider than the frame", a->tiles.widths[0] = 64);
        BREAK("a context from a tile that is not there", a->tiles.context_update_id = (unsigned short)(l + 1));
        BREAK("order hints of 255 bits", a->order_hint_bits = 255);
        BREAK("primary_ref_frame 15", a->primary_ref_frame = 15);
        BREAK("a global motion parameter of 2^31", a->frame_refs[3].wmmat[2] = (int)0x80000000u);
        /* 256 tiles of the same 16 MiB: their sum is 2^32 and a little */
        BREAK("the same tile 256 times", q->len = 16u << 20; q->data = calloc(1, q->len);
              for (n = 0; n < MAX_TILES; n++) {
                  q->tiles[n].DataOffset = 0;
                  q->tiles[n].DataSize = q->len;
                  q->tiles[n].row = (unsigned short)(n / 16);
                  q->tiles[n].column = (unsigned short)(n % 16);
              }
              q->num_tiles = MAX_TILES; a->tiles.cols = a->tiles.rows = 16);
        free(q->data);
    }
}

static vdec *make(void)
{
    char err[160] = "";
    vdec *d = vdec_create((vdec_codec)codec, max_w, max_h, &opts, err, sizeof(err));

    if (!d)
        printf("create: %s\n", err);
    return d;
}

/* The good stream with one of its frames failing in the decoder, each in
 * turn: that one is refused, the others are decoded. */
static void one_frame_fails(void)
{
    unsigned k, i;

    for (k = 0; k < num_pics && k < 16; k++) {
        vdec *d = make();

        if (!d)
            return;
        fail_run = k + 1;
        for (i = 0; i < num_pics; i++)
            CHECK((decode(d, &pics[i], 0) != 0) == (i == k && failed_runs == k + 1));
        vdec_destroy(d);
    }
}

int main(int argc, char **argv)
{
    const char *path = NULL;
    unsigned long runs = 20000, i;
    vdec *d[2];
    unsigned k;

    for (k = 1; k < (unsigned)argc; k++) {
        if (!strcmp(argv[k], "--runs") && k + 1 < (unsigned)argc) runs = strtoul(argv[++k], NULL, 0);
        else if (!strcmp(argv[k], "--seed") && k + 1 < (unsigned)argc) rng ^= strtoull(argv[++k], NULL, 0);
        else if (!strcmp(argv[k], "--ip") && k + 1 < (unsigned)argc) ip = (unsigned)atoi(argv[++k]);
        else if (!strcmp(argv[k], "--ten-bit")) opts.ten_bit = 1;
        else path = argv[k];
    }
    if (!path || read_stream(path) || !num_pics) {
        printf("no pictures in %s\n", path ? path : "(no stream)");
        return 1;
    }
    fk_set_ip(ip == 383 ? 383 : 381);
    fk_set_av1d(ip == 981);
    vdec_set_escape(escape, &proc);
    if (!vdec_available() || !(d[0] = make()) || !(d[1] = make()))
        return 1;
    for (k = 0; k < num_pics; k++) {
        decode(d[0], &pics[k], 1);
        decode(d[1], &pics[k], 1);
    }
    one_fault_each(d[0]);
    if (codec == VDEC_CODEC_VP9 || codec == VDEC_CODEC_AV1)
        one_frame_fails();
    accepted = refused = 0;
    for (i = 0; i < runs; i++) {
        static Picture p;
        unsigned which = rnd(2);

        p = pics[rnd(num_pics)];                    /* a seek to anywhere */
        p.data = malloc(p.len + 1);
        memcpy(p.data, pics[0].data, p.len < pics[0].len ? p.len : pics[0].len);
        {
            unsigned from = rnd(4) ? num_pics : rnd(num_pics);  /* mostly its own bytes */
            const Picture *q = &pics[from == num_pics ? 0 : from];

            for (k = 0; from == num_pics && k < num_pics; k++)
                if (!memcmp(&pics[k].pp, &p.pp, pp_size))
                    q = &pics[k];
            memcpy(p.data, q->data, p.len < q->len ? p.len : q->len);
        }
        if (rnd(3))
            damage((uint8_t *)&p.pp, pp_size);
        if (!rnd(3))
            damage(p.data, p.len < 64 || rnd(2) ? p.len : 64);
        if (p.num_tiles && !rnd(3)) {
            damage((uint8_t *)p.tiles, p.num_tiles * sizeof(p.tiles[0]));
            if (!rnd(4))
                p.num_tiles = rnd(MAX_TILES + 1);
        }
        if (p.have_qm && !rnd(8))
            damage((uint8_t *)&p.qm, sizeof(p.qm));
        if (!rnd(8))
            p.len = rnd(p.len + 1);
        decode(d[which], &p, 0);
        free(p.data);
        if (!rnd(512)) {                            /* the application closes it and opens another */
            vdec_destroy(d[which]);
            if (!(d[which] = make()))
                return 1;
        }
    }
    printf("%s: %lu broken pictures, %u refused, %u decoded, ", path, runs, refused, accepted);
    /* and the good stream still decodes in the same decoders */
    for (k = 0; k < num_pics; k++) {
        decode(d[0], &pics[k], 1);
        decode(d[1], &pics[k], 1);
    }
    vdec_destroy(d[0]);
    vdec_destroy(d[1]);
    for (k = 0; k < MAX_BUFS; k++)
        CHECK(!bufs[k].handle);                     /* nothing left behind */
    for (k = 0; k < num_pics; k++)
        free(pics[k].data);
    printf("%u runs, %u failures\n", runs_seen, failures);
    return failures ? 1 : 0;
}
