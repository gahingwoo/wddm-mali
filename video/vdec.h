/*
 * vdec.h - the user-mode driver's video decoder backend: DXVA pictures
 * (H.264, HEVC Main, VP9 profile 0, AV1 Main 8 bit) decoded by the RK3576
 * VDPU383; on the RK3588's VDPU381 also HEVC Main 10 and VP9 profile 2
 * (vdec_options.ten_bit), and AV1 Main, 8 and 10 bit, on its AV1 decoder.
 *
 * Milestone V3a (docs/VIDEO-DECODE.md): the decoder is driven through
 * vdpu383.sys (woa-rk3576, drivers/video/vdpu383) for the process that
 * decodes, with the bring-up interface vdpu383test proved on the board.
 * Each call goes through maliwddm (vdec_kmd.h, docs/CHROMIUM-VIDEO.md C2:
 * an escape, made by the KMD in a session of vdpu383.sys of its own), or,
 * when that path is off, straight to \\.\VDPU383 (UserAccess). The calls:
 * buffers from IOCTL_VDPU383_ALLOC (IO addresses through the decoder's
 * IOMMU, or physically contiguous with the driver's Iommu 0; the same to
 * this code), the register file built here by the same library
 * (vdpu383/lib), one IOCTL_VDPU383_RUN per picture. Each DXVA surface index
 * has a decoder surface of its own (references are read from there); the
 * frame is then copied by the caller into the application's NV12 texture.
 *
 * With D3D10UMD_VDEC_FAKE=1 (CI, no decoder) the buffers are ordinary
 * memory, the register file is still built and checked, and the "decoded"
 * picture is a pattern vdectest knows (vdec_fake_luma, vdec_fake_chroma).
 *
 * Zero copy (milestone V3b, docs/VIDEO-DECODE.md): given the application's
 * texture (vdec_set_target before a decode: the token of maliwddm's export
 * of its allocation and where the picture goes in it), the decoder writes
 * the picture into the texture's pages, imported into the decoder's IOMMU
 * by vdpu383.sys (IOCTL_VDPU383_IMPORT, interface version 3), and the
 * caller copies nothing (vdec_picture.in_target). The layout of every
 * surface of a decoder is then the texture's; a frame whose texture does
 * not fit goes into a surface of the decoder's own, in that layout, and is
 * copied as before. Without a target, with a texture layout the decoder
 * cannot use, with vdec_options.no_zero_copy, D3D10UMD_VDEC_ZEROCOPY=0 or a
 * driver without imports, everything is as in V3a.
 *
 * With D3D10UMD_VDEC_REGLOG=<file>, every register file built is appended
 * to that file with its addresses written as buffer and offset (vdec.c,
 * reglog), so that a host test and vdectest can compare what the UMD
 * programs with what vdpu383test --dxva-only programs for the same stream
 * (tests/vdec-host).
 *
 * Plain C, no Mesa headers, so that a host test can build it.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef VDEC_H
#define VDEC_H

#include <stddef.h>
#include <stdint.h>

#include "vdpu383/lib/v383_dxva.h"
#include "vdpu383/lib/v383_dxva_hevc.h"
#include "vdpu383/lib/v383_dxva_vp9.h"
#include "vdpu383/lib/v383_dxva_av1.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum vdec_codec {
    VDEC_CODEC_H264 = 0,
    VDEC_CODEC_HEVC = 1,
    VDEC_CODEC_VP9 = 2,
    VDEC_CODEC_AV1 = 3,
    VDEC_CODEC_COUNT
} vdec_codec;

/* Choices only the board can settle (docs/VIDEO-DECODE.md). */
typedef struct vdec_options {
    /* AV1: how the tile data DXVA hands over is wrapped for the decoder,
     * which parses OBUs itself (v383_av1_synth_stream): 0 one
     * OBU_TILE_GROUP; 1 an OBU_FRAME with 16 zero bytes of frame header. */
    unsigned av1_synth;
    /* VP9: V383_VP9_OPT_* (MPP's frame context handling where it differs
     * from the specification); 0 the specification's. */
    unsigned vp9_options;
    /* 1: never decode into the application's texture (UmdVideoZeroCopy 0) */
    unsigned no_zero_copy;
    /* 1: a 10-bit decoder: HEVC Main 10, VP9 profile 2, AV1 Main 10 bit
     * (vdec_ten_bit_possible). The VDPU383 and the VDPU381 write NV15 (four
     * samples in five bytes, vdpu383/lib/v38x_nv15.h) into surfaces of the
     * decoder's own; never zero copy. Pictures come out as VDEC_FMT_NV15,
     * for vdec_picture_to_p010. AV1 on the RK3588's AV1 decoder
     * (vdec_codec_available): that decoder writes P010 itself, pictures
     * come out as VDEC_FMT_P010, in surfaces of the decoder's own or, with
     * av1_zero_copy, in the application's texture, as its 8-bit ones do. */
    unsigned ten_bit;
    /* AV1 on the RK3588's AV1 decoder: 1: its pictures, 8 and 10 bit, go
     * into the application's texture (vdec_set_target) when that has as many
     * rows as the picture rounded up to 16; 2: also when it has fewer
     * (Chromium's 1080), which needs a board's word that the decoder writes
     * no row more. 0: into surfaces of the decoder's own, copied by the
     * caller. References are the decoder's own pictures in every case. */
    unsigned av1_zero_copy;
} vdec_options;

/* vdec_picture.format */
#define VDEC_FMT_NV12 0         /* 8 bit: luma bytes, then interleaved Cb Cr bytes */
#define VDEC_FMT_NV15 1         /* 10 bit: the same planes, rows of 10-bit samples packed 4 in 5 bytes */
#define VDEC_FMT_P010 2         /* 10 bit: the same planes, 16-bit little-endian words, the sample in the upper ten bits */

typedef struct vdec vdec;
typedef struct vdec vdec_h264;          /* the name of milestone V3a */

typedef struct vdec_picture {
    unsigned in_target;         /* 1: decoded into the target (vdec_set_target); data is NULL */
    const uint8_t *data;        /* luma rows, then chroma rows (NV12) */
    unsigned stride;            /* bytes per row, both planes */
    unsigned luma_rows;         /* rows of luma before the chroma starts */
    unsigned width, height;     /* the picture (H.264: macroblocks * 16; HEVC, VP9, AV1: as coded) */
    unsigned format;            /* VDEC_FMT_*; NV15 is never in_target */
    unsigned number;            /* the decoder's pictures in decode order, from 1 (vdec_result) */
} vdec_picture;

/* What became of a picture. VDEC_PENDING: queued or being decoded. */
#define VDEC_PENDING    0
#define VDEC_DECODED    1
#define VDEC_FAILED     2
#define VDEC_UNKNOWN    3       /* no such picture, or longer ago than is kept */

typedef struct vdec_report {
    unsigned number;
    unsigned feedback;          /* its StatusReportFeedbackNumber */
    unsigned index;             /* its surface index */
    unsigned field;             /* H.264: 0 a frame, 1 a field, 2 a field with CurrPic's AssociatedFlag */
    unsigned result;            /* VDEC_* above */
    unsigned bad_row;           /* how many had failed in a row with it */
} vdec_report;

/* How the decoder is reached (vdec_stats.path; vdec.c, "transport") */
#define VDEC_PATH_NONE      0
#define VDEC_PATH_DIRECT    1   /* \\.\VDPU383 opened by this process (UserAccess) */
#define VDEC_PATH_KMD       2   /* through maliwddm, MW_ESCAPE_VDEC_CALL */
#define VDEC_PATH_MEM       3   /* the fake in ordinary memory (CI) */

#define VDEC_WAIT_BUCKETS   10
#define VDEC_WAIT_BUCKET_US 250u

typedef struct vdec_stats {
    unsigned pictures;          /* decoded by this process */
    unsigned errors;            /* run failed, timed out or reported an error */
    unsigned hw_us_total;       /* time inside IOCTL_VDPU383_RUN */
    unsigned driver_runs;       /* vdpu383.sys's own counter (all processes), 0 if unknown */
    unsigned fake;              /* 1: D3D10UMD_VDEC_FAKE */
    unsigned iommu;             /* 1: the driver maps buffers through the decoder's IOMMU */
    unsigned zero_copy;         /* pictures decoded into the application's texture */
    unsigned imports;           /* textures imported into the decoder (IOCTL_VDPU383_IMPORT) */
    unsigned import_failures;
    unsigned refreshes;         /* imports refreshed after the display driver took the pages back */
    unsigned can_import;        /* 1: the driver imports (interface 3, IOMMU on) or the fake */
    unsigned import_retries;    /* refused imports asked again (every 64th use, D3D10UMD_VDEC_IMPORT_RETRY) */
    unsigned last_import_error; /* GetLastError() of the last refused import (1168 STATUS_NOT_FOUND, ...) */
    unsigned last_import_pages; /* the pages it asked for */
    unsigned path;              /* VDEC_PATH_* */
    unsigned kmd_calls;         /* escapes to maliwddm made by this process */
    unsigned session_runs;      /* vdpu383.sys's decodes through sessions (all processes), 0 if unknown */
    unsigned ip;                /* the decoder: 383 (RK3576 VDPU383) or 381 (RK3588 VDPU381; AV1 there on its AV1 decoder) */
    unsigned async;             /* pictures queued to a worker thread (D3D10UMD_VDEC_ASYNC) */
    uint64_t mem, mem_peak;     /* bytes of decoder buffers this process has now, and had at most; textures not */
    unsigned resets;            /* decoder states started afresh after pictures that failed in a row */
    /* the waits for queued pictures that did wait (vdec_sync*), in us;
     * wait_hist[b] those shorter than VDEC_WAIT_BUCKET_US << b, the last
     * the rest */
    unsigned waits, wait_us_max;
    uint64_t wait_us_total;
    unsigned wait_hist[VDEC_WAIT_BUCKETS];
} vdec_stats;

/*
 * The application's texture for the next decode (zero copy). refresh, given
 * refresh_ctx, returns a new export token of the same allocation (and its
 * pages) after the display driver took the old one back, 0 if there is
 * none; fake_map is the allocation's memory for the fake decoder.
 */
typedef uint64_t (*vdec_refresh_fn)(void *ctx, unsigned *pages);

typedef struct vdec_target {
    uint64_t token;             /* maliwddm MW_ESCAPE_VDEC_EXPORT */
    unsigned pages;             /* the allocation's size in 4 KiB pages */
    uint64_t offset;            /* the picture's first luma byte in the allocation */
    unsigned stride;            /* bytes per row, both planes */
    unsigned luma_rows;         /* rows of luma before the chroma rows */
    vdec_refresh_fn refresh;
    void *refresh_ctx;
    uint8_t *fake_map;
    unsigned shared;            /* 1: other processes may have it open (vdec_sync_shared) */
} vdec_target;

/* 1 when a decoder can be opened in this process (the device or the fake);
 * cached after the first call. */
int vdec_available(void);

/* 1 when 10-bit decoders (vdec_options.ten_bit) can be made: HEVC, VP9 and
 * AV1 on the RK3576's VDPU383; HEVC and VP9 on the RK3588's VDPU381, and
 * AV1 when vdec_codec_available says its AV1 decoder is there too. */
int vdec_ten_bit_possible(void);

/*
 * An NV15 picture (VDEC_FMT_NV15, not in_target) into P010: width x height
 * luma samples, rows dst_stride bytes apart, the chroma rows from dst +
 * dst_stride * dst_rows (DXGI_FORMAT_P010: 16-bit little-endian words, the
 * sample in the upper ten bits). width and height even, at most the
 * picture's (rounded up to even) and its surface's. 0, or -1 when pic is
 * not such a picture or the sizes do not fit it.
 */
int vdec_picture_to_p010(const vdec_picture *pic, uint8_t *dst, unsigned dst_stride, unsigned dst_rows,
                         unsigned width, unsigned height);

/* 1 when a decoder of this codec can be made: vdec_available(), and on the
 * RK3588 for AV1 its separate AV1 decoder answering (\\.\VPU981, ip 981;
 * the KMD path asks through VDEC_KMD_VERSION_VPU981). */
int vdec_codec_available(vdec_codec codec);

/*
 * 1 when pictures of this size are offered to applications. large is
 * UmdVideoLarge (maliwddm_abi.h): 0 up to 4096x2304, as ever; 1 what the
 * chip is said to decode, upright pictures too; 2 on the RK3576 also H.264
 * beyond that, which neither mainline nor MPP refuses and nobody promises.
 */
int vdec_size_offered(vdec_codec codec, unsigned width, unsigned height, unsigned large);

/*
 * Before an H.264 decoder larger than 4096x2304 is given to an application:
 * can the decoder do that size? A grey picture of it, made here, is decoded
 * and looked at, once per size in a process; it ends after 2 s when the
 * decoder never answers. 1, or 0 with the reason in err. Smaller sizes and
 * other codecs: 1 at once.
 *
 * It has to be asked there: Media Foundation's H.264 decoder goes to
 * software when CreateVideoDecoder fails, and at no error after that
 * (tools/windows/mfsize).
 */
int vdec_large_tried(vdec_codec codec, unsigned width, unsigned height, char *err, size_t errlen);

/* That picture's slice, behind 00 00 01: an IDR picture of mbs macroblocks,
 * each predicted from nothing or from grey neighbours with nothing added.
 * Its bytes (mbs + 10 are enough), 0 when cap is too small. */
unsigned vdec_grey_slice(unsigned mbs, uint8_t *out, unsigned cap);

/*
 * The escape to maliwddm for VDEC_PATH_KMD (vdec_kmd.h): data is a
 * VDEC_KMD_CALL of size bytes, with_device 0 for VDEC_KMD_PROBE on the
 * adapter alone; returns the escape's NTSTATUS. On Windows it is
 * D3DKMTEscape on a device of this process's own; a test sets its own
 * (before vdec_available), which then takes every call, with the fake
 * pattern too when D3D10UMD_VDEC_FAKE is 1.
 */
typedef long (*vdec_escape_fn)(void *ctx, int with_device, void *data, unsigned size);
void vdec_set_escape(vdec_escape_fn fn, void *ctx);

/* A decoder for pictures up to width x height (luma pixels). For VP9 and
 * AV1 the surfaces are sized for that once (frames may change size within
 * it); H.264 and HEVC size them for each stream's pictures. opt may be
 * NULL. NULL and a reason in err when the device or the memory is not
 * there. */
vdec *vdec_create(vdec_codec codec, unsigned width, unsigned height, const vdec_options *opt,
                  char *err, size_t errlen);
void vdec_destroy(vdec *d);
vdec_codec vdec_get_codec(const vdec *d);

/* Decode one picture. On success, *out describes the decoded picture,
 * valid until the next call. Each returns 0, or -1 with err filled. */

/* H.264: the short slice format (each slice NAL unit behind a 00 00 01
 * start code); qm may be NULL (flat). */
int vdec_h264_decode(vdec *d, const V383_DXVA_PicParams_H264 *pp,
                     const V383_DXVA_Qmatrix_H264 *qm, const uint8_t *bitstream,
                     unsigned bitstream_len, vdec_picture *out, char *err, size_t errlen);

/* HEVC Main (Main 10 with vdec_options.ten_bit): the slice segment NAL units, each behind 00 00 01
 * (ConfigBitstreamRaw 1); qm when scaling_list_enabled_flag. */
int vdec_hevc_decode(vdec *d, const V383_DXVA_PicParams_HEVC *pp, const V383_DXVA_Qmatrix_HEVC *qm,
                     const uint8_t *bitstream, unsigned bitstream_len, vdec_picture *out,
                     char *err, size_t errlen);

/* VP9 profile 0 (profile 2 with vdec_options.ten_bit): the whole frame, uncompressed header first. Call once per
 * frame the application submits, in decode order. */
int vdec_vp9_decode(vdec *d, const V383_DXVA_PicParams_VP9 *pp, const uint8_t *frame,
                    unsigned frame_len, vdec_picture *out, char *err, size_t errlen);

/* AV1 Main 8 bit: the tiles DXVA_Tile_AV1 describes, DataOffset from data
 * (data_len bytes there). */
int vdec_av1_decode(vdec *d, const V383_DXVA_PicParams_AV1 *pp, const V383_DXVA_Tile_AV1 *tiles,
                    unsigned num_tiles, const uint8_t *data, unsigned data_len, vdec_picture *out,
                    char *err, size_t errlen);

/*
 * Pictures that fail. A vdec_*_decode call that returns -1 has failed its
 * picture; one that was queued can still fail (vdec_picture.number,
 * vdec_result). In either case the place it was to go into holds no
 * picture, and the caller puts one there. vdec_error_count: failures in the
 * process so far, cheap: something to look for when it has changed.
 *
 * vdec_get_reports: the pictures done since the last call that asked for
 * any, the latest first, at most max of them; what the DXVA status query
 * wants. The number of damaged blocks is not known: neither mainline nor
 * MPP reads one from these decoders.
 *
 * After three failures in a row the decoder forgets what it carries from
 * picture to picture (vdec_stats.resets).
 */
int vdec_result(vdec *d, unsigned number);
unsigned vdec_get_reports(vdec *d, vdec_report *r, unsigned max);
unsigned vdec_error_count(void);

/* 1 when zero copy can be used in this process: the decoder opens, its
 * driver imports (or the fake), D3D10UMD_VDEC_ZEROCOPY is not 0. */
int vdec_zero_copy_possible(void);

/* 1 when vdec_options.av1_zero_copy can be used: the RK3588's AV1 decoder
 * is there and imports textures. */
int vdec_av1d_zero_copy_possible(void);

/* The target of the next vdec_*_decode call only; NULL for none. */
void vdec_set_target(vdec *d, const vdec_target *t);

/* The allocation of this token is going away (its texture is destroyed):
 * the decoder lets go of its import. */
void vdec_forget(uint64_t token);

/* The old names. */
vdec *vdec_h264_create(unsigned width, unsigned height, char *err, size_t errlen);
void vdec_h264_destroy(vdec *d);

void vdec_get_stats(vdec_stats *s);

/*
 * Asynchronous decode (vdec.c, D3D10UMD_VDEC_ASYNC; vdec_set_async(1) turns
 * it on as the environment variable does, the KMD's switch): pictures are
 * queued, each decoder has a worker thread. Before anything may read or
 * write a decoded texture, one of these; each returns at once when there is
 * nothing to wait for:
 *
 *   vdec_sync_texture  the queued pictures that go into size bytes from
 *                      offset of the allocation token names; with write, for
 *                      something about to be written there, also those that
 *                      refer to a picture there
 *   vdec_sync_shared   those that go into a texture with vdec_target.shared:
 *                      before the frontend hands work to another process
 *   vdec_sync          all of the process's
 *
 * vdec_busy: whether any picture is queued, cheap enough for every draw.
 */
int vdec_busy(void);
void vdec_sync(void);
void vdec_sync_texture(uint64_t token, uint64_t offset, uint64_t size, int write);
void vdec_sync_shared(void);
void vdec_set_async(int on);

/* The 99th percentile of the waits, as the upper end of its bucket in us
 * (0: no waits), at most the longest. */
static inline unsigned vdec_wait_p99_us(const vdec_stats *s)
{
    unsigned b, seen = 0, want = s->waits - s->waits / 100;

    if (!s->waits)
        return 0;
    for (b = 0; b + 1 < VDEC_WAIT_BUCKETS; b++) {
        seen += s->wait_hist[b];
        if (seen >= want)
            return VDEC_WAIT_BUCKET_US << b < s->wait_us_max ? VDEC_WAIT_BUCKET_US << b : s->wait_us_max;
    }
    return s->wait_us_max;
}

/* The bytes a decoder buffer of the application holds from offset on, at
 * most the size it says it wrote: offset and size are the application's
 * numbers and may be anything. */
static inline unsigned vdec_buffer_bytes(unsigned buffer, unsigned offset, unsigned size)
{
    if (offset >= buffer)
        return 0;
    return size < buffer - offset ? size : buffer - offset;
}

/* The pattern the fake decoder writes: every luma byte of a picture is
 * (StatusReportFeedbackNumber & 0xFF), every Cb byte 0x80 ^ the picture's
 * surface index, every Cr byte 0x40 ^ that index. Cb and Cr differ, so a
 * reader that swaps or drops one of them is caught. */
static inline uint8_t vdec_fake_luma(unsigned status_report) { return (uint8_t)status_report; }
static inline uint8_t vdec_fake_chroma(unsigned index) { return (uint8_t)(0x80 ^ index); }
static inline uint8_t vdec_fake_chroma_v(unsigned index) { return (uint8_t)(0x40 ^ index); }
/* A 10-bit decoder's fake writes the same pattern as 10-bit samples, each
 * byte b above as (b << 2) | 1 (a P010 word: that << 6). */
static inline uint16_t vdec_fake_10(uint8_t b) { return (uint16_t)((b << 2) | 1); }

#ifdef __cplusplus
}
#endif

#endif /* VDEC_H */
