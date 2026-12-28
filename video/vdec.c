/*
 * vdec.c - DXVA pictures on the RK3576 VDPU383 (and H.264 on the RK3588's
 * VDPU381), for the user-mode driver
 * (vdec.h says how and why).
 *
 * The decode sequences are vdpu383test's (woa-rk3576 tools/vdpu383test,
 * main.c decode_cb, decode_cb_hevc, decode_cb_vp9, decode_cb_av1) in their
 * --dxva-only modes: the same surface layouts, the same buffers, the same
 * run flags. H.264 matched the FFmpeg references bit for bit on the
 * TaishanPi 3M on 2026-11-24 that way, HEVC on 2026-11-25 (vdpu383test,
 * 60 of 75 conformance streams; the rest failed allocations, fixed since by
 * the driver's IOMMU); VP9 and AV1 have not run on the board yet. What
 * differs from vdpu383test: the picture parameters come from the
 * application through DXVA instead of from vdpu383test's parser, and the
 * surfaces are allocated when a DXVA surface index is first used.
 *
 * H.264: the picture parameter set id is read from the first slice header
 * and the profile is derived (V383_H264Extra absent), and the scaling
 * matrix is taken as present whenever the DXVA matrix is not flat.
 * HEVC: the reference picture set table the decoder needs is rebuilt from
 * DXVA (v383_hevc_rebuild_rps).
 *
 * AV1 on the RK3588 is not the VDPU381's: it goes to the separate AV1
 * decoder (vdpu383.sys's \Device\VPU981, ip 981; lib/vpu981_av1.h), through
 * a second session of the KMD (VDEC_KMD_VERSION_VPU981) or \\.\VPU981.
 * Its decoder object keeps a V981_Av1State, and each surface is the
 * post-processor's NV12 (10 bit: P010) output followed by the decoder's
 * own reference picture (v981_av1_ref_size: rows of the picture's bits
 * rounded up to 128, as MPP), as vdpu383test --ip 981 lays them out; the
 * tile data goes in as DXVA hands it over. With vdec_options.av1_zero_copy
 * the post-processor writes into the application's texture instead, NV12
 * or P010, imported into this decoder's own session (place_981).
 *
 * VP9 and AV1: the decoder's memory between
 * frames (V383_Vp9State, V383_Av1State, the auxiliary buffer, the
 * co-located motion vectors and the CDF buffers) belongs to the decoder
 * object, so two decoders in one process never share it.
 *
 * 10 bit (vdec_options.ten_bit): HEVC Main 10 and VP9 profile 2, and on
 * the VDPU383 AV1 Main 10 bit, decode into NV15 surfaces of the decoder's
 * own, never into the application's texture, which is P010; the caller
 * unpacks each picture into it (vdec_picture_to_p010). Both decoders write
 * NV15 (mainline rkvdec's only 10-bit 4:2:0 format), at row pitches of
 * their own (nv15_pitch). vdpu383test lays its 10-bit surfaces out the
 * same way. AV1 10 bit on the RK3588 (its AV1 decoder) needs no
 * unpacking: that decoder writes P010.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "vdec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#include <winternl.h>
#include <d3dkmthk.h>
#else
#define V383_IOCTL_STANDALONE 1
#include <pthread.h>
#endif
#include "vdpu383/vdpu383_ioctl.h"
#include "vdec_kmd.h"
#include "vdpu383/lib/vdpu383_h264.h"
#include "vdpu383/lib/vdpu383_hevc.h"
#include "vdpu383/lib/vdpu383_vp9.h"
#include "vdpu383/lib/vdpu383_av1.h"
#include "vdpu383/lib/vdpu381_h264.h"
#include "vdpu383/lib/vdpu381_hevc.h"
#include "vdpu383/lib/vdpu381_vp9.h"
#include "vdpu383/lib/v38x_nv15.h"

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define VDEC_NV15_NEON 1
#endif
#include "vdpu383/lib/vpu981_av1.h"

/* Locks and threads. GLOCK: the device, the imports. ALOCK, the condition
 * variable: the decoders' queues ("async" below). Never both, except that a
 * thread holding neither may take either. */
#ifdef _WIN32
static SRWLOCK g_lock = SRWLOCK_INIT;
static SRWLOCK g_alock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_acond = CONDITION_VARIABLE_INIT;
typedef HANDLE vdec_thread;
#define VDEC_TLS __declspec(thread)
#define GLOCK() AcquireSRWLockExclusive(&g_lock)
#define GUNLOCK() ReleaseSRWLockExclusive(&g_lock)
#define ALOCK() AcquireSRWLockExclusive(&g_alock)
#define AUNLOCK() ReleaseSRWLockExclusive(&g_alock)
#define AWAIT() SleepConditionVariableSRW(&g_acond, &g_alock, INFINITE, 0)
#define AWAKE() WakeAllConditionVariable(&g_acond)
#define ATOMIC_ADD(p, n) ((void)InterlockedExchangeAdd((volatile LONG *)(p), (n)))
#define ATOMIC_READ(p) (*(volatile LONG *)(p))
#else
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_alock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_acond = PTHREAD_COND_INITIALIZER;
typedef pthread_t vdec_thread;
#define VDEC_TLS __thread
#define GLOCK() pthread_mutex_lock(&g_lock)
#define GUNLOCK() pthread_mutex_unlock(&g_lock)
#define ALOCK() pthread_mutex_lock(&g_alock)
#define AUNLOCK() pthread_mutex_unlock(&g_alock)
#define AWAIT() pthread_cond_wait(&g_acond, &g_alock)
#define AWAKE() pthread_cond_broadcast(&g_acond)
#define ATOMIC_ADD(p, n) ((void)__atomic_fetch_add((p), (n), __ATOMIC_SEQ_CST))
#define ATOMIC_READ(p) __atomic_load_n((p), __ATOMIC_SEQ_CST)
#endif

#define VDEC_MAX_SURFACES   128         /* DXVA Index7Bits */
#define VDEC_MIN_STREAM     (4u << 20)
#define VDEC_SLOTS          3
#define VDEC_REPORTS        512         /* the DXVA specifications ask for 512 status reports to be kept */
#define VDEC_TIMEOUT_MS     2000        /* mainline rkvdec's */
#define VDEC_TIMEOUT_BAD_MS 250         /* after a picture that failed: a broken stream does not hold the
                                         * decoder, which others use too, for seconds at each picture */
#define VDEC_BAD_ROW        3           /* failed pictures in a row before the decoder's state is reset */
#define VDEC_TAKEN_BACK     4           /* runs of a queued picture whose texture was taken back each time */
#define VDEC_MAX_REFS       16          /* a picture's references, H.264's the most */
#define VDEC_MAX_SIZE       8192        /* what the register builders take; sizes in bytes stay in 32 bits */

/* Pictures of more samples than this (what every codec was offered up to
 * before vdec_size_offered) share their surfaces: large_pictures(). */
#define VDEC_LARGE          (4096u * 2304u)

typedef struct vdec_buf {
    unsigned dev;               /* 0: the VDPU383/VDPU381; 981: the RK3588's AV1 decoder */
    unsigned handle;
    uint32_t dma;
    uint32_t size;
    uint8_t *cpu;
} vdec_buf;

/* A texture allocation imported into the decoder (zero copy), for the
 * process: one per export token and device, whichever decoder uses it. handle 0: the
 * import failed; tries counts the uses since, and every g_import_retry-th
 * asks for the export again (refresh) and imports it. */
typedef struct vdec_import {
    struct vdec_import *next;
    uint64_t token;
    unsigned dev;               /* as vdec_buf.dev: one texture may be imported into both decoders */
    unsigned handle, tries;
    uint32_t dma, size;
    uint8_t *fake;
    vdec_refresh_fn refresh;
    void *refresh_ctx;
} vdec_import;

/* Where and what the fake decoder writes for one picture. */
typedef struct vdec_fake_pic {
    uint8_t *dst;
    unsigned hor, ver, ten_bit, p010, idx, status;
    unsigned fails;                     /* D3D10UMD_VDEC_FAKE_FAIL: nothing but rubbish is written */
} vdec_fake_pic;

struct vdec {
    vdec_codec codec;
    vdec_options opt;
    unsigned max_w, max_h;
    unsigned width, height, hor, ver;
    unsigned frame_mbs_only, ctb;       /* H.264, HEVC: what the geometry was set up for */
    unsigned colmv_off, cdf_off, surf_size;
    vdec_buf surf[VDEC_MAX_SURFACES];
    V383_Surface vs[VDEC_MAX_SURFACES];
    /*
     * Zero copy. zc 0: not decided yet, -1: copy (V3a: each surf[] holds a
     * picture and its motion vectors), 1: hor and ver are the textures'
     * layout, surf[] holds only the co-located motion vectors (and AV1's
     * CDFs), and vs[i].dma is wherever the picture of index i was put: the
     * texture, or fb[i] when the frame's texture could not be used. tgt is
     * the next decode's target (have_tgt), in_tgt whether the picture
     * being decoded goes there.
     */
    int zc;
    vdec_buf fb[VDEC_MAX_SURFACES];
    vdec_target tgt;
    int have_tgt, in_tgt;
    vdec_import *cur_imp;
    V383_Av1Surface as[V383_AV1_MAX_SURFACES];
    vdec_buf aux, rcb, strm, colmv[2];
    unsigned aux_len;                   /* bytes of aux the builder writes (reglog) */
    /* H.264 and HEVC: the builders write the auxiliary buffer a byte at a
     * time, which in the decoder's uncached, write-combined buffer cost
     * 2.2 ms per HEVC picture on the RK3588 (A76 at 2.2 GHz); they write
     * this cached copy instead, copied whole to aux afterwards. */
    uint8_t *aux_shadow;
    unsigned pictures;
    VDPU383_RUN_IN *run_in;
    VDPU383_RUN_OUT *run_out;
    /* codec state, kept per decoder */
    V383_HevcRpsTable *rps;
    V383_Vp9State vp9;
    V381_Vp9State *vp9_381;             /* VP9 on the VDPU381 (g_ip 381) */
    V383_Av1State av1;
    /* AV1 on the RK3588's AV1 decoder (dev 981): its state and surfaces */
    unsigned dev;
    V981_Av1State *av1_981;
    V981_Av1Surface s981[V383_AV1_MAX_SURFACES];
    unsigned out_size, ref_size;
    unsigned direct981;                 /* its pictures go into the application's textures */
    /*
     * Asynchronous decode (D3D10UMD_VDEC_ASYNC, async_* below): H.264
     * and HEVC pictures that go straight into the application's texture are
     * queued to a worker thread of this decoder's instead of waited for, so
     * the next picture is prepared while the decoder runs. Each queued
     * picture needs its own auxiliary buffer, bitstream and run structures:
     * VDEC_SLOTS sets, aux, strm, run_in and run_out above being the
     * current one's. busy: queued or running. Slot 0 is the one a
     * synchronous decoder uses. pic[0] is where the picture goes, pic[1..]
     * the pictures it refers to, each pic_size bytes from that IO address:
     * what a wait for one texture looks at.
     */
    struct vdec_slot {
        vdec_buf aux, strm;
        VDPU383_RUN_IN *in;
        VDPU383_RUN_OUT *out;
        int busy;
        unsigned number, tries;         /* the picture's; runs refused because a texture was taken back */
        uint32_t pic[1 + VDEC_MAX_REFS], pic_size;
        unsigned npic, shared;
        vdec_fake_pic fake;
    } slot[VDEC_SLOTS];
    /*
     * What became of the pictures, by their number (1 and up), guarded by
     * ALOCK: st[number % VDEC_REPORTS]. told: those up to it have been in
     * vdec_get_reports(). bad_row: failed one after the other. opened: the
     * number of the picture this call decodes, 0 before it has one.
     */
    vdec_report st[VDEC_REPORTS];
    unsigned pic_count, told, bad_row, opened;
    unsigned field;                     /* the picture being decoded: vdec_report.field */
    uint32_t ref[VDEC_MAX_REFS];        /* of the picture being built (ensure_surface) */
    unsigned nref;
    /* the queue: slots in order, guarded by ALOCK */
    unsigned q[VDEC_SLOTS], q_head, q_count;
    int halt, quit, worker_up;          /* halt: the head picture's texture was taken back */
    vdec_thread worker;
    struct vdec *next;                  /* g_decoders: those with a worker */
    unsigned cur;                       /* slot[] in use for the picture being built */
    int slots_used;                     /* slots other than 0 have been set up */
    volatile unsigned async_errors;
    /* D3D10UMD_VDEC_PROFILE: where each picture's time went, us */
    struct {
        double enter, exit;             /* this picture's decode call, the last one's end */
        unsigned n, nt;                 /* pictures; those with the driver's timing */
        double app, prep, call, setup, hw, wake, drv, call_max;
    } prof;
};

static int g_state;                     /* 0 not tried, 1 available, -1 not */
static int g_path;                      /* VDEC_PATH_*, how the decoder is reached */
static int g_fake;
static int g_can_import;                /* the driver imports (interface 3, IOMMU on), or the fake */
/* Which decoder vdpu383.sys runs (VDPU383_INFO.ip, interface 5): 383 the
 * RK3576's VDPU383, 381 the RK3588's VDPU381 (H.264 only, its own
 * register file, lib/vdpu381_h264.c). The fake: D3D10UMD_VDEC_FAKE_IP. */
static unsigned g_ip = 383;
/* The RK3588's AV1 decoder: -1 not asked yet, 0 absent, 1 there (only with
 * g_ip 381). The fake: D3D10UMD_VDEC_FAKE_AV1D=1. */
static int g_av1d = -1;
static int g_av1d_import;               /* and it imports textures (its IOMMU on) */
static int g_zc_env = -1;               /* D3D10UMD_VDEC_ZEROCOPY: -1 unset, 0 off, 1 on */
static unsigned g_import_retry = 64;    /* D3D10UMD_VDEC_IMPORT_RETRY */
static unsigned g_fake_import_fail;     /* D3D10UMD_VDEC_FAKE_IMPORT_FAIL: the fake refuses this many imports */
static unsigned g_fake_delay_us;        /* D3D10UMD_VDEC_FAKE_DELAY_US: a picture of the fake takes this long */
static unsigned g_fake_fail;            /* D3D10UMD_VDEC_FAKE_FAIL=n: every n-th picture of a decoder fails */
static int g_fake_no_wait;              /* D3D10UMD_VDEC_FAKE_NO_WAIT: the waits for one texture return at once,
                                         * so that a test can show it would see one that is missing */
static int g_fake_any_layout;           /* D3D10UMD_VDEC_FAKE_EXPORT: a software renderer's textures as targets,
                                         * whose rows and slices are not aligned as the decoder needs */
static vdec_import *g_imports;
static uint32_t g_fake_dma = 0x10000000u;
static vdec_stats g_stats;
static FILE *g_reglog;
/* the escape to maliwddm (VDEC_PATH_KMD): D3DKMTEscape on a device of our
 * own, or a test's (vdec_set_escape) */
static vdec_escape_fn g_escape;
static void *g_escape_ctx;
static int g_escape_test;
#ifdef _WIN32
static HANDLE g_dev = INVALID_HANDLE_VALUE;
static HANDLE g_dev981 = INVALID_HANDLE_VALUE;     /* \\.\VPU981, VDEC_PATH_DIRECT */
#endif

static const char *const codec_names[VDEC_CODEC_COUNT] = { "h264", "hevc", "vp9", "av1" };

static unsigned align_up(unsigned v, unsigned a)
{
    return (v + a - 1) & ~(a - 1);
}

static void set_err(char *err, size_t errlen, const char *fmt, unsigned a, unsigned b)
{
    if (err && errlen)
        snprintf(err, errlen, fmt, a, b);
}

/* microseconds, for D3D10UMD_VDEC_PROFILE */
static double now_us(void)
{
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER t;

    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1e6 / (double)f.QuadPart;
#else
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
#endif
}

static unsigned bad_row(vdec *d);
static void reset_state(vdec *d);

static int g_profile = -1;              /* D3D10UMD_VDEC_PROFILE set: 1 */

/* A picture comes: the start of its time, and a decoder whose last ones all
 * failed starts afresh. */
static void picture_enter(vdec *d)
{
    if (g_profile < 0) {
        const char *v = getenv("D3D10UMD_VDEC_PROFILE");
        g_profile = v && v[0] ? 1 : 0;
    }
    if (g_profile && d)
        d->prof.enter = now_us();
    if (d) {
        d->opened = 0;
        d->field = 0;
        if (bad_row(d) >= VDEC_BAD_ROW)
            reset_state(d);
    }
}

static int env_fake(void)
{
    const char *v = getenv("D3D10UMD_VDEC_FAKE");
    return v && v[0] == '1';
}

/* ---------------------------------------------------------- transport */

/*
 * How the decoder is reached (vdec_stats.path):
 *
 *   VDEC_PATH_KMD     through maliwddm (vdec_kmd.h): each call an escape on a
 *                     D3D device of this process's own, made in a session of
 *                     vdpu383.sys the KMD opened for that device. The default;
 *                     no handle to \\.\VDPU383 is needed, so it works in a
 *                     sandbox (Chromium's GPU process) with UserAccess 0.
 *   VDEC_PATH_DIRECT  \\.\VDPU383 opened by this process (vdpu383.sys
 *                     UserAccess 1 or 2): when the KMD path is off (UmdVideoKmd
 *                     0) or not there (an older maliwddm), or with
 *                     D3D10UMD_VDEC_PATH=direct.
 *   VDEC_PATH_MEM     the fake without a KMD: ordinary memory (CI).
 *
 * D3D10UMD_VDEC_PATH=kmd allows only the first.
 */
void vdec_set_escape(vdec_escape_fn fn, void *ctx)
{
    g_escape = fn;
    g_escape_ctx = ctx;
    g_escape_test = fn != NULL;
}

/* An NTSTATUS as the Win32 error DeviceIoControl would have given. */
static unsigned nt_to_win32(long st)
{
    switch ((unsigned long)st) {
    case 0xC0000225ul: return 1168;     /* STATUS_NOT_FOUND: ERROR_NOT_FOUND */
    case 0xC000000Dul: return 87;       /* STATUS_INVALID_PARAMETER */
    case 0xC000009Aul: return 1450;     /* STATUS_INSUFFICIENT_RESOURCES: ERROR_NO_SYSTEM_RESOURCES */
    case 0xC0000017ul: return 8;        /* STATUS_NO_MEMORY: ERROR_NOT_ENOUGH_MEMORY */
    case 0xC0000008ul: return 6;        /* STATUS_INVALID_HANDLE */
    case 0xC0000022ul: return 5;        /* STATUS_ACCESS_DENIED */
    case 0xC00000BBul: return 50;       /* STATUS_NOT_SUPPORTED */
    case 0xC0000023ul: return 122;      /* STATUS_BUFFER_TOO_SMALL: ERROR_INSUFFICIENT_BUFFER */
    case 0xC0000043ul: return 32;       /* STATUS_SHARING_VIOLATION */
    case 0xC00000CEul: return 1450;     /* STATUS_TOO_MANY_SESSIONS */
    case 0xC0000184ul: return 1;        /* STATUS_INVALID_DEVICE_STATE */
    default: return 31;                 /* ERROR_GEN_FAILURE */
    }
}

static unsigned g_kmd_calls;

/* One call through maliwddm: 1 on success with *got bytes in out, else 0
 * and the Win32 error in *error. */
static int kmd_call(unsigned version, unsigned code, const void *in, unsigned in_size, void *out,
                    unsigned out_size, unsigned *got, unsigned *error)
{
    VDEC_KMD_CALL *c;
    long st;
    int ok = 0;

    *got = 0;
    *error = 31;
    if (!g_escape || in_size > VDEC_KMD_DATA || out_size > VDEC_KMD_DATA)
        return 0;
    c = (VDEC_KMD_CALL *)calloc(1, sizeof(*c));
    if (!c) {
        *error = 8;
        return 0;
    }
    c->Code = MW_ESCAPE_VDEC_CALL;
    c->Version = version;
    c->Ioctl = code;
    c->InSize = in_size;
    c->OutSize = out_size;
    if (in_size)
        memcpy(c->Data, in, in_size);
    ATOMIC_ADD(&g_kmd_calls, 1);
    st = g_escape(g_escape_ctx, 1, c, (unsigned)sizeof(*c));
    if (st < 0)
        *error = nt_to_win32(st);
    else if (c->Magic != VDEC_KMD_MAGIC)
        *error = 31;
    else if (c->Status < 0)
        *error = nt_to_win32(c->Status);
    else {
        unsigned n = c->Returned < out_size ? c->Returned : out_size;
        if (n)
            memcpy(out, c->Data, n);
        *got = n;
        *error = 0;
        ok = 1;
    }
    free(c);
    return ok;
}

/* maliwddm's counters (VDEC_KMD_PROBE), on any adapter handle: 1 when the
 * KMD answers and its path is on. */
static int kmd_probe(VDEC_KMD_COUNTERS *k)
{
    VDEC_KMD_CALL *c = (VDEC_KMD_CALL *)calloc(1, sizeof(*c));
    int ok = 0;

    memset(k, 0, sizeof(*k));
    if (!c || !g_escape) {
        free(c);
        return 0;
    }
    c->Code = MW_ESCAPE_VDEC_CALL;
    c->Version = VDEC_KMD_VERSION;
    c->Ioctl = VDEC_KMD_PROBE;
    c->OutSize = (unsigned)sizeof(*k);
    if (g_escape(g_escape_ctx, 0, c, (unsigned)sizeof(*c)) >= 0 && c->Magic == VDEC_KMD_MAGIC &&
        c->Returned >= sizeof(*k)) {
        memcpy(k, c->Data, sizeof(*k));
        ok = k->On != 0;
    }
    free(c);
    return ok;
}

#ifdef _WIN32
/*
 * D3DKMT for VDEC_PATH_KMD: maliwddm's adapter (the one that answers
 * VDEC_KMD_PROBE with the path on) and a device of our own on it, made
 * once and kept for the life of the process: the KMD's session of
 * vdpu383.sys lives as long as the device, and dxgkrnl destroys it when
 * the process exits.
 */
typedef LONG (APIENTRY *vdec_kmt_fn)(void *);
static struct {
    vdec_kmt_fn enum2, create_device, escape, close_adapter;
    D3DKMT_HANDLE adapter, device;
} g_kmt;

static vdec_kmt_fn kmt_get(const char *name)
{
    HMODULE g = GetModuleHandleA("gdi32.dll");

    if (!g)
        g = LoadLibraryA("gdi32.dll");
    return g ? (vdec_kmt_fn)(void *)GetProcAddress(g, name) : NULL;
}

static long kmt_escape(void *ctx, int with_device, void *data, unsigned size)
{
    D3DKMT_ESCAPE e;

    (void)ctx;
    memset(&e, 0, sizeof(e));
    e.hAdapter = g_kmt.adapter;
    e.hDevice = with_device ? g_kmt.device : 0;
    e.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    e.pPrivateDriverData = data;
    e.PrivateDriverDataSize = size;
    return (long)g_kmt.escape(&e);
}

static int kmt_open(void)
{
    D3DKMT_ADAPTERINFO info[16];
    D3DKMT_ENUMADAPTERS2 en;
    D3DKMT_CREATEDEVICE cd;
    D3DKMT_HANDLE chosen = 0;
    VDEC_KMD_COUNTERS k;
    ULONG i;

    g_kmt.enum2 = kmt_get("D3DKMTEnumAdapters2");
    g_kmt.create_device = kmt_get("D3DKMTCreateDevice");
    g_kmt.escape = kmt_get("D3DKMTEscape");
    g_kmt.close_adapter = kmt_get("D3DKMTCloseAdapter");
    if (!g_kmt.enum2 || !g_kmt.create_device || !g_kmt.escape)
        return 0;
    memset(&en, 0, sizeof(en));
    en.NumAdapters = 16;
    en.pAdapters = info;
    if (g_kmt.enum2(&en) < 0)
        return 0;
    vdec_set_escape(kmt_escape, NULL);
    g_escape_test = 0;
    for (i = 0; i < en.NumAdapters; i++) {
        if (!chosen) {
            g_kmt.adapter = info[i].hAdapter;
            if (kmd_probe(&k)) {
                memset(&cd, 0, sizeof(cd));
                cd.hAdapter = info[i].hAdapter;
                if (g_kmt.create_device(&cd) >= 0 && cd.hDevice) {
                    g_kmt.device = cd.hDevice;
                    chosen = info[i].hAdapter;
                    continue;           /* this adapter stays open */
                }
            }
        }
        if (g_kmt.close_adapter) {
            D3DKMT_CLOSEADAPTER ca;
            ca.hAdapter = info[i].hAdapter;
            (void)g_kmt.close_adapter(&ca);
        }
    }
    g_kmt.adapter = chosen;
    if (!chosen) {
        vdec_set_escape(NULL, NULL);
        return 0;
    }
    return 1;
}
#endif

/* One vdpu383.sys call, by the path in use: 1 on success. The Win32 error
 * of a failure in g_last_error. */
static VDEC_TLS unsigned g_last_error;

static int dev_call_on(unsigned dev, unsigned code, const void *in, unsigned in_size, void *out,
                       unsigned out_size, unsigned *got)
{
    unsigned n = 0;

    if (g_path == VDEC_PATH_KMD) {
        int ok = kmd_call(dev == 981 ? VDEC_KMD_VERSION_VPU981 : VDEC_KMD_VERSION, code, in, in_size, out,
                          out_size, &n, &g_last_error);
        if (got)
            *got = n;
        return ok;
    }
#ifdef _WIN32
    if (g_path == VDEC_PATH_DIRECT) {
        DWORD d = 0;
        HANDLE h = g_dev;
        if (dev == 981) {
            if (g_dev981 == INVALID_HANDLE_VALUE)
                g_dev981 = CreateFileW(VPU981_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0,
                                       NULL);
            h = g_dev981;
            if (h == INVALID_HANDLE_VALUE) {
                g_last_error = (unsigned)GetLastError();
                return 0;
            }
        }
        if (!DeviceIoControl(h, code, (void *)in, in_size, out, out_size, &d, NULL)) {
            g_last_error = (unsigned)GetLastError();
            return 0;
        }
        if (got)
            *got = (unsigned)d;
        return 1;
    }
#endif
    (void)dev; (void)in; (void)in_size; (void)out; (void)out_size;
    g_last_error = 31;
    return 0;
}

static int dev_call(unsigned code, const void *in, unsigned in_size, void *out, unsigned out_size,
                    unsigned *got)
{
    return dev_call_on(0, code, in, in_size, out, out_size, got);
}

/* Is the RK3588's AV1 decoder there (vdpu383.sys ip 981, interface 7)?
 * Asked once, when an AV1 decoder is first wanted. */
static int av1d_available(void)
{
    if (g_ip != 381)
        return 0;
    if (g_av1d < 0) {
        g_av1d = 0;
        if (g_path == VDEC_PATH_MEM) {
            const char *v = getenv("D3D10UMD_VDEC_FAKE_AV1D");
            g_av1d = v && v[0] == '1';
            g_av1d_import = g_av1d;
        } else {
            VDPU383_INFO info;
            unsigned got = 0;

            memset(&info, 0, sizeof(info));
            if (dev_call_on(981, IOCTL_VDPU383_GET_INFO, NULL, 0, &info, sizeof(info), &got) &&
                got >= offsetof(VDPU383_INFO, ip) + sizeof(info.ip) && info.interface_version >= 7 &&
                info.ip == 981) {
                g_av1d = 1;
                g_av1d_import = info.iommu != 0;
            }
        }
    }
    return g_av1d == 1;
}

static void read_info(void)
{
    VDPU383_INFO info;
    unsigned got = 0;

    memset(&info, 0, sizeof(info));
    if (dev_call(IOCTL_VDPU383_GET_INFO, NULL, 0, &info, sizeof(info), &got) &&
        got >= offsetof(VDPU383_INFO, iommu) + sizeof(info.iommu))
        g_can_import = info.interface_version >= 3 && info.iommu;
    /* an older driver (interface 4 and below) runs only the VDPU383 */
    if (got >= offsetof(VDPU383_INFO, ip) + sizeof(info.ip) && info.interface_version >= 5 && info.ip == 381)
        g_ip = 381;
    g_stats.ip = g_ip;
}

static void fake_ip(void)
{
    const char *v = getenv("D3D10UMD_VDEC_FAKE_IP");

    g_ip = v && atoi(v) == 381 ? 381 : 383;
    g_stats.ip = g_ip;
}

int vdec_available(void)
{
    GLOCK();
    if (g_state == 0) {
        const char *log = getenv("D3D10UMD_VDEC_REGLOG");
        const char *path = getenv("D3D10UMD_VDEC_PATH");
        int want_kmd = !(path && !strcmp(path, "direct"));
        int want_direct = !(path && !strcmp(path, "kmd"));

        if (log && log[0])
            g_reglog = fopen(log, "ab");
        g_fake = env_fake();
        g_stats.fake = (unsigned)g_fake;
        {
            const char *zc = getenv("D3D10UMD_VDEC_ZEROCOPY");
            const char *rt = getenv("D3D10UMD_VDEC_IMPORT_RETRY");
            const char *ff = getenv("D3D10UMD_VDEC_FAKE_IMPORT_FAIL");
            const char *fd = getenv("D3D10UMD_VDEC_FAKE_DELAY_US");
            const char *fp = getenv("D3D10UMD_VDEC_FAKE_FAIL");
            const char *nw = getenv("D3D10UMD_VDEC_FAKE_NO_WAIT");
            const char *fe = getenv("D3D10UMD_VDEC_FAKE_EXPORT");
            if (g_fake && fp && atoi(fp) > 0)
                g_fake_fail = (unsigned)atoi(fp);
            g_fake_no_wait = g_fake && nw && nw[0] == '1';
            g_fake_any_layout = g_fake && !g_escape_test && fe && fe[0] == '1';
            if (fd && atoi(fd) > 0)
                g_fake_delay_us = (unsigned)atoi(fd);
            if (zc && (zc[0] == '0' || zc[0] == '1'))
                g_zc_env = zc[0] - '0';
            if (rt && atoi(rt) > 0)
                g_import_retry = (unsigned)atoi(rt);
            if (ff && atoi(ff) > 0)
                g_fake_import_fail = (unsigned)atoi(ff);
        }
        g_state = -1;
        if (g_escape_test) {
            /* a test's KMD (tests/vdec-host): the fake pattern, if asked,
             * behind every call and check of the real path */
            VDEC_KMD_COUNTERS k;
            if (kmd_probe(&k)) {
                g_path = VDEC_PATH_KMD;
                g_state = 1;
                read_info();
            }
        } else if (g_fake) {
            g_path = VDEC_PATH_MEM;
            g_state = 1;
            g_can_import = 1;
            fake_ip();
        } else {
#ifdef _WIN32
            if (want_kmd && kmt_open()) {
                g_path = VDEC_PATH_KMD;
                g_state = 1;
                read_info();
            }
            if (g_state != 1 && want_direct) {
                g_dev = CreateFileW(VDPU383_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                                    OPEN_EXISTING, 0, NULL);
                if (g_dev != INVALID_HANDLE_VALUE) {
                    g_path = VDEC_PATH_DIRECT;
                    g_state = 1;
                    read_info();
                }
            }
#else
            (void)want_kmd;
            (void)want_direct;
#endif
        }
        g_stats.path = (unsigned)g_path;
    }
    GUNLOCK();
    return g_state == 1;
}

int vdec_ten_bit_possible(void)
{
    return vdec_available() && (g_ip == 381 || g_ip == 383);
}

/* Row pitch of a 10-bit (NV15) surface: MPP's odd multiple of 256 bytes on
 * the VDPU381 (a 64-aligned pitch decodes 352-wide VP9 wrong there), the
 * row's bytes rounded up to 64 on the VDPU383 (vdpu383test's, bit exact on
 * the TaishanPi 3M: VP9 profile 2 and AV1 10 bit, 2026-11-25). */
static unsigned nv15_pitch(unsigned width, unsigned codec)
{
    return g_ip == 381 ? v381_nv15_hor_stride(width, codec) : ((width * 10 + 7) / 8 + 63) & ~63u;
}

/*
 * NV15 to P010, fast. The decoder's surfaces are mapped write-combined
 * (Normal non-cacheable, vdpu383_ioctl.h): every CPU load from them goes to
 * DRAM on its own. v38x_nv15_row_to_p010 reads them a byte at a time, five
 * loads per four samples, about 3.9 million uncached loads for a 1080p
 * picture: ~60 ms on the board (TaishanPi 4M, 15 fps). So a row is read in
 * pieces of NV15_CHUNK samples, each copied into a cached buffer on the
 * stack with 16-byte loads (64 bytes per step on ARM64), and unpacked from
 * there: with NEON 16 samples (20 bytes) per step, two table lookups put
 * each sample's two bytes in a 16-bit lane, a shift per lane moves the
 * sample to bits 6..15 and a mask clears the rest; elsewhere, and for the
 * last samples of a row, v38x_nv15_row_to_p010 on the cached copy. The
 * destination is written front to back in whole vectors. Bit exact with
 * v38x_nv15_to_p010 (tests/vdec-host --nv15).
 */
#define NV15_CHUNK 2048u                /* samples, a multiple of 16: 2560 bytes */

/* len bytes from the mapping to dst (cached) */
static void nv15_stage(uint8_t *dst, const uint8_t *src, size_t len)
{
#ifdef VDEC_NV15_NEON
    for (; len >= 64; len -= 64, src += 64, dst += 64) {
        uint8x16_t a = vld1q_u8(src), b = vld1q_u8(src + 16), c = vld1q_u8(src + 32), d = vld1q_u8(src + 48);

        vst1q_u8(dst, a);
        vst1q_u8(dst + 16, b);
        vst1q_u8(dst + 32, c);
        vst1q_u8(dst + 48, d);
    }
    for (; len >= 16; len -= 16, src += 16, dst += 16)
        vst1q_u8(dst, vld1q_u8(src));
#endif
    if (len)
        memcpy(dst, src, len);
}

/* n samples from the cached copy s (readable 32 bytes past its end) */
static void nv15_unpack(const uint8_t *s, uint16_t *d, unsigned n)
{
    unsigned i = 0;
#ifdef VDEC_NV15_NEON
    static const uint8_t pick[16] = { 0, 1, 1, 2, 2, 3, 3, 4, 5, 6, 6, 7, 7, 8, 8, 9 };
    static const int16_t left[8] = { 6, 4, 2, 0, 6, 4, 2, 0 };
    const uint8x16_t t = vld1q_u8(pick);
    const int16x8_t sh = vld1q_s16(left);
    const uint16x8_t m = vdupq_n_u16(0xFFC0);

    for (; i + 16 <= n; i += 16, s += 20) {
        uint16x8_t lo = vreinterpretq_u16_u8(vqtbl1q_u8(vld1q_u8(s), t));
        uint16x8_t hi = vreinterpretq_u16_u8(vqtbl1q_u8(vld1q_u8(s + 10), t));

        vst1q_u16(d + i, vandq_u16(vshlq_u16(lo, sh), m));
        vst1q_u16(d + i + 8, vandq_u16(vshlq_u16(hi, sh), m));
    }
#endif
    if (i < n)
        v38x_nv15_row_to_p010(s, d + i, n - i);
}

/* One row of n samples; avail: bytes readable at src (the row pitch). */
static void nv15_row_fast(const uint8_t *src, size_t avail, uint16_t *dst, unsigned n, uint8_t *scratch)
{
    unsigned done = 0;

    while (done < n) {
        unsigned k = n - done < NV15_CHUNK ? n - done : NV15_CHUNK;
        size_t off = (size_t)done / 4 * 5, need = ((size_t)k * 10 + 7) / 8, len = (need + 15) & ~(size_t)15;

        if (len > avail - off)
            len = avail - off;
        nv15_stage(scratch, src + off, len);
        nv15_unpack(scratch, dst + done, k);
        done += k;
    }
}

/* v38x_nv15_to_p010's arguments; the caller has checked them. */
static void nv15_to_p010_fast(const uint8_t *src, unsigned src_stride, unsigned src_height, uint8_t *dst,
                              unsigned dst_stride, unsigned dst_height, unsigned width, unsigned height)
{
    uint8_t raw[NV15_CHUNK / 4 * 5 + 64 + 32];
    uint8_t *scratch = (uint8_t *)(((uintptr_t)raw + 63) & ~(uintptr_t)63);
    unsigned y;

    for (y = 0; y < height; y++)
        nv15_row_fast(src + (size_t)y * src_stride, src_stride, (uint16_t *)(void *)(dst + (size_t)y * dst_stride),
                      width, scratch);
    src += (size_t)src_stride * src_height;
    dst += (size_t)dst_stride * dst_height;
    for (y = 0; y < height / 2; y++)
        nv15_row_fast(src + (size_t)y * src_stride, src_stride, (uint16_t *)(void *)(dst + (size_t)y * dst_stride),
                      width, scratch);
}

int vdec_picture_to_p010(const vdec_picture *pic, uint8_t *dst, unsigned dst_stride, unsigned dst_rows,
                         unsigned width, unsigned height)
{
    if (!pic || !pic->data || pic->in_target || pic->format != VDEC_FMT_NV15 || !dst || (width & 1) ||
        (height & 1) || width > ((pic->width + 1) & ~1u) || height > ((pic->height + 1) & ~1u) ||
        (width + 3) / 4 * 5 > pic->stride || height > pic->luma_rows ||
        (unsigned long long)width * 2 > dst_stride || height > dst_rows)
        return -1;
    nv15_to_p010_fast(pic->data, pic->stride, pic->luma_rows, dst, dst_stride, dst_rows, width, height);
    return 0;
}

int vdec_codec_available(vdec_codec codec)
{
    int ok;

    if (!vdec_available())
        return 0;
    if (g_ip != 381)
        return 1;
    if (codec != VDEC_CODEC_AV1)
        return 1;
    GLOCK();
    ok = av1d_available();
    GUNLOCK();
    return ok;
}

/* ------------------------------------------------------------ buffers */

static void count_mem(int64_t bytes)
{
    GLOCK();
    g_stats.mem += (uint64_t)bytes;
    if (g_stats.mem > g_stats.mem_peak)
        g_stats.mem_peak = g_stats.mem;
    GUNLOCK();
}

static int buf_alloc_on(unsigned dev, uint32_t size, vdec_buf *b)
{
    memset(b, 0, sizeof(*b));
    b->dev = dev;
    size = align_up(size, 4096);
    if (g_path == VDEC_PATH_MEM) {
        b->cpu = (uint8_t *)calloc(1, size);
        if (!b->cpu)
            return -1;
        b->handle = 1;
        b->size = size;
        GLOCK();
        b->dma = g_fake_dma;
        g_fake_dma += size + 4096;
        GUNLOCK();
        count_mem(b->size);
        return 0;
    }
    {
        VDPU383_ALLOC_IN in;
        VDPU383_ALLOC_OUT out;
        unsigned got = 0;

        in.size = size;
        memset(&out, 0, sizeof(out));
        if (!dev_call_on(dev, IOCTL_VDPU383_ALLOC, &in, sizeof(in), &out, sizeof(out), &got) || got < sizeof(out))
            return -1;
        b->handle = out.handle;
        b->dma = out.dma;
        b->size = out.size;
        b->cpu = (uint8_t *)(uintptr_t)out.user_va;
        if (out.flags & VDPU383_ALLOC_IOVA) {
            GLOCK();
            g_stats.iommu = 1;
            GUNLOCK();
        }
        count_mem(b->size);
        return 0;
    }
}

static int buf_alloc(uint32_t size, vdec_buf *b)
{
    return buf_alloc_on(0, size, b);
}

static void buf_free(vdec_buf *b)
{
    if (!b->handle)
        return;
    count_mem(-(int64_t)b->size);
    if (g_path == VDEC_PATH_MEM) {
        free(b->cpu);
    } else {
        VDPU383_FREE_IN in;
        in.handle = b->handle;
        (void)dev_call_on(b->dev, IOCTL_VDPU383_FREE, &in, sizeof(in), NULL, 0, NULL);
    }
    memset(b, 0, sizeof(*b));
}

static int buf_alloc_zero_on(unsigned dev, uint32_t size, vdec_buf *b)
{
    if (buf_alloc_on(dev, size, b))
        return -1;
    memset(b->cpu, 0, b->size);
    return 0;
}

static int buf_alloc_zero(uint32_t size, vdec_buf *b)
{
    if (buf_alloc(size, b))
        return -1;
    memset(b->cpu, 0, b->size);
    return 0;
}

static void async_drain(vdec *d);
static void async_wait_others(vdec *d, uint32_t dma, uint32_t size);
static void count_error(void);
static void picture_done(vdec *d, unsigned number, unsigned run_result);

static void free_surfaces(vdec *d)
{
    unsigned i;

    async_drain(d);

    for (i = 0; i < VDEC_MAX_SURFACES; i++) {
        buf_free(&d->surf[i]);
        buf_free(&d->fb[i]);
        d->vs[i].dma = 0;
        d->vs[i].colmv_dma = 0;
        if (i < V383_AV1_MAX_SURFACES) {
            memset(&d->as[i], 0, sizeof(d->as[i]));
            memset(&d->s981[i], 0, sizeof(d->s981[i]));
        }
    }
    buf_free(&d->rcb);
    d->width = d->height = 0;
}

/* The bitstream buffer, at least need bytes, of which [keep, need) are
 * zeroed: the caller copies keep bytes of its own over the start. (The
 * buffer is write-combined: the bytes about to be written are not written
 * twice.) */
static int stream_room(vdec *d, unsigned need, unsigned keep, char *err, size_t errlen)
{
    if (need > d->strm.size) {
        buf_free(&d->strm);
        if (buf_alloc_on(d->dev, need > VDEC_MIN_STREAM ? need : VDEC_MIN_STREAM, &d->strm)) {
            set_err(err, errlen, "bitstream buffer (%u bytes) not allocated", need, 0);
            return -1;
        }
    }
    if (keep > need)
        keep = need;
    memset(d->strm.cpu + keep, 0, need - keep);
    return 0;
}

static int target_fits(const vdec *d, unsigned hor, unsigned ver, unsigned rows_align);

static int large_pictures(const vdec *d)
{
    return d->width * d->height > VDEC_LARGE;
}

/* H.264 and HEVC: the geometry of this picture; a change drops every
 * surface. Surfaces as vdpu383test's: luma stride 64-aligned, chroma right
 * after the luma, co-located motion vectors behind room for 4:2:2. */
static int setup_geometry(vdec *d, unsigned w, unsigned h, unsigned key, unsigned colmv, unsigned rcb,
                          char *err, size_t errlen)
{
    if (d->width == w && d->height == h && d->frame_mbs_only == key && d->rcb.handle)
        return 0;
    if (w > d->max_w || h > d->max_h) {
        set_err(err, errlen, "picture %ux%u is larger than the decoder", w, h);
        return -1;
    }
    free_surfaces(d);
    d->width = w;
    d->height = h;
    d->frame_mbs_only = key;
    /* 10 bit: NV15 rows */
    d->hor = d->opt.ten_bit ? nv15_pitch(w, V381_NV15_HEVC) : align_up(w, 64);
    d->ver = align_up(h, 16);
    /* Zero copy decided for each stream geometry, from the texture of its
     * first picture: the surfaces' layout becomes the texture's. Rows as
     * MPP gives the VDPU383 (SLOTS_VER_ALIGN): H.264 16, HEVC 8, so
     * Chromium's 1080-row HEVC textures fit. */
    if (d->codec == VDEC_CODEC_HEVC)
        d->zc = target_fits(d, d->hor, align_up(h, 8), 8) ? 1 : -1;
    else
        d->zc = target_fits(d, d->hor, d->ver, 16) ? 1 : -1;
    if (d->zc == 1) {
        d->hor = d->tgt.stride;
        d->ver = d->tgt.luma_rows;
        d->colmv_off = 0;
        d->surf_size = align_up(colmv, 4096);
    } else {
        d->colmv_off = align_up(d->hor * d->ver * 2, 4096);
        d->surf_size = d->colmv_off + align_up(colmv, 4096);
    }
    if (buf_alloc_zero(rcb + 4096, &d->rcb)) {
        set_err(err, errlen, "row buffer (%u bytes) not allocated", rcb, 0);
        return -1;
    }
    return 0;
}

static void set_picture(vdec *d, unsigned i, uint32_t dma)
{
    d->vs[i].dma = dma;
    if (i < V383_AV1_MAX_SURFACES)
        d->as[i].dma = dma;
}

/* Zero copy: the memory of surface i that is not the picture. */
static void set_meta(vdec *d, unsigned i)
{
    uint32_t m = d->surf[i].dma;

    d->vs[i].colmv_dma = d->codec == VDEC_CODEC_VP9 || !m ? 0 : m + d->colmv_off;
    if (i < V383_AV1_MAX_SURFACES) {
        d->as[i].colmv_dma = m ? m + d->colmv_off : 0;
        d->as[i].cdf_dma = m ? m + d->cdf_off : 0;
    }
}

/*
 * H.264 and HEVC, large pictures: before surface idx is decoded into, the
 * memory of a surface that is not a reference any more. A player goes round
 * all the slices of its texture (Media Foundation 12 to 16 of them for 3
 * references), and what the decoder keeps beside each, the motion vectors
 * for later pictures (13.7 MB on the VDPU383 at 4500x3000), would be there
 * once for each slice. With this it is there for the references, the
 * picture being decoded and no more. in_use: the surface indices the
 * picture names, a bit each; DXVA lists every picture that may still be
 * referred to, not only this one's. What was in the memory is read by
 * nobody: queued pictures run in order, so those that read it are done when
 * this one is decoded.
 */
static void take_over(vdec *d, unsigned idx, const uint32_t *in_use)
{
    unsigned i;

    if (!large_pictures(d) || idx >= VDEC_MAX_SURFACES || d->surf[idx].handle)
        return;
    for (i = 0; i < VDEC_MAX_SURFACES; i++) {
        if (i == idx || !d->surf[i].handle || (in_use[i / 32] >> (i % 32) & 1))
            continue;
        d->surf[idx] = d->surf[i];
        memset(&d->surf[i], 0, sizeof(d->surf[i]));
        /* the decoder's own picture there, if its texture could not be
         * used, goes along */
        if (d->fb[i].handle && !d->fb[idx].handle) {
            d->fb[idx] = d->fb[i];
            memset(&d->fb[i], 0, sizeof(d->fb[i]));
        }
        d->vs[i].dma = d->vs[i].colmv_dma = 0;
        d->vs[idx].dma = d->zc == 1 ? 0 : d->surf[idx].dma;
        d->vs[idx].colmv_dma = d->surf[idx].dma + d->colmv_off;
        return;
    }
}

/* Surface i, there to be decoded into or read as a reference. With zero
 * copy, picture says whether it needs a picture now (a reference that was
 * never decoded: a zeroed one of its own, so every address is a buffer of
 * ours); the current picture's place is chosen by place_current. */
static int ensure_surface_pic(vdec *d, unsigned i, int picture, char *err, size_t errlen)
{
    if (i >= VDEC_MAX_SURFACES) {
        set_err(err, errlen, "surface index %u out of range", i, 0);
        return -1;
    }
    if (d->zc == 1) {
        if (d->surf_size && !d->surf[i].handle) {
            if (buf_alloc_zero(d->surf_size, &d->surf[i])) {
                set_err(err, errlen, "surface %u (%u bytes) not allocated", i, d->surf_size);
                return -1;
            }
            set_meta(d, i);
        }
        if (picture && !d->vs[i].dma) {
            if (buf_alloc_zero(d->hor * d->ver * 3 / 2, &d->fb[i])) {
                set_err(err, errlen, "surface %u picture (%u bytes) not allocated", i, d->hor * d->ver * 3 / 2);
                return -1;
            }
            set_picture(d, i, d->fb[i].dma);
        }
        return 0;
    }
    if (d->surf[i].handle)
        return 0;
    if (buf_alloc_zero(d->surf_size, &d->surf[i])) {
        set_err(err, errlen, "surface %u (%u bytes) not allocated", i, d->surf_size);
        return -1;
    }
    d->vs[i].dma = d->surf[i].dma;
    d->vs[i].colmv_dma = d->codec == VDEC_CODEC_VP9 ? 0 : d->surf[i].dma + d->colmv_off;
    if (i < V383_AV1_MAX_SURFACES) {
        d->as[i].dma = d->surf[i].dma;
        d->as[i].colmv_dma = d->surf[i].dma + d->colmv_off;
        d->as[i].cdf_dma = d->surf[i].dma + d->cdf_off;
    }
    return 0;
}

/* Surface i as a reference of the picture being built. */
static int ensure_surface(vdec *d, unsigned i, char *err, size_t errlen)
{
    if (ensure_surface_pic(d, i, 1, err, errlen))
        return -1;
    if (d->nref < VDEC_MAX_REFS)
        d->ref[d->nref++] = d->vs[i].dma;
    return 0;
}

/* ------------------------------------------------------ zero copy */

/* Can the next target hold a picture laid out hor x ver (at least), rows
 * aligned to rows_align? Then it becomes every surface's layout. */
static int target_fits(const vdec *d, unsigned hor, unsigned ver, unsigned rows_align)
{
    const vdec_target *t = &d->tgt;
    const unsigned pitch = g_fake_any_layout ? 16 : 64, start = g_fake_any_layout ? 16 : 256;

    if (g_fake_any_layout)
        hor = align_up(d->width ? d->width : d->max_w, 16);
    /* 10 bit: the texture is P010, the decoder writes NV15 */
    if (!d->have_tgt || !t->token || !g_can_import || d->opt.no_zero_copy || d->opt.ten_bit || g_zc_env == 0)
        return 0;
    return t->stride % pitch == 0 && t->stride >= hor && t->stride <= 16384 && t->luma_rows >= ver &&
           t->luma_rows % rows_align == 0 && t->luma_rows <= 16384 && t->offset % start == 0 &&
           t->offset + (uint64_t)t->stride * t->luma_rows * 3 / 2 <= (uint64_t)t->pages * 4096;
}

/* A new import of token's pages into im (the fake's, or
 * IOCTL_VDPU383_IMPORT); 1 when made. g_lock held. */
static int import_try(vdec_import *im, uint64_t token, unsigned pages)
{
    g_stats.last_import_pages = pages;
    if (g_path == VDEC_PATH_MEM) {
        if (g_fake_import_fail) {
            g_fake_import_fail--;
            g_stats.last_import_error = 1168;   /* ERROR_NOT_FOUND, as STATUS_NOT_FOUND comes back */
            return 0;
        }
        im->handle = 1;
        im->dma = g_fake_dma;
        im->size = pages * 4096u;
        g_fake_dma += im->size + 4096;
        return 1;
    }
    {
        VDPU383_IMPORT_IN in;
        VDPU383_IMPORT_OUT out;
        unsigned got = 0;

        memset(&in, 0, sizeof(in));
        memset(&out, 0, sizeof(out));
        in.token = token;
        in.pages = pages;
        if (dev_call_on(im->dev, IOCTL_VDPU383_IMPORT, &in, sizeof(in), &out, sizeof(out), &got)) {
            if (got >= sizeof(out) && out.handle) {
                im->handle = out.handle;
                im->dma = out.dma;
                im->size = out.size;
                return 1;
            }
            g_stats.last_import_error = 0xFFFFFFFFu;    /* succeeded with no import */
        } else {
            g_stats.last_import_error = g_last_error;
        }
    }
    return 0;
}

/* The import of the target's allocation, made on first use. NULL when the
 * driver refuses it; then asked again every g_import_retry-th use, with
 * the export asked for again first (maliwddm makes a new one if the old
 * one ended: the pages went away between the export and the import). */
static vdec_import *import_get(const vdec_target *t, unsigned dev)
{
    vdec_import *im;

    GLOCK();
    for (im = g_imports; im; im = im->next)
        if (im->token == t->token && im->dev == dev)
            break;
    if (!im) {
        im = (vdec_import *)calloc(1, sizeof(*im));
        if (im) {
            im->token = t->token;
            im->dev = dev;
            if (import_try(im, t->token, t->pages))
                g_stats.imports++;
            else
                g_stats.import_failures++;
            im->next = g_imports;
            g_imports = im;
        }
    } else if (!im->handle && ++im->tries % g_import_retry == 0) {
        uint64_t token = im->token;
        unsigned pages = t->pages;

        if (t->refresh) {
            unsigned p = 0;
            uint64_t nt = t->refresh(t->refresh_ctx, &p);
            if (nt && p) {
                token = nt;
                pages = p;
            }
        }
        g_stats.import_retries++;
        im->token = token;      /* the caller's token from now on (refresh) */
        if (import_try(im, token, pages))
            g_stats.imports++;
        else
            g_stats.import_failures++;
    }
    if (im) {
        im->fake = t->fake_map;
        im->refresh = t->refresh;
        im->refresh_ctx = t->refresh_ctx;
    }
    GUNLOCK();
    return im && im->handle ? im : NULL;
}

/* After VDPU383_RUN_REVOKED: every import whose pages the display driver
 * took back gets the allocation's new pages at the same IO addresses. */
static void imports_refresh(void)
{
    vdec_import *im;

    if (g_path == VDEC_PATH_MEM)
        return;
    GLOCK();
    for (im = g_imports; im; im = im->next) {
        VDPU383_IMPORT_IN in;
        VDPU383_IMPORT_OUT out;
        unsigned got = 0;
        unsigned pages = 0;
        uint64_t token;

        if (!im->handle || !im->refresh)
            continue;
        token = im->refresh(im->refresh_ctx, &pages);
        if (!token || (uint64_t)pages * 4096 != im->size)
            continue;
        memset(&in, 0, sizeof(in));
        in.token = token;
        in.pages = pages;
        in.handle = im->handle;
        if (dev_call_on(im->dev, IOCTL_VDPU383_IMPORT, &in, sizeof(in), &out, sizeof(out), &got)) {
            if (token != im->token)
                g_stats.refreshes++;
            im->token = token;
        } else {
            g_stats.last_import_error = g_last_error;
            g_stats.last_import_pages = pages;
        }
    }
    GUNLOCK();
}

void vdec_forget(uint64_t token)
{
    vdec_import **pp, *gone = NULL;

    if (!token)
        return;
    /* queued pictures that go into it or refer to it, first */
    vdec_sync_texture(token, 0, ~0ull, 1);
    GLOCK();
    for (pp = &g_imports; *pp;)
        if ((*pp)->token == token) {
            vdec_import *im = *pp;

            *pp = im->next;
            im->next = gone;
            gone = im;
        } else {
            pp = &(*pp)->next;
        }
    GUNLOCK();
    while (gone) {
        vdec_import *im = gone;

        gone = im->next;
        if (im->handle && g_path != VDEC_PATH_MEM) {
            VDPU383_FREE_IN in;
            in.handle = im->handle;
            (void)dev_call_on(im->dev, IOCTL_VDPU383_FREE, &in, sizeof(in), NULL, 0, NULL);
        }
        free(im);
    }
}

int vdec_av1d_zero_copy_possible(void)
{
    return vdec_codec_available(VDEC_CODEC_AV1) && g_ip == 381 && g_av1d_import && g_zc_env != 0;
}

int vdec_zero_copy_possible(void)
{
    return vdec_available() && g_can_import && g_zc_env != 0;
}

void vdec_set_target(vdec *d, const vdec_target *t)
{
    if (!d)
        return;
    d->have_tgt = t != NULL;
    if (t)
        d->tgt = *t;
}

/* VP9 and AV1, whose surfaces are laid out once for the decoder: zero copy
 * decided at the first picture, from its texture. */
static void decide_fixed(vdec *d)
{
    /* rows as MPP gives the VDPU383: VP9 64 (hal_vp9d_vdpu383.c), AV1 8
     * (hal_av1d_vdpu383.c), so Chromium's 1080-row AV1 textures fit and
     * its VP9 ones do not */
    int fits = d->codec == VDEC_CODEC_AV1 ? target_fits(d, d->hor, align_up(d->max_h, 8), 8)
                                          : target_fits(d, d->hor, d->ver, 64);

    if (d->zc)
        return;
    if (!fits) {
        d->zc = -1;
        return;
    }
    d->zc = 1;
    d->hor = d->tgt.stride;
    d->ver = d->tgt.luma_rows;
    if (d->codec == VDEC_CODEC_VP9) {
        d->surf_size = 0;               /* the co-located MVs are the decoder's two buffers */
    } else {
        unsigned colmv = v383_av1_colmv_size(d->max_w, d->max_h);
        d->colmv_off = 0;
        d->cdf_off = colmv;
        d->surf_size = colmv + v383_av1_cdf_size(d->max_w, d->max_h);
    }
}

/* Where the current picture of surface idx goes: the target, when the
 * surfaces have its layout and it is imported; else, with zero copy, a
 * picture of the decoder's own, copied by the caller as in V3a. Copy mode:
 * surf[idx] as always. */
static int place_current(vdec *d, unsigned idx, char *err, size_t errlen)
{
    const vdec_target *t = &d->tgt;

    d->in_tgt = 0;
    d->cur_imp = NULL;
    d->nref = 0;                        /* the caller names the references next */
    if (d->zc != 1)
        return 0;
    if (d->have_tgt && t->stride == d->hor && t->luma_rows == d->ver && target_fits(d, d->hor, d->ver, 1)) {
        vdec_import *im = import_get(t, 0);
        if (im && t->offset + (uint64_t)d->hor * d->ver * 3 / 2 <= im->size && (!g_fake || im->fake)) {
            set_picture(d, idx, im->dma + (uint32_t)t->offset);
            /* another decoder's queued picture there, or one that reads
             * it, comes first; this decoder's own stay in order */
            async_wait_others(d, im->dma + (uint32_t)t->offset, d->hor * d->ver * 3 / 2);
            d->in_tgt = 1;
            d->cur_imp = im;
            return 0;
        }
    }
    if (!d->fb[idx].handle && buf_alloc_zero(d->hor * d->ver * 3 / 2, &d->fb[idx])) {
        set_err(err, errlen, "surface %u picture (%u bytes) not allocated", idx, d->hor * d->ver * 3 / 2);
        return -1;
    }
    set_picture(d, idx, d->fb[idx].dma);
    return 0;
}

/* ----------------------------------------------------- register log */

static const char *buf_role(const vdec *d, uint32_t a, uint32_t *off, unsigned *index)
{
    unsigned i;

    *index = ~0u;
#define VDEC_IN_BUF(b) ((b).handle && a >= (b).dma && a < (b).dma + (b).size)
    if (VDEC_IN_BUF(d->strm)) { *off = a - d->strm.dma; return "strm"; }
    if (VDEC_IN_BUF(d->aux)) { *off = a - d->aux.dma; return "aux"; }
    if (VDEC_IN_BUF(d->rcb)) { *off = a - d->rcb.dma; return "rcb"; }
    if (VDEC_IN_BUF(d->colmv[0])) { *off = a - d->colmv[0].dma; return "colmv0"; }
    if (VDEC_IN_BUF(d->colmv[1])) { *off = a - d->colmv[1].dma; return "colmv1"; }
    for (i = 0; i < VDEC_MAX_SURFACES; i++)
        if (VDEC_IN_BUF(d->surf[i])) {
            *off = a - d->surf[i].dma;
            *index = i;
            return "s";
        }
    /* zero copy: a picture of the decoder's own, a texture */
    for (i = 0; i < VDEC_MAX_SURFACES; i++)
        if (VDEC_IN_BUF(d->fb[i])) {
            *off = a - d->fb[i].dma;
            return "fb";
        }
#undef VDEC_IN_BUF
    {
        const vdec_import *im;
        for (im = g_imports; im; im = im->next)
            if (im->handle && a >= im->dma && a < im->dma + im->size) {
                *off = a - im->dma;
                return "tex";
            }
    }
    return NULL;
}

/* vdpu383.sys's V383IsAddrReg: the registers it checks as addresses. */
static int is_addr_reg(unsigned r)
{
    return (r >= 128 && r <= 134) || (r >= 140 && r <= 160 && !(r & 1)) || (r >= 168 && r <= 185) ||
           r == 192 || (r >= 194 && r <= 210) || (r >= 216 && r <= 232);
}

static uint64_t fnv1a(const uint8_t *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i;

    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

/*
 * The VDPU381's auxiliary buffer holds one address: the scaling list's, in
 * each SPS/PPS record (bytes 39..42, little endian). Hashed as an offset
 * into the buffer, so that the hash does not depend on where the buffer is.
 */
static uint64_t fnv1a_aux381(const uint8_t *p, size_t n, uint32_t dma)
{
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i;

    for (i = 0; i < n; i++) {
        uint8_t b = p[i];

        if (i >= V381_H264_AUX_PPS_OFF && i < V381_H264_AUX_PPS_OFF + 256 * V381_H264_SPSPPS_BYTES) {
            size_t k = (i - V381_H264_AUX_PPS_OFF) % V381_H264_SPSPPS_BYTES;

            if (k >= 39 && k < 43) {
                const uint8_t *a = p + i - (k - 39);
                uint32_t v = a[0] | (uint32_t)a[1] << 8 | (uint32_t)a[2] << 16 | (uint32_t)a[3] << 24;

                if (v >= dma && v - dma < n)
                    v -= dma;
                b = (uint8_t)(v >> (8 * (k - 39)));
            }
        }
        h ^= b;
        h *= 0x100000001b3ull;
    }
    return h;
}

/*
 * One picture's register file, addresses as buffer+offset, then a hash of
 * the auxiliary buffer and of the stream bytes the decoder is told to read.
 * tests/vdec-host/vdpu383test-reglog.patch makes vdpu383test write the same
 * lines for its --dxva-only runs.
 */
static void reglog(const vdec *d, const V383_RegFile *rf)
{
    unsigned r, idx;
    uint32_t off, sa, sl;

    if (!g_reglog)
        return;
    fprintf(g_reglog, "pic %s %u\n", codec_names[d->codec], d->pictures);
    for (r = 0; r < V383_NUM_REGS; r++) {
        const char *role;

        if (!(rf->write_mask[r / 32] & (1u << (r % 32))))
            continue;
        role = ((d->dev == 981 ? v981_is_addr_reg(r) : g_ip == 381 ? v381_is_addr_reg(r) : is_addr_reg(r)) &&
                rf->regs[r]) ? buf_role(d, rf->regs[r], &off, &idx) : NULL;
        if (role && idx != ~0u)
            fprintf(g_reglog, "r%u s%u+0x%x\n", r, idx, (unsigned)off);
        else if (role)
            fprintf(g_reglog, "r%u %s+0x%x\n", r, role, (unsigned)off);
        else
            fprintf(g_reglog, "r%u 0x%08x\n", r, rf->regs[r]);
    }
    fprintf(g_reglog, "timeout 0x%08x\n", rf->core_timeout);
    fprintf(g_reglog, "aux %u %016llx\n", d->aux_len,
            (unsigned long long)(g_ip == 381 && d->codec == VDEC_CODEC_H264 ?
                                 fnv1a_aux381(d->aux.cpu, d->aux_len, d->aux.dma) :
                                               fnv1a(d->aux.cpu, d->aux_len)));
    sa = rf->regs[d->dev == 981 ? 169 : 128];
    sl = rf->regs[d->dev == 981 ? 6 : g_ip == 381 ? V381_REG_STRM_LEN : 66];
    if (sa >= d->strm.dma && sa - d->strm.dma + (uint64_t)sl <= d->strm.size)
        fprintf(g_reglog, "strm %u %016llx\n", (unsigned)sl,
                (unsigned long long)fnv1a(d->strm.cpu + (sa - d->strm.dma), sl));
    else
        fprintf(g_reglog, "strm outside the buffer\n");
    fflush(g_reglog);
}

/* ------------------------------------------------------------ async */

/*
 * D3D10UMD_VDEC_ASYNC=1 (or the KMD's switch, vdec_set_async): H.264 and
 * HEVC pictures decoded into the application's texture are queued to a
 * worker thread of their decoder, which makes the IOCTL_VDPU383_RUN calls in
 * order, so a picture referring to the previous one finds it finished.
 * Two decoders do not wait for each other here: vdpu383.sys takes their
 * calls in turn.
 *
 * Who waits, and for what:
 *
 *   vdec_sync_texture()  the pictures going into a part of one texture
 *                        (and for a write there, those that refer to it):
 *                        what a draw or a copy that reads it needs
 *   vdec_sync_shared()   the pictures going into textures other processes
 *                        may have open, before a flush
 *   vdec_sync()          all of the process
 *   async_drain()        a decoder's own, before its destruction, a new
 *                        geometry, or a picture its caller reads at once
 *   async_wait_others()  other decoders' that use the texture a picture
 *                        is about to go into
 *
 * A texture the display driver took back while queued (VDPU383_RUN_REVOKED)
 * stops that decoder's worker with the picture at the head; the next thread
 * that waits (the application's: the refresh calls back into the frontend)
 * refreshes the imports and lets the worker run it again.
 *
 * A picture that fails once queued cannot fail the call that queued it: it
 * counts in vdec_stats.errors and async_errors, and vdec_result() and
 * vdec_get_reports() tell. The same when a texture is taken back
 * VDEC_TAKEN_BACK times before it could be run (its pages do not come back):
 * the queue goes on without it.
 */
static int g_async = -1;                /* -1 not read yet */
static vdec *g_decoders;                /* with a worker; guarded by ALOCK */
static long g_inflight;                 /* queued or running, for the waits' fast path */
static unsigned g_halted;               /* decoders with halt set; guarded by ALOCK */
static VDEC_TLS int t_no_sync;

static void count_error(void)
{
    ATOMIC_ADD(&g_stats.errors, 1);
}

static int async_on(void)
{
    if (g_async < 0) {
        const char *v = getenv("D3D10UMD_VDEC_ASYNC");
        g_async = v && v[0] == '1';
    }
    return g_async;
}

void vdec_set_async(int on)
{
    if (g_async < 0 || on)
        g_async = on ? 1 : 0;
}

/* What became of a picture, with ALOCK held (picture_done takes it). */
static void picture_result(vdec *d, unsigned number, unsigned run_result)
{
    vdec_report *r = &d->st[number % VDEC_REPORTS];

    if (r->number == number)
        r->result = run_result == VDPU383_RUN_OK ? VDEC_DECODED : VDEC_FAILED;
    d->bad_row = run_result == VDPU383_RUN_OK ? 0 : d->bad_row + 1;
    if (r->number == number)
        r->bad_row = d->bad_row;
}

static void picture_done(vdec *d, unsigned number, unsigned run_result)
{
    ALOCK();
    picture_result(d, number, run_result);
    AUNLOCK();
}

static unsigned bad_row(vdec *d)
{
    unsigned n;

    ALOCK();
    n = d->bad_row;
    AUNLOCK();
    return n;
}

/*
 * VDEC_BAD_ROW pictures in a row failed. What the decoder carries from one
 * picture to the next (VP9's and AV1's probabilities and frame headers) may
 * be the reason and is of no use any more: as for a new decoder. The next
 * key picture sets all of it; until then pictures are decoded from defaults.
 * H.264 and HEVC carry nothing but the pictures. The core is not touched:
 * vdpu383.sys has reset it after every failure, and others use it.
 */
static void reset_state(vdec *d)
{
    async_drain(d);
    ALOCK();
    d->bad_row = 0;
    AUNLOCK();
    ATOMIC_ADD(&g_stats.resets, 1);
    if (d->codec == VDEC_CODEC_VP9) {
        if (d->vp9_381)
            v381_vp9_reset(d->vp9_381);
        else
            v383_vp9_reset(&d->vp9);
    } else if (d->codec == VDEC_CODEC_AV1) {
        if (d->av1_981)
            v981_av1_reset(d->av1_981);
        else
            v383_av1_reset(&d->av1);
    }
}

int vdec_result(vdec *d, unsigned number)
{
    int r = VDEC_UNKNOWN;

    ALOCK();
    if (number && d->st[number % VDEC_REPORTS].number == number)
        r = (int)d->st[number % VDEC_REPORTS].result;
    AUNLOCK();
    return r;
}

unsigned vdec_get_reports(vdec *d, vdec_report *r, unsigned max)
{
    unsigned last, n = 0, i, first;

    ALOCK();
    /* pictures are done in order: up to the first that is not */
    for (last = d->pic_count; last > d->told; last--)
        if (d->st[last % VDEC_REPORTS].result != VDEC_PENDING)
            break;
    first = last > d->told + VDEC_REPORTS - VDEC_SLOTS ? last - VDEC_REPORTS + VDEC_SLOTS : d->told;
    for (i = last; i > first && n < max; i--)
        r[n++] = d->st[i % VDEC_REPORTS];
    if (max)
        d->told = last;                 /* those there was no room for are the oldest: not told again */
    AUNLOCK();
    return n;
}

unsigned vdec_error_count(void)
{
    return (unsigned)ATOMIC_READ(&g_stats.errors);
}

/* A row of NV15: n 10-bit samples, a at even positions, b at odd ones. */
static void nv15_fill_row(uint8_t *row, unsigned n, unsigned a, unsigned b)
{
    unsigned i;

    memset(row, 0, (n * 10 + 7) / 8);
    for (i = 0; i < n; i++) {
        unsigned v = (i & 1) ? b : a, bit = i * 10;
        row[bit >> 3] |= (uint8_t)(v << (bit & 7));
        row[(bit >> 3) + 1] |= (uint8_t)(v >> (8 - (bit & 7)));
    }
}

/* The fake decoder's pattern, where the picture went. */
static void fake_pattern(const vdec_fake_pic *f)
{
    size_t luma = (size_t)f->hor * f->ver;
    uint8_t *c = f->dst + luma;
    size_t i;

    if (f->fails) {
        memset(f->dst, 0xEE, luma * 3 / 2);
        return;
    }
    if (f->p010) {
        /* P010 (the AV1 decoder's 10-bit output): the pattern's samples in
         * the upper ten bits of each word */
        uint16_t l = (uint16_t)(vdec_fake_10(vdec_fake_luma(f->status)) << 6);
        uint16_t cb = (uint16_t)(vdec_fake_10(vdec_fake_chroma(f->idx)) << 6);
        uint16_t cr = (uint16_t)(vdec_fake_10(vdec_fake_chroma_v(f->idx)) << 6);
        uint16_t *w = (uint16_t *)(void *)f->dst;

        for (i = 0; i < luma / 2; i++)
            w[i] = l;
        w = (uint16_t *)(void *)c;
        for (i = 0; i + 1 < luma / 4; i += 2) {
            w[i] = cb;
            w[i + 1] = cr;
        }
        return;
    }
    if (f->ten_bit) {
        /* the same pattern in 10-bit samples, every row as many as fit */
        unsigned n = f->hor * 8 / 10, y;
        for (y = 0; y < f->ver; y++)
            nv15_fill_row(f->dst + (size_t)y * f->hor, n, vdec_fake_10(vdec_fake_luma(f->status)),
                          vdec_fake_10(vdec_fake_luma(f->status)));
        for (y = 0; y < f->ver / 2; y++)
            nv15_fill_row(c + (size_t)y * f->hor, n & ~1u, vdec_fake_10(vdec_fake_chroma(f->idx)),
                          vdec_fake_10(vdec_fake_chroma_v(f->idx)));
        return;
    }

    memset(f->dst, vdec_fake_luma(f->status), luma);
    for (i = 0; i + 1 < luma / 2; i += 2) {
        c[i] = vdec_fake_chroma(f->idx);
        c[i + 1] = vdec_fake_chroma_v(f->idx);
    }
}

/* D3D10UMD_VDEC_FAKE_DELAY_US: the time the fake takes */
static void fake_delay(void)
{
    if (!g_fake_delay_us)
        return;
#ifdef _WIN32
    Sleep((g_fake_delay_us + 999) / 1000);
#else
    {
        struct timespec t = { g_fake_delay_us / 1000000, (long)(g_fake_delay_us % 1000000) * 1000 };
        nanosleep(&t, NULL);
    }
#endif
}

static void async_run_one(struct vdec_slot *k)
{
    memset(k->out, 0, sizeof(*k->out));
    if (g_path == VDEC_PATH_MEM) {
        k->out->result = VDPU383_RUN_OK;
        fake_delay();
    } else if (!dev_call(IOCTL_VDPU383_RUN, k->in, sizeof(*k->in), k->out, sizeof(*k->out), NULL)) {
        k->out->result = VDPU383_RUN_BUSY;      /* the call itself failed */
    }
    if (g_fake && k->out->result != VDPU383_RUN_REVOKED) {
        if (k->out->result != VDPU383_RUN_OK)
            k->fake.fails = 1;
        fake_pattern(&k->fake);
        if (k->fake.fails && k->out->result == VDPU383_RUN_OK)
            k->out->result = VDPU383_RUN_HW_ERROR;
    }
}

/* A decoder's worker, until async_stop_worker(). */
#ifdef _WIN32
static DWORD WINAPI async_worker(void *arg)
#else
static void *async_worker(void *arg)
#endif
{
    vdec *d = (vdec *)arg;

    t_no_sync = 1;
    ALOCK();
    for (;;) {
        struct vdec_slot *k;
        const VDPU383_RUN_OUT *o;

        while (!d->quit && (d->q_count == 0 || d->halt))
            AWAIT();
        if (d->quit)
            break;
        k = &d->slot[d->q[d->q_head]];
        AUNLOCK();

        async_run_one(k);
        o = k->out;

        ALOCK();
        if (o->result == VDPU383_RUN_REVOKED && ++k->tries < VDEC_TAKEN_BACK) {
            d->halt = 1;                /* the head stays; see async_wait() */
            g_halted++;
            AWAKE();
            continue;
        }
        ATOMIC_ADD(&g_stats.hw_us_total, o->elapsed_us);
        if (o->result != VDPU383_RUN_OK) {
            d->async_errors++;
        }
        /* what became of it before the count that makes the frontend look */
        picture_result(d, k->number, o->result);
        if (o->result != VDPU383_RUN_OK)
            count_error();
        if (g_profile && o->regs[VDPU383_TIMING_MAGIC] == VDPU383_TIMING_MAGIC_VALUE) {
            d->prof.setup += o->regs[VDPU383_TIMING_SETUP_US];
            d->prof.hw += o->regs[VDPU383_TIMING_HW_US];
            d->prof.wake += o->regs[VDPU383_TIMING_WAKE_US];
            d->prof.drv += o->regs[VDPU383_TIMING_DRIVER_US];
            d->prof.nt++;
        }
        k->busy = 0;
        d->q_head = (d->q_head + 1) % VDEC_SLOTS;
        d->q_count--;
        ATOMIC_ADD(&g_inflight, -1);
        AWAKE();
    }
    AUNLOCK();
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

/* Wait, ALOCK held, until done(ctx); stopped workers are restarted here
 * after the imports are refreshed (outside the lock). */
static void async_wait(int (*done)(const void *), const void *ctx)
{
    while (!done(ctx)) {
        if (g_halted) {
            vdec *d;

            AUNLOCK();
            t_no_sync++;
            imports_refresh();
            t_no_sync--;
            ALOCK();
            for (d = g_decoders; d; d = d->next)
                d->halt = 0;
            g_halted = 0;
            AWAKE();
        }
        if (!done(ctx))
            AWAIT();
    }
}

static int queue_empty(const void *ctx)
{
    return ((const vdec *)ctx)->q_count == 0;
}

static int slot_free(const void *ctx)
{
    return !((const struct vdec_slot *)ctx)->busy;
}

/* What a wait is for: no queued picture (of a decoder other than not_of)
 * goes into one of the ranges of IO addresses, or with refs refers to it;
 * with shared, none goes into a shared texture; with all, none at all. */
typedef struct wait_for {
    const vdec *not_of;
    unsigned all, shared, refs, n;
    struct { uint64_t lo, hi; } r[2];
} wait_for;

static int pictures_done(const void *ctx)
{
    const wait_for *w = (const wait_for *)ctx;
    const vdec *d;
    unsigned i, p, n;

    for (d = g_decoders; d; d = d->next) {
        if (d == w->not_of)
            continue;
        for (i = 0; i < d->q_count; i++) {
            const struct vdec_slot *k = &d->slot[d->q[(d->q_head + i) % VDEC_SLOTS]];

            if (w->all || (w->shared && k->shared))
                return 0;
            for (p = 0; p < (w->refs ? k->npic : 1u); p++)
                for (n = 0; n < w->n; n++)
                    if (k->pic[p] < w->r[n].hi && (uint64_t)k->pic[p] + k->pic_size > w->r[n].lo)
                        return 0;
        }
    }
    return 1;
}

/* The wait, and how long it took (vdec_stats.wait_*). */
static void wait_pictures(const wait_for *w)
{
    ALOCK();
    if (!pictures_done(w)) {
        double t = now_us(), us;
        unsigned b = 0;

        async_wait(pictures_done, w);
        us = now_us() - t;
        g_stats.waits++;
        g_stats.wait_us_total += (uint64_t)us;
        if (us > g_stats.wait_us_max)
            g_stats.wait_us_max = (unsigned)us;
        while (b + 1 < VDEC_WAIT_BUCKETS && us >= (double)(VDEC_WAIT_BUCKET_US << b))
            b++;
        g_stats.wait_hist[b]++;
    }
    AUNLOCK();
}

void vdec_sync(void)
{
    wait_for w;

    if (!vdec_busy())
        return;
    memset(&w, 0, sizeof(w));
    w.all = 1;
    wait_pictures(&w);
}

int vdec_busy(void)
{
    return ATOMIC_READ(&g_inflight) != 0 && !t_no_sync;
}

void vdec_sync_texture(uint64_t token, uint64_t offset, uint64_t size, int write)
{
    const vdec_import *im;
    wait_for w;
    int known = 0;

    if (!token || !vdec_busy() || g_fake_no_wait)
        return;
    memset(&w, 0, sizeof(w));
    w.refs = write != 0;
    GLOCK();
    for (im = g_imports; im && w.n < 2; im = im->next)
        /* nothing is queued to the AV1 decoder, whose addresses are its own */
        if (im->token == token && ++known && !im->dev && im->handle && offset < im->size) {
            w.r[w.n].lo = im->dma + offset;
            w.r[w.n].hi = im->dma + (size < im->size - offset ? offset + size : im->size);
            w.n++;
        }
    GUNLOCK();
    /* an export the imports do not know (its texture is being exported
     * again just now): every picture */
    w.all = !known;
    if (w.n || w.all)
        wait_pictures(&w);
}

void vdec_sync_shared(void)
{
    wait_for w;

    if (!vdec_busy())
        return;
    memset(&w, 0, sizeof(w));
    w.shared = 1;
    wait_pictures(&w);
}

static void async_wait_others(vdec *d, uint32_t dma, uint32_t size)
{
    wait_for w;

    if (!vdec_busy())
        return;
    memset(&w, 0, sizeof(w));
    w.not_of = d;
    w.refs = 1;
    w.n = 1;
    w.r[0].lo = dma;
    w.r[0].hi = (uint64_t)dma + size;
    wait_pictures(&w);
}

/* d's queued pictures done. */
static void async_drain(vdec *d)
{
    if (!d->worker_up)
        return;
    ALOCK();
    async_wait(queue_empty, d);
    AUNLOCK();
}

static int async_start_worker(vdec *d)
{
    if (d->worker_up)
        return 0;
#ifdef _WIN32
    d->worker = CreateThread(NULL, 0, async_worker, d, 0, NULL);
    if (!d->worker)
        return -1;
    SetThreadPriority(d->worker, THREAD_PRIORITY_ABOVE_NORMAL);
#else
    if (pthread_create(&d->worker, NULL, async_worker, d))
        return -1;
#endif
    d->worker_up = 1;
    ALOCK();
    d->next = g_decoders;
    g_decoders = d;
    AUNLOCK();
    return 0;
}

/* Its queue is empty. */
static void async_stop_worker(vdec *d)
{
    vdec **p;

    if (!d->worker_up)
        return;
    ALOCK();
    for (p = &g_decoders; *p; p = &(*p)->next)
        if (*p == d) {
            *p = d->next;
            break;
        }
    d->quit = 1;
    AWAKE();
    AUNLOCK();
#ifdef _WIN32
    WaitForSingleObject(d->worker, INFINITE);
    CloseHandle(d->worker);
#else
    pthread_join(d->worker, NULL);
#endif
    d->worker_up = 0;
}

/* Whether this decoder's pictures may be queued at all: H.264 and HEVC,
 * whose builders rewrite the whole auxiliary buffer for every picture
 * (VP9 and AV1 keep probabilities in it from one frame to the next). */
static int async_codec(const vdec *d)
{
    return async_on() && (d->codec == VDEC_CODEC_H264 || d->codec == VDEC_CODEC_HEVC);
}

/* The next slot for the picture about to be built: its buffers become the
 * current ones once it is free. 0 on success. */
static int async_next_slot(vdec *d, char *err, size_t errlen)
{
    unsigned n, i;
    struct vdec_slot *k;

    if (!async_codec(d))
        return 0;
    if (!d->slots_used) {
        d->slot[0].aux = d->aux;
        d->slot[0].strm = d->strm;
        d->slot[0].in = d->run_in;
        d->slot[0].out = d->run_out;
        for (i = 1; i < VDEC_SLOTS; i++) {
            d->slot[i].in = (VDPU383_RUN_IN *)calloc(1, sizeof(VDPU383_RUN_IN));
            d->slot[i].out = (VDPU383_RUN_OUT *)calloc(1, sizeof(VDPU383_RUN_OUT));
            if (!d->slot[i].in || !d->slot[i].out || buf_alloc_zero(d->aux.size, &d->slot[i].aux)) {
                /* the next picture tries again: nothing of this try stays */
                for (; i; i--) {
                    free(d->slot[i].in);
                    free(d->slot[i].out);
                    buf_free(&d->slot[i].aux);
                    d->slot[i].in = NULL;
                    d->slot[i].out = NULL;
                }
                set_err(err, errlen, "asynchronous decode buffers not allocated", 0, 0);
                return -1;
            }
        }
        d->slots_used = 1;
    } else {
        d->slot[d->cur].strm = d->strm;         /* stream_room may have grown it */
    }
    n = (d->cur + 1) % VDEC_SLOTS;
    k = &d->slot[n];
    ALOCK();
    async_wait(slot_free, k);
    AUNLOCK();
    d->cur = n;
    d->aux = k->aux;
    d->strm = k->strm;
    d->run_in = k->in;
    d->run_out = k->out;
    return 0;
}

/* Queue the current slot's run. */
static int async_queue(vdec *d, const V383_RegFile *rf, const vdec_fake_pic *fake)
{
    struct vdec_slot *k = &d->slot[d->cur];
    VDPU383_RUN_IN *in = k->in;

    if (async_start_worker(d))
        return -1;
    k->strm = d->strm;
    memset(in, 0, sizeof(*in));
    memcpy(in->regs, rf->regs, sizeof(in->regs));
    memcpy(in->write_mask, rf->write_mask, sizeof(in->write_mask));
    in->link_ip_timeout = rf->core_timeout;
    in->link_ip_enable = 0;
    in->timeout_ms = bad_row(d) ? VDEC_TIMEOUT_BAD_MS : VDEC_TIMEOUT_MS;
    in->flags = VDPU383_RUN_RESET_ON_ERROR;
    k->number = d->opened;
    k->tries = 0;
    k->pic[0] = d->cur_imp->dma + (uint32_t)d->tgt.offset;
    memcpy(&k->pic[1], d->ref, d->nref * sizeof(d->ref[0]));
    k->npic = 1 + d->nref;
    k->pic_size = d->hor * d->ver * 3 / 2;
    k->shared = d->tgt.shared;
    if (g_fake)
        k->fake = *fake;
    ALOCK();
    k->busy = 1;
    /* never full: a slot is queued once, and there are as many places */
    d->q[(d->q_head + d->q_count) % VDEC_SLOTS] = d->cur;
    d->q_count++;
    ATOMIC_ADD(&g_inflight, 1);
    AWAKE();
    AUNLOCK();
    return 0;
}

/* ----------------------------------------------------------- decoder */

/*
 * Sizes, by decoder. What each is said to decode:
 *   RK3588  H.264 7680x4320 at 30, HEVC and VP9 7680x4320 at 60 (Radxa's
 *           and Forlinx's tables of the chip)
 *   RK3576  H.264 4096x2304 at 60 (Rockchip's brief datasheet: level 5.1),
 *           HEVC and VP9 7680x4320 at 30 (tables of the chip; the brief
 *           datasheet says no more than 4K at 120)
 *   AV1     left at 4096x2304: the RK3588's AV1 decoder does no more
 *           (mainline drivers/media/platform/verisilicon/rockchip_vpu_hw.c)
 * Mainline's rkvdec gives both chips' decoders 65520x65520 for H.264
 * (rkvdec.c, vdpu381 and vdpu383), and MPP sizes the RK3576's H.264 row
 * buffers for pictures wider than 4096 (hal_h264d_vdpu383.c): the RK3576 is
 * not refused more there, only not promised.
 */
int vdec_size_offered(vdec_codec codec, unsigned width, unsigned height, unsigned large)
{
    if (width <= 4096 && height <= 2304)
        return 1;
    if (!large || codec == VDEC_CODEC_AV1 || !vdec_available() || width > VDEC_MAX_SIZE || height > VDEC_MAX_SIZE)
        return 0;
    if (g_ip == 383 && codec == VDEC_CODEC_H264 && large < 2)
        return width <= 4096 && height <= 4096 && width * height <= VDEC_LARGE;
    return width * height <= 8192u * 4352u;
}

vdec *vdec_create(vdec_codec codec, unsigned width, unsigned height, const vdec_options *opt,
                  char *err, size_t errlen)
{
    vdec *d;
    unsigned aux;

    if ((unsigned)codec >= VDEC_CODEC_COUNT) {
        set_err(err, errlen, "codec %u not known", (unsigned)codec, 0);
        return NULL;
    }
    if (!vdec_available()) {
        set_err(err, errlen, "no VDPU383 device (\\\\.\\VDPU383 did not open)", 0, 0);
        return NULL;
    }
    if (width > VDEC_MAX_SIZE || height > VDEC_MAX_SIZE) {
        set_err(err, errlen, "%ux%u is larger than the decoder takes", width, height);
        return NULL;
    }
    /* The RK3588's VDPU381: H.264, HEVC Main, VP9 profile 0; AV1 is
     * another block there. VP9 below V381_VP9_MIN_SIZE decodes wrong, so
     * such a decoder is refused and the player decodes in software. */
    if (g_ip == 381 && codec == VDEC_CODEC_AV1 && !vdec_codec_available(VDEC_CODEC_AV1)) {
        set_err(err, errlen, "the VDPU381 (RK3588) does not decode AV1, and its AV1 decoder (\\\\.\\VPU981) "
                "did not answer", 0, 0);
        return NULL;
    }
    if (g_ip == 381 && codec == VDEC_CODEC_VP9 && width && height &&
        (width < V381_VP9_MIN_SIZE || height < V381_VP9_MIN_SIZE)) {
        set_err(err, errlen, "VP9 %ux%u: the VDPU381 decodes VP9 from 32x32", width, height);
        return NULL;
    }
    /* 10 bit: HEVC Main 10, VP9 profile 2 and AV1 (on the RK3588 with its
     * AV1 decoder, checked above); H.264 High 10 is not a D3D11 profile */
    if (opt && opt->ten_bit && (!vdec_ten_bit_possible() || codec == VDEC_CODEC_H264)) {
        set_err(err, errlen, "10 bit: HEVC, VP9 and AV1 only (codec %u, decoder %u)",
                (unsigned)codec, g_ip);
        return NULL;
    }
    d = (vdec *)calloc(1, sizeof(*d));
    if (!d)
        return NULL;
    d->codec = codec;
    if (opt)
        d->opt = *opt;
    d->opt.ten_bit = d->opt.ten_bit ? 1 : 0;
    /* H.264, HEVC: a bound. VP9, AV1: the geometry of every surface, as
     * given (vdpu383test sizes them from the stream's largest frame). */
    d->max_w = width ? width : 16;
    d->max_h = height ? height : 16;
    if (codec == VDEC_CODEC_H264 || codec == VDEC_CODEC_HEVC) {
        d->max_w = align_up(d->max_w, 16);
        d->max_h = align_up(d->max_h, 16);
    }
    d->run_in = (VDPU383_RUN_IN *)calloc(1, sizeof(*d->run_in));
    d->run_out = (VDPU383_RUN_OUT *)calloc(1, sizeof(*d->run_out));
    if (!d->run_in || !d->run_out)
        goto nomem;

    switch (codec) {
    case VDEC_CODEC_H264:
        aux = V383_H264_AUX_SIZE;
        d->aux_len = V383_H264_AUX_SIZE;
        break;
    case VDEC_CODEC_HEVC:
        aux = V383_HEVC_AUX_SIZE;
        d->aux_len = V383_HEVC_AUX_SIZE;
        d->rps = (V383_HevcRpsTable *)calloc(1, sizeof(*d->rps));
        if (!d->rps)
            goto nomem;
        break;
    case VDEC_CODEC_VP9: {
        /* One geometry for the stream, as the texture array has (and as
         * vdpu383test sets up for the largest frame): 64-aligned both ways. */
        unsigned colmv = g_ip == 381 ? v381_vp9_colmv_size(d->max_w, d->max_h) :
                                       v383_vp9_colmv_size(d->max_w, d->max_h);
        aux = g_ip == 381 ? V381_VP9_AUX_SIZE : V383_VP9_AUX_SIZE;
        d->aux_len = aux;
        d->width = d->max_w;
        d->height = d->max_h;
        d->hor = d->opt.ten_bit ? nv15_pitch(d->max_w, V381_NV15_VP9) : align_up(d->max_w, 64);
        d->ver = align_up(d->max_h, 64);
        d->surf_size = align_up(d->hor * d->ver * 3 / 2, 4096);
        if (buf_alloc_zero((g_ip == 381 ? v381_rcb_size(d->max_w, d->max_h) :
                                          v383_vp9_rcb_size(d->max_w, d->max_h)) + 4096, &d->rcb) ||
            buf_alloc_zero(colmv, &d->colmv[0]) || buf_alloc_zero(colmv, &d->colmv[1]))
            goto nomem;
        if (g_ip == 381) {
            d->vp9_381 = (V381_Vp9State *)calloc(1, sizeof(*d->vp9_381));
            if (!d->vp9_381)
                goto nomem;
            v381_vp9_reset(d->vp9_381);
        } else {
            v383_vp9_reset(&d->vp9);
        }
        break;
    }
    default:                            /* AV1 */
        if (g_ip == 381) {
            /* the RK3588's AV1 decoder: vdpu383test --ip 981's geometry
             * (setup_surfaces_981: picture 16-aligned, output rows 64-byte
             * aligned, NV12 or for 10 bit P010; the reference picture's
             * size from the library, its rows rounded up to 128 bits) */
            unsigned bd = d->opt.ten_bit ? 10u : 8u, pic_w = align_up(d->max_w, 16);

            d->dev = 981;
            d->zc = -1;
            d->width = d->max_w;
            d->height = d->max_h;
            d->hor = align_up(pic_w * (d->opt.ten_bit ? 2u : 1u), 64);
            d->ver = align_up(d->max_h, 16);
            d->out_size = v981_av1_out_size(d->hor, d->ver);
            d->ref_size = v981_av1_ref_size(pic_w, d->ver, bd);
            /* into the application's textures (vdec_options.av1_zero_copy):
             * a surface is the reference picture alone, and one output of
             * the decoder's own (fb[0]) is for the pictures that cannot go
             * into theirs, which the caller copies at once */
            d->direct981 = d->opt.av1_zero_copy && !d->opt.no_zero_copy && g_av1d_import && g_zc_env != 0;
            if (d->direct981)
                d->out_size = 0;
            d->surf_size = d->out_size + d->ref_size;
            aux = v981_av1_aux_size(d->max_w, d->max_h, bd);
            d->aux_len = aux;
            d->av1_981 = (V981_Av1State *)calloc(1, sizeof(*d->av1_981));
            if (!d->av1_981)
                goto nomem;
            v981_av1_reset(d->av1_981);
            break;
        }
    {
        unsigned colmv = v383_av1_colmv_size(d->max_w, d->max_h);
        aux = v383_av1_aux_size(d->max_w, d->max_h);
        d->aux_len = aux;
        d->width = d->max_w;
        d->height = d->max_h;
        /* the pitch is the same for every codec here (the VDPU383) */
        d->hor = d->opt.ten_bit ? nv15_pitch(d->max_w, V381_NV15_VP9) : align_up(d->max_w, 64);
        d->ver = align_up(d->max_h, 64);
        d->colmv_off = align_up(d->hor * d->ver * 3 / 2, 4096);
        d->cdf_off = d->colmv_off + colmv;
        d->surf_size = d->cdf_off + v383_av1_cdf_size(d->max_w, d->max_h);
        v383_av1_reset(&d->av1);
        break;
    }
    }
    if (buf_alloc_zero_on(d->dev, aux, &d->aux))
        goto nomem;
    if ((codec == VDEC_CODEC_H264 || codec == VDEC_CODEC_HEVC) &&
        !(d->aux_shadow = (uint8_t *)calloc(1, d->aux_len)))
        goto nomem;
    return d;

nomem:
    set_err(err, errlen, "decoder buffers not allocated", 0, 0);
    vdec_destroy(d);
    return NULL;
}

vdec *vdec_h264_create(unsigned width, unsigned height, char *err, size_t errlen)
{
    return vdec_create(VDEC_CODEC_H264, width, height, NULL, err, errlen);
}

/* D3D10UMD_VDEC_PROFILE=<file>: one line per decoder, means per picture
 * in us: the application between pictures (and the D3D runtime and the
 * frontend), this backend before the call (surfaces, register builder),
 * the call (through maliwddm or straight to the driver), and of the call
 * the driver's parts (VDPU383_TIMING_*): before the start, the decoder,
 * the interrupt to the thread, the whole driver; the rest of the call is
 * the escape and maliwddm. */
static void prof_report(const vdec *d)
{
    const char *path = getenv("D3D10UMD_VDEC_PROFILE");
    FILE *f;
    double n = d->prof.n ? d->prof.n : 1, nt = d->prof.nt ? d->prof.nt : 1;

    if (!g_profile || !d->prof.n || !path || !(f = fopen(path, "a")))
        return;
    fprintf(f, "%s %ux%u ip %u path %u: %u pictures, per picture us: app %.0f, prep %.0f, call %.0f (max %.0f)",
            codec_names[d->codec], d->width, d->height, g_ip, (unsigned)g_path, d->prof.n,
            d->prof.app / (d->prof.n > 1 ? d->prof.n - 1 : 1), d->prof.prep / n, d->prof.call / n,
            d->prof.call_max);
    if (d->prof.nt)
        fprintf(f, "; driver %.0f = setup %.0f + decoder %.0f + wake %.0f + rest; call outside the driver %.0f",
                d->prof.drv / nt, d->prof.setup / nt, d->prof.hw / nt, d->prof.wake / nt,
                (d->prof.call - d->prof.drv) / nt);
    fprintf(f, "\n");
    fclose(f);
}

void vdec_destroy(vdec *d)
{
    if (!d)
        return;
    async_drain(d);
    async_stop_worker(d);
    prof_report(d);
    free_surfaces(d);
    if (d->slots_used) {
        unsigned i;

        d->slot[d->cur].strm = d->strm;
        for (i = 1; i < VDEC_SLOTS; i++) {
            buf_free(&d->slot[i].aux);
            buf_free(&d->slot[i].strm);
            free(d->slot[i].in);
            free(d->slot[i].out);
        }
        /* slot 0's are the decoder's own, freed below */
        d->aux = d->slot[0].aux;
        d->strm = d->slot[0].strm;
        d->run_in = d->slot[0].in;
        d->run_out = d->slot[0].out;
    }
    buf_free(&d->aux);
    buf_free(&d->strm);
    buf_free(&d->colmv[0]);
    buf_free(&d->colmv[1]);
    free(d->rps);
    free(d->vp9_381);
    free(d->aux_shadow);
    free(d->av1_981);
    free(d->run_in);
    free(d->run_out);
    free(d);
}

void vdec_h264_destroy(vdec *d)
{
    vdec_destroy(d);
}

vdec_codec vdec_get_codec(const vdec *d)
{
    return d->codec;
}

static int qm_is_flat(const V383_DXVA_Qmatrix_H264 *qm)
{
    unsigned i, j;

    for (i = 0; i < 6; i++)
        for (j = 0; j < 16; j++)
            if (qm->bScalingLists4x4[i][j] != 16)
                return 0;
    for (i = 0; i < 2; i++)
        for (j = 0; j < 64; j++)
            if (qm->bScalingLists8x8[i][j] != 16)
                return 0;
    return 1;
}

static int run(vdec *d, const V383_RegFile *rf, char *err, size_t errlen)
{
    VDPU383_RUN_IN *in = d->run_in;
    VDPU383_RUN_OUT *out = d->run_out;

    memset(in, 0, sizeof(*in));
    memcpy(in->regs, rf->regs, sizeof(in->regs));
    memcpy(in->write_mask, rf->write_mask, sizeof(in->write_mask));
    in->link_ip_timeout = rf->core_timeout;
    in->link_ip_enable = 0;
    in->timeout_ms = bad_row(d) ? VDEC_TIMEOUT_BAD_MS : VDEC_TIMEOUT_MS;
    in->flags = VDPU383_RUN_RESET_ON_ERROR;
    memset(out, 0, sizeof(*out));
    if (!dev_call_on(d->dev, IOCTL_VDPU383_RUN, in, sizeof(*in), out, sizeof(*out), NULL)) {
        set_err(err, errlen, "IOCTL_VDPU383_RUN failed (%u)", g_last_error, 0);
        return -1;
    }
    ATOMIC_ADD(&g_stats.hw_us_total, out->elapsed_us);
    if (out->result == VDPU383_RUN_REVOKED) {
        set_err(err, errlen, "register %u names a texture the display driver took back", out->bad_reg, 0);
        return -2;
    }
    if (out->result != VDPU383_RUN_OK) {
        if (out->result == VDPU383_RUN_BAD_ADDRESS)
            set_err(err, errlen, "decoder refused register %u (address outside the buffers), status 0x%x",
                    out->bad_reg, out->status);
        else if (out->result == VDPU383_RUN_MMU_FAULT)
            set_err(err, errlen, "decoder IOMMU fault at IO address 0x%08x, status 0x%x",
                    out->bad_reg, out->status);
        else
            set_err(err, errlen, "decode result %u, status 0x%08x", out->result, out->status);
        return -1;
    }
    return 0;
}

/* The fake decoder's picture: where the current one goes. */
static vdec_fake_pic fake_pic(const vdec *d, const uint8_t *pic, unsigned idx, unsigned status_report)
{
    vdec_fake_pic f;

    memset(&f, 0, sizeof(f));
    f.dst = d->in_tgt ? d->cur_imp->fake + d->tgt.offset : (uint8_t *)(uintptr_t)pic;
    f.hor = d->in_tgt ? d->tgt.stride : d->hor;
    f.ver = d->in_tgt ? d->tgt.luma_rows : d->ver;
    f.ten_bit = d->opt.ten_bit;
    f.p010 = d->opt.ten_bit && d->dev == 981;
    f.idx = idx;
    f.status = status_report;
    f.fails = g_fake_fail && d->opened % g_fake_fail == 0;
    return f;
}

/* The number of the picture being decoded, and that it is not done. */
static void picture_open(vdec *d, unsigned index, unsigned feedback)
{
    vdec_report *r;

    if (d->opened)
        return;
    ALOCK();
    d->opened = ++d->pic_count;
    r = &d->st[d->opened % VDEC_REPORTS];
    memset(r, 0, sizeof(*r));
    r->number = d->opened;
    r->feedback = feedback;
    r->index = index;
    r->field = d->field;
    r->result = VDEC_PENDING;
    AUNLOCK();
}

/* A call that failed, before or after its picture had a number. */
static void picture_failed(vdec *d, unsigned index, unsigned feedback)
{
    picture_open(d, index, feedback);
    picture_done(d, d->opened, VDPU383_RUN_HW_ERROR);
}

/* The register file is built: log it, run it (or write the fake pattern),
 * describe the result. */
static int finish(vdec *d, const V383_RegFile *rf, unsigned idx, unsigned status_report, unsigned w,
                  unsigned h, vdec_picture *out, char *err, size_t errlen)
{
    const uint8_t *pic = d->direct981 ? d->fb[0].cpu : d->zc == 1 ? d->fb[idx].cpu : d->surf[idx].cpu;
    /* (only the AV1 decoder of the RK3588 has them differ from d's) */
    const unsigned hor = d->in_tgt ? d->tgt.stride : d->hor, ver = d->in_tgt ? d->tgt.luma_rows : d->ver;

    double t_built = g_profile ? now_us() : 0, t_ran;
    vdec_fake_pic fake;

    picture_open(d, idx, status_report);
    memset(&fake, 0, sizeof(fake));
    if (g_fake)
        fake = fake_pic(d, pic, idx, status_report);

    reglog(d, rf);
    d->pictures++;
    if (async_codec(d) && d->in_tgt && !async_queue(d, rf, &fake)) {
        /* queued: the worker runs it (and writes the fake's pattern then,
         * so that a test sees a wait that is missing) */
        if (g_profile) {
            t_ran = now_us();
            if (d->prof.exit)
                d->prof.app += d->prof.enter - d->prof.exit;
            d->prof.prep += t_built - d->prof.enter;
            d->prof.call += t_ran - t_built;
            d->prof.n++;
        }
        ATOMIC_ADD(&g_stats.pictures, 1);
        ATOMIC_ADD(&g_stats.zero_copy, 1);
        ATOMIC_ADD(&g_stats.async, 1);
        out->number = d->opened;
        out->in_target = 1;
        out->data = NULL;
        out->stride = hor;
        out->luma_rows = ver;
        out->width = w;
        out->height = h;
        out->format = VDEC_FMT_NV12;
        if (g_profile)
            d->prof.exit = now_us();
        return 0;
    }
    /* a picture the caller reads, or run here: after every queued one */
    async_drain(d);
    if (g_path != VDEC_PATH_MEM) {
        int rc;

        t_built = g_profile ? now_us() : 0;
        rc = run(d, rf, err, errlen);
        /* A texture's pages were taken back (evicted) since it was
         * imported: the new pages at the same addresses, the same
         * registers again. Nothing was started. */
        if (rc == -2) {
            imports_refresh();
            rc = run(d, rf, err, errlen);
        }
        if (rc)
            return -1;
    } else {
        fake_delay();
    }
    t_ran = g_profile ? now_us() : 0;
    if (g_profile) {
        const VDPU383_RUN_OUT *o = d->run_out;

        if (d->prof.exit)
            d->prof.app += d->prof.enter - d->prof.exit;
        d->prof.prep += t_built - d->prof.enter;
        d->prof.call += t_ran - t_built;
        if (t_ran - t_built > d->prof.call_max)
            d->prof.call_max = t_ran - t_built;
        if (g_path != VDEC_PATH_MEM && o->regs[VDPU383_TIMING_MAGIC] == VDPU383_TIMING_MAGIC_VALUE) {
            d->prof.setup += o->regs[VDPU383_TIMING_SETUP_US];
            d->prof.hw += o->regs[VDPU383_TIMING_HW_US];
            d->prof.wake += o->regs[VDPU383_TIMING_WAKE_US];
            d->prof.drv += o->regs[VDPU383_TIMING_DRIVER_US];
            d->prof.nt++;
        }
        d->prof.n++;
    }
    /* the fake: the pattern, after the KMD (a test's) took the decode */
    if (g_fake)
        fake_pattern(&fake);
    if (fake.fails) {
        set_err(err, errlen, "the fake decoder fails picture %u", d->opened, 0);
        return -1;
    }
    picture_done(d, d->opened, VDPU383_RUN_OK);
    ATOMIC_ADD(&g_stats.pictures, 1);
    if (d->in_tgt)
        ATOMIC_ADD(&g_stats.zero_copy, 1);
    out->number = d->opened;
    out->in_target = (unsigned)d->in_tgt;
    out->data = d->in_tgt ? NULL : pic;
    out->stride = hor;
    out->luma_rows = ver;
    out->width = w;
    out->height = h;
    out->format = !d->opt.ten_bit ? VDEC_FMT_NV12 : d->dev == 981 ? VDEC_FMT_P010 : VDEC_FMT_NV15;
    if (g_profile)
        d->prof.exit = now_us();
    return 0;
}

static int check_codec(vdec *d, vdec_codec c, char *err, size_t errlen)
{
    if (!d || d->codec != c) {
        if (err && errlen)
            snprintf(err, errlen, "not a %s decoder", codec_names[c]);
        return -1;
    }
    return 0;
}

int vdec_h264_decode(vdec *d, const V383_DXVA_PicParams_H264 *pp,
                     const V383_DXVA_Qmatrix_H264 *qm, const uint8_t *bitstream,
                     unsigned bitstream_len, vdec_picture *out, char *err, size_t errlen)
{
    V383_H264Input bi;
    V383_RegFile rf;
    uint32_t in_use[VDEC_MAX_SURFACES / 32] = { 0 };
    unsigned idx, i, need, rc, w, h, fmo;

    picture_enter(d);
    if (check_codec(d, VDEC_CODEC_H264, err, errlen))
        goto fail;
    if (!pp || !bitstream || !bitstream_len) {
        set_err(err, errlen, "nothing to decode", 0, 0);
        goto fail;
    }
    if (V383_PP_GET(pp, V383_PP_FIELD_PIC_FLAG, 1))
        d->field = 1u + V383_PIC_FLAG(pp->CurrPic);
    if (pp->bit_depth_luma_minus8 || pp->bit_depth_chroma_minus8 ||
        V383_PP_GET(pp, V383_PP_CHROMA_FORMAT_IDC, 2) != 1) {
        set_err(err, errlen, "only 8-bit 4:2:0 (bit depth %u, chroma format %u)",
                pp->bit_depth_luma_minus8 + 8u, V383_PP_GET(pp, V383_PP_CHROMA_FORMAT_IDC, 2));
        goto fail;
    }
    w = (pp->wFrameWidthInMbsMinus1 + 1u) * 16u;
    h = (pp->wFrameHeightInMbsMinus1 + 1u) * 16u;
    fmo = V383_PP_GET(pp, V383_PP_FRAME_MBS_ONLY, 1);
    if (g_ip == 381 ? setup_geometry(d, w, h, fmo, v381_h264_colmv_size(w, h), v381_h264_rcb_size(w, h),
                                     err, errlen) :
                      setup_geometry(d, w, h, fmo, v383_h264_colmv_size(w, h, fmo), v383_h264_rcb_size(w, h, 1),
                                     err, errlen))
        goto fail;

    idx = V383_PIC_INDEX(pp->CurrPic);
    for (i = 0; i < 16; i++)
        if (!V383_PIC_UNUSED(pp->RefFrameList[i]))
            in_use[V383_PIC_INDEX(pp->RefFrameList[i]) / 32] |= 1u << (V383_PIC_INDEX(pp->RefFrameList[i]) % 32);
    take_over(d, idx, in_use);
    if (ensure_surface_pic(d, idx, 0, err, errlen) || place_current(d, idx, err, errlen))
        goto fail;
    /* A reference this process never decoded (a stream that starts on a
     * P picture): a zeroed surface, so every address is a buffer of ours. */
    for (i = 0; i < 16; i++)
        if (!V383_PIC_UNUSED(pp->RefFrameList[i]) &&
            ensure_surface(d, V383_PIC_INDEX(pp->RefFrameList[i]), err, errlen))
            goto fail;

    /* the buffers of a free slot, when pictures are queued */
    if (async_next_slot(d, err, errlen))
        goto fail;

    need = align_up(bitstream_len, 16) + 128;
    if (stream_room(d, need, bitstream_len, err, errlen))
        goto fail;
    memcpy(d->strm.cpu, bitstream, bitstream_len);

    memset(&bi, 0, sizeof(bi));
    bi.pp = pp;
    bi.qm = qm;
    bi.scaling_matrix_present = qm && !qm_is_flat(qm);
    bi.extra = NULL;
    bi.pps_id = V383_PPS_ID_FROM_STREAM;
    bi.stream_cpu = d->strm.cpu;
    bi.stream_dma = d->strm.dma;
    bi.stream_len = align_up(bitstream_len, 16);
    bi.aux_cpu = d->aux_shadow;
    bi.aux_dma = d->aux.dma;
    bi.rcb_dma = d->rcb.dma;
    bi.surfaces = d->vs;
    bi.num_surfaces = VDEC_MAX_SURFACES;
    bi.hor_stride = d->hor;
    bi.ver_stride = d->ver;

    rc = (unsigned)(g_ip == 381 ? v381_h264_build(&bi, &rf) : v383_h264_build(&bi, &rf));
    memcpy(d->aux.cpu, d->aux_shadow, d->aux_len);
    if (rc) {
        set_err(err, errlen, "register builder refused the picture (%d)", rc, 0);
        goto fail;
    }
    if (finish(d, &rf, idx, pp->StatusReportFeedbackNumber, d->width, d->height, out, err, errlen))
        goto fail;
    d->have_tgt = 0;
    return 0;

fail:
    if (d) {
        d->have_tgt = 0;
        picture_failed(d, pp ? V383_PIC_INDEX(pp->CurrPic) : 0, pp ? pp->StatusReportFeedbackNumber : 0xFFu);
    }
    count_error();
    return -1;
}

int vdec_hevc_decode(vdec *d, const V383_DXVA_PicParams_HEVC *pp, const V383_DXVA_Qmatrix_HEVC *qm,
                     const uint8_t *bitstream, unsigned bitstream_len, vdec_picture *out,
                     char *err, size_t errlen)
{
    V383_HevcInput bi;
    V383_RegFile rf;
    uint32_t in_use[VDEC_MAX_SURFACES / 32] = { 0 };
    unsigned idx, i, need, w, h, cb;
    int rc;

    picture_enter(d);
    if (check_codec(d, VDEC_CODEC_HEVC, err, errlen))
        goto fail;
    if (!pp || !bitstream || !bitstream_len) {
        set_err(err, errlen, "nothing to decode", 0, 0);
        goto fail;
    }
    /* the decoder's depth: 8 (Main) or, with ten_bit, 10 (Main 10), luma
     * and chroma alike; a Main 10 stream of 8-bit pictures is refused */
    if (V383_HEVC_CHROMA_FORMAT_IDC(pp) != 1 ||
        V383_HEVC_BIT_DEPTH_LUMA_MINUS8(pp) != (d->opt.ten_bit ? 2u : 0u) ||
        V383_HEVC_BIT_DEPTH_CHROMA_MINUS8(pp) != (d->opt.ten_bit ? 2u : 0u)) {
        set_err(err, errlen, d->opt.ten_bit ? "HEVC Main 10 decoder: 10-bit 4:2:0 only (bit depth %u, chroma format %u)"
                                            : "HEVC Main only (bit depth %u, chroma format %u)",
                V383_HEVC_BIT_DEPTH_LUMA_MINUS8(pp) + 8u, V383_HEVC_CHROMA_FORMAT_IDC(pp));
        goto fail;
    }
    if (V383_HEVC_SCALING_LIST_ENABLED(pp) && !qm) {
        set_err(err, errlen, "scaling lists enabled and no matrix buffer", 0, 0);
        goto fail;
    }
    if (v383_hevc_check_params(pp)) {
        set_err(err, errlen, "sequence or picture parameters HEVC does not have", 0, 0);
        goto fail;
    }
    w = v383_hevc_width(pp);
    h = v383_hevc_height(pp);
    /* As vdpu383test: the co-located MV size from the minimum coding block. */
    cb = 1u << (pp->log2_min_luma_coding_block_size_minus3 + 3);
    if (g_ip == 381 ? setup_geometry(d, w, h, cb, v381_hevc_colmv_size(w, h), v381_rcb_size(w, h), err, errlen) :
                      setup_geometry(d, w, h, cb, v383_hevc_colmv_size(w, h, cb), v383_hevc_rcb_size(w, h),
                                     err, errlen))
        goto fail;

    idx = V383_PIC_INDEX(pp->CurrPic);
    for (i = 0; i < 15; i++)
        if (pp->RefPicList[i].bPicEntry != 0xFF)
            in_use[V383_PIC_INDEX(pp->RefPicList[i]) / 32] |= 1u << (V383_PIC_INDEX(pp->RefPicList[i]) % 32);
    take_over(d, idx, in_use);
    if (ensure_surface_pic(d, idx, 0, err, errlen) || place_current(d, idx, err, errlen))
        goto fail;
    for (i = 0; i < 15; i++)
        if (pp->RefPicList[i].bPicEntry != 0xFF &&
            ensure_surface(d, V383_PIC_INDEX(pp->RefPicList[i]), err, errlen))
            goto fail;

    /* the buffers of a free slot, when pictures are queued */
    if (async_next_slot(d, err, errlen))
        goto fail;

    need = v383_hevc_stream_read_len(bitstream_len);
    if (stream_room(d, need, bitstream_len, err, errlen))
        goto fail;
    memcpy(d->strm.cpu, bitstream, bitstream_len);

    memset(&bi, 0, sizeof(bi));
    bi.pp = pp;
    bi.qm = qm;
    bi.extra = NULL;
    bi.stream_cpu = d->strm.cpu;
    bi.stream_dma = d->strm.dma;
    bi.stream_len = bitstream_len;
    bi.aux_cpu = d->aux_shadow;
    bi.aux_dma = d->aux.dma;
    bi.rcb_dma = d->rcb.dma;
    bi.surfaces = d->vs;
    bi.num_surfaces = VDEC_MAX_SURFACES;
    bi.hor_stride = d->hor;
    bi.ver_stride = d->ver;
    bi.rebuild_scratch = d->rps;

    rc = g_ip == 381 ? v381_hevc_build(&bi, &rf) : v383_hevc_build(&bi, &rf);
    memcpy(d->aux.cpu, d->aux_shadow, d->aux_len);
    if (rc) {
        set_err(err, errlen, rc == V383_E_UNSUPPORTED ? "no reference set table fits the picture's slices (%d)"
                                                      : "register builder refused the picture (%d)",
                (unsigned)rc, 0);
        goto fail;
    }
    if (finish(d, &rf, idx, pp->StatusReportFeedbackNumber, w, h, out, err, errlen))
        goto fail;
    d->have_tgt = 0;
    return 0;

fail:
    if (d) {
        d->have_tgt = 0;
        picture_failed(d, pp ? V383_PIC_INDEX(pp->CurrPic) : 0, pp ? pp->StatusReportFeedbackNumber : 0xFFu);
    }
    count_error();
    return -1;
}

int vdec_vp9_decode(vdec *d, const V383_DXVA_PicParams_VP9 *pp, const uint8_t *frame,
                    unsigned frame_len, vdec_picture *out, char *err, size_t errlen)
{
    V383_Vp9Input bi;
    V383_RegFile rf;
    unsigned idx, i, need;
    int rc;

    picture_enter(d);
    if (check_codec(d, VDEC_CODEC_VP9, err, errlen))
        goto fail;
    if (!pp || !frame || !frame_len) {
        set_err(err, errlen, "nothing to decode", 0, 0);
        goto fail;
    }
    /* profile 0, or with ten_bit profile 2 at 10 bit; 4:2:0 */
    if (pp->BitDepthMinus8Luma != (d->opt.ten_bit ? 2u : 0u) ||
        pp->BitDepthMinus8Chroma != (d->opt.ten_bit ? 2u : 0u) ||
        pp->profile != (d->opt.ten_bit ? 2u : 0u) || !V383_VP9_SUBSAMPLING_X(pp) || !V383_VP9_SUBSAMPLING_Y(pp)) {
        set_err(err, errlen, d->opt.ten_bit ? "VP9 profile 2 decoder: 10-bit 4:2:0 only (bit depth %u, profile %u)"
                                            : "VP9 profile 0 only (bit depth %u, profile %u)",
                pp->BitDepthMinus8Luma + 8u, pp->profile);
        goto fail;
    }
    if (pp->width > d->max_w || pp->height > d->max_h || !pp->width || !pp->height) {
        set_err(err, errlen, "frame %ux%u does not fit the decoder", pp->width, pp->height);
        goto fail;
    }
    decide_fixed(d);
    idx = V383_PIC_INDEX(pp->CurrPic);
    if (ensure_surface_pic(d, idx, 0, err, errlen) || place_current(d, idx, err, errlen))
        goto fail;
    for (i = 0; i < 3; i++)
        if (!V383_VP9_NO_SURFACE(pp->frame_refs[i]) &&
            ensure_surface(d, V383_PIC_INDEX(pp->frame_refs[i]), err, errlen))
            goto fail;
    for (i = 0; i < 8; i++)
        if (!V383_VP9_NO_SURFACE(pp->ref_frame_map[i]) &&
            ensure_surface(d, V383_PIC_INDEX(pp->ref_frame_map[i]), err, errlen))
            goto fail;

    /* the VDPU381 reads the frame from its first byte; the builder reads
     * its compressed header from the CPU view */
    need = g_ip == 381 ? v381_vp9_stream_read_len(frame_len) :
           (pp->uncompressed_header_size_byte_aligned & ~15u) + v383_vp9_stream_read_len(frame_len) + 16;
    if (stream_room(d, need, frame_len, err, errlen))
        goto fail;
    memcpy(d->strm.cpu, frame, frame_len);

    memset(&bi, 0, sizeof(bi));
    bi.pp = pp;
    bi.state = &d->vp9;
    bi.options = d->opt.vp9_options;
    bi.stream_dma = d->strm.dma;
    bi.stream_len = frame_len;
    bi.aux_cpu = d->aux.cpu;
    bi.aux_dma = d->aux.dma;
    bi.rcb_dma = d->rcb.dma;
    bi.colmv_dma[0] = d->colmv[0].dma;
    bi.colmv_dma[1] = d->colmv[1].dma;
    bi.surfaces = d->vs;
    bi.num_surfaces = VDEC_MAX_SURFACES;
    bi.hor_stride = d->hor;
    bi.ver_stride = d->ver;

    if (g_ip == 381) {
        V381_Vp9Input b1;

        memset(&b1, 0, sizeof(b1));
        b1.pp = pp;
        b1.state = d->vp9_381;
        b1.options = d->opt.vp9_options;        /* the low bits mean the same as V383_VP9_OPT_* */
        b1.stream_cpu = d->strm.cpu;
        b1.stream_dma = d->strm.dma;
        b1.stream_len = frame_len;
        b1.aux_cpu = d->aux.cpu;
        b1.aux_dma = d->aux.dma;
        b1.rcb_dma = d->rcb.dma;
        b1.colmv_dma[0] = d->colmv[0].dma;
        b1.colmv_dma[1] = d->colmv[1].dma;
        b1.surfaces = d->vs;
        b1.num_surfaces = VDEC_MAX_SURFACES;
        b1.hor_stride = d->hor;
        b1.ver_stride = d->ver;
        rc = v381_vp9_build(&b1, &rf);
    } else {
        rc = v383_vp9_build(&bi, &rf);
    }
    if (rc) {
        set_err(err, errlen, "register builder refused the frame (%d)", (unsigned)rc, 0);
        goto fail;
    }
    if (finish(d, &rf, idx, pp->StatusReportFeedbackNumber, pp->width, pp->height, out, err, errlen)) {
        if (g_ip == 381)
            v381_vp9_failed(d->vp9_381);
        else
            v383_vp9_failed(&d->vp9);
        goto fail;
    }
    d->have_tgt = 0;
    return 0;

fail:
    if (d) {
        d->have_tgt = 0;
        picture_failed(d, pp ? V383_PIC_INDEX(pp->CurrPic) : 0, pp ? pp->StatusReportFeedbackNumber : 0xFFu);
    }
    count_error();
    return -1;
}

/* Surface i of the AV1 decoder (dev 981): output and reference picture in
 * one buffer, zeroed, so every address a frame names is a buffer of ours. */
static int ensure_surface_981(vdec *d, unsigned i, char *err, size_t errlen)
{
    if (i >= V383_AV1_MAX_SURFACES) {
        set_err(err, errlen, "texture index %u: the AV1 decoder keeps state for %u surfaces", i,
                V383_AV1_MAX_SURFACES);
        return -1;
    }
    if (d->surf[i].handle)
        return 0;
    if (buf_alloc_zero_on(981, d->surf_size, &d->surf[i])) {
        set_err(err, errlen, "surface %u (%u bytes) not allocated", i, d->surf_size);
        return -1;
    }
    d->s981[i].ref_dma = d->surf[i].dma + d->out_size;
    if (d->direct981)                   /* the output: place_981 */
        return 0;
    d->s981[i].out_luma_dma = d->surf[i].dma;
    d->s981[i].out_chroma_dma = d->surf[i].dma + d->hor * d->ver;
    return 0;
}

/*
 * Where the output of the current picture goes: the application's texture,
 * at its pitch and rows, else fb[0]. The references are the decoder's own
 * tiled pictures, so nothing depends on where an output went, and each
 * picture is decided on its own. *stride and *rows as the builder takes
 * them.
 *
 * Rows: mainline gives this post-processor multiples of 16 only. A texture
 * with fewer (1080) is taken with av1_zero_copy 2 alone, once a board has
 * shown that it writes no row more (vdpu383test --out-rows).
 */
static int place_981(vdec *d, unsigned idx, unsigned frame_h, unsigned *stride, unsigned *rows, char *err,
                     size_t errlen)
{
    const vdec_target *t = &d->tgt;
    const unsigned row = align_up(d->max_w, 16) * (d->opt.ten_bit ? 2u : 1u);
    int fits;

    d->in_tgt = 0;
    d->cur_imp = NULL;
    *stride = d->hor;
    *rows = 0;
    if (!d->direct981)
        return 0;
    fits = d->have_tgt && t->token && t->stride % (g_fake_any_layout ? 16 : 64) == 0 && t->stride >= row && t->stride <= 16384 &&
           t->offset % (g_fake_any_layout ? 16 : 256) == 0 && t->luma_rows <= 16384 && t->luma_rows % 2 == 0 &&
           t->offset + (uint64_t)t->stride * t->luma_rows * 3 / 2 <= (uint64_t)t->pages * 4096 &&
           (t->luma_rows >= d->ver || (d->opt.av1_zero_copy >= 2 && t->luma_rows >= align_up(frame_h, 2)));
    if (fits) {
        vdec_import *im = import_get(t, 981);

        if (im && t->offset + (uint64_t)t->stride * t->luma_rows * 3 / 2 <= im->size && (!g_fake || im->fake)) {
            /* a queued picture of the other decoder there, or one that
             * refers to it, comes first */
            vdec_sync_texture(t->token, t->offset, (uint64_t)t->stride * t->luma_rows * 3 / 2, 1);
            d->s981[idx].out_luma_dma = im->dma + (uint32_t)t->offset;
            d->s981[idx].out_chroma_dma = d->s981[idx].out_luma_dma + t->stride * t->luma_rows;
            *stride = t->stride;
            *rows = t->luma_rows < d->ver ? t->luma_rows : 0;
            d->in_tgt = 1;
            d->cur_imp = im;
            return 0;
        }
    }
    if (!d->fb[0].handle && buf_alloc_zero_on(981, v981_av1_out_size(d->hor, d->ver), &d->fb[0])) {
        set_err(err, errlen, "output picture (%u bytes) not allocated", v981_av1_out_size(d->hor, d->ver), 0);
        return -1;
    }
    d->s981[idx].out_luma_dma = d->fb[0].dma;
    d->s981[idx].out_chroma_dma = d->fb[0].dma + d->hor * d->ver;
    return 0;
}

/* AV1 on the RK3588's AV1 decoder: vdpu383test decode --ip 981
 * --dxva-only's sequence (decode_cb_981). */
static int av1_decode_981(vdec *d, const V383_DXVA_PicParams_AV1 *pp, const V383_DXVA_Tile_AV1 *tiles,
                          unsigned num_tiles, const uint8_t *data, unsigned data_len, vdec_picture *out,
                          char *err, size_t errlen)
{
    V981_Av1Input bi;
    V383_RegFile rf;
    unsigned idx = pp->CurrPicTextureIndex, i, len = 0, stride, rows;
    int rc;

    for (i = 0; i < num_tiles; i++) {
        if ((uint64_t)tiles[i].DataOffset + tiles[i].DataSize > data_len || !tiles[i].DataSize) {
            set_err(err, errlen, "tile %u outside the bitstream (%u bytes)", i, data_len);
            return -1;
        }
        if (tiles[i].DataOffset + tiles[i].DataSize > len)
            len = tiles[i].DataOffset + tiles[i].DataSize;
    }
    if (ensure_surface_981(d, idx, err, errlen))
        return -1;
    for (i = 0; i < 8; i++)
        if (pp->RefFrameMapTextureIndex[i] < V383_AV1_MAX_SURFACES &&
            ensure_surface_981(d, pp->RefFrameMapTextureIndex[i], err, errlen))
            return -1;
    if (place_981(d, idx, pp->height, &stride, &rows, err, errlen))
        return -1;
    if (stream_room(d, len + 4096, len, err, errlen))
        return -1;
    memcpy(d->strm.cpu, data, len);

    memset(&bi, 0, sizeof(bi));
    bi.pp = pp;
    bi.tiles = tiles;
    bi.num_tiles = num_tiles;
    bi.state = d->av1_981;
    bi.stream_dma = d->strm.dma;
    bi.stream_len = len;
    bi.stream_buf_len = d->strm.size;
    bi.tile_size_bytes = 0;             /* from the gaps between the tiles */
    bi.error_resilient = -1;            /* as the spec forces it */
    bi.aux_cpu = d->aux.cpu;
    bi.aux_dma = d->aux.dma;
    bi.aux_size = d->aux.size;
    bi.surfaces = d->s981;
    bi.num_surfaces = V383_AV1_MAX_SURFACES;
    bi.pic_width = align_up(d->max_w, 16);
    bi.pic_height = d->ver;
    bi.out_stride = stride;
    bi.out_rows = rows;
    rc = v981_av1_build(&bi, &rf);
    if (rc) {
        set_err(err, errlen, "register builder refused the frame (%d)", (unsigned)rc, 0);
        return -1;
    }
    if (finish(d, &rf, idx, pp->StatusReportFeedbackNumber, pp->width, pp->height, out, err, errlen)) {
        v981_av1_failed(d->av1_981);
        return -1;
    }
    return 0;
}

int vdec_av1_decode(vdec *d, const V383_DXVA_PicParams_AV1 *pp, const V383_DXVA_Tile_AV1 *tiles,
                    unsigned num_tiles, const uint8_t *data, unsigned data_len, vdec_picture *out,
                    char *err, size_t errlen)
{
    V383_Av1Input bi;
    V383_RegFile rf;
    uint64_t sum = 0;
    unsigned idx, i, need, len, hdr = d && d->opt.av1_synth ? 16 : 0, rcb;
    int rc;

    picture_enter(d);
    if (check_codec(d, VDEC_CODEC_AV1, err, errlen))
        goto fail;
    if (!pp || !tiles || !num_tiles || !data) {
        set_err(err, errlen, "nothing to decode", 0, 0);
        goto fail;
    }
    /* Main, 8 bit or, with ten_bit, 10: a decoder of one depth, its
     * surfaces are sized for it */
    if (pp->bitdepth != (d->opt.ten_bit ? 10u : 8u) || pp->seq_profile != 0) {
        set_err(err, errlen, d->opt.ten_bit ? "AV1 decoder for Main 10 bit (bit depth %u, profile %u)"
                                            : "AV1 Main 8 bit only (bit depth %u, profile %u)",
                pp->bitdepth, pp->seq_profile);
        goto fail;
    }
    if (pp->width > d->max_w || pp->height > d->max_h || !pp->width || !pp->height) {
        set_err(err, errlen, "frame %ux%u does not fit the decoder", pp->width, pp->height);
        goto fail;
    }
    if (d->dev == 981) {
        if (av1_decode_981(d, pp, tiles, num_tiles, data, data_len, out, err, errlen))
            goto fail;
        d->have_tgt = 0;
        return 0;
    }
    for (i = 0; i < num_tiles; i++) {
        if ((uint64_t)tiles[i].DataOffset + tiles[i].DataSize > data_len || !tiles[i].DataSize) {
            set_err(err, errlen, "tile %u outside the bitstream (%u bytes)", i, data_len);
            goto fail;
        }
        sum += (uint64_t)tiles[i].DataSize + 4;
    }
    /* one per tile of the frame, none of the bytes twice: the stream made
     * of them (v383_av1_synth_stream) is then as long as the data at most */
    if (num_tiles != (unsigned)pp->tiles.cols * pp->tiles.rows || sum > (uint64_t)data_len + 4ull * num_tiles) {
        set_err(err, errlen, "%u tiles for a frame of %u", num_tiles, (unsigned)pp->tiles.cols * pp->tiles.rows);
        goto fail;
    }
    idx = pp->CurrPicTextureIndex;
    if (idx >= V383_AV1_MAX_SURFACES) {
        set_err(err, errlen, "texture index %u: the AV1 decoder keeps state for %u surfaces", idx,
                V383_AV1_MAX_SURFACES);
        goto fail;
    }
    decide_fixed(d);
    if (ensure_surface_pic(d, idx, 0, err, errlen) || place_current(d, idx, err, errlen))
        goto fail;
    for (i = 0; i < 8; i++)
        if (pp->RefFrameMapTextureIndex[i] < V383_AV1_MAX_SURFACES &&
            ensure_surface(d, pp->RefFrameMapTextureIndex[i], err, errlen))
            goto fail;
    /* frame_refs[i].Index is a slot of RefFrameMapTextureIndex, whose
     * surfaces are all there now. */

    need = v383_av1_stream_read_len((unsigned)sum + 16 + hdr) + 64;
    if (stream_room(d, need, 0, err, errlen))
        goto fail;
    len = v383_av1_synth_stream(pp, tiles, num_tiles, data, d->opt.av1_synth, hdr, d->strm.cpu, d->strm.size);
    if (!len) {
        set_err(err, errlen, "no room for the stream (%u tiles)", num_tiles, 0);
        goto fail;
    }
    rcb = v383_av1_rcb_size(pp) + 4096;
    if (d->rcb.size < rcb) {
        buf_free(&d->rcb);
        if (buf_alloc_zero(rcb, &d->rcb)) {
            set_err(err, errlen, "row buffer (%u bytes) not allocated", rcb, 0);
            goto fail;
        }
    }

    memset(&bi, 0, sizeof(bi));
    bi.pp = pp;
    bi.extra = NULL;
    bi.state = &d->av1;
    bi.stream_dma = d->strm.dma;
    bi.stream_len = len;
    bi.tile_size_bytes = 4;
    bi.frame_header_bits = hdr * 8;
    bi.aux_cpu = d->aux.cpu;
    bi.aux_dma = d->aux.dma;
    bi.rcb_dma = d->rcb.dma;
    bi.surfaces = d->as;
    bi.num_surfaces = V383_AV1_MAX_SURFACES;
    bi.hor_stride = d->hor;
    bi.ver_stride = d->ver;

    rc = v383_av1_build(&bi, &rf);
    if (rc) {
        set_err(err, errlen, "register builder refused the frame (%d)", (unsigned)rc, 0);
        goto fail;
    }
    if (finish(d, &rf, idx, pp->StatusReportFeedbackNumber, pp->width, pp->height, out, err, errlen)) {
        v383_av1_failed(&d->av1);
        goto fail;
    }
    d->have_tgt = 0;
    return 0;

fail:
    if (d) {
        d->have_tgt = 0;
        picture_failed(d, pp ? pp->CurrPicTextureIndex : 0, pp ? pp->StatusReportFeedbackNumber : 0xFFu);
    }
    count_error();
    return -1;
}

unsigned vdec_grey_slice(unsigned mbs, uint8_t *out, unsigned cap)
{
    /* start code; nal_unit_type 5; then, bit by bit: first_mb_in_slice 0 (1),
     * slice_type 7 (0001000), pic_parameter_set_id 0 (1), frame_num 0 (0000),
     * idr_pic_id 0 (1), no_output_of_prior_pics_flag 0, long_term_reference_flag
     * 0, slice_qp_delta 0 (1): 17 bits. Each macroblock is a byte, 00100111:
     * mb_type 3 (Intra 16x16, DC, no coefficients), chroma DC, mb_qp_delta 0,
     * an empty DC block (CAVLC). All of it one bit late, and no zeros to escape. */
    static const uint8_t head[] = { 0, 0, 1, 0x65, 0x88, 0x84 };
    unsigned n = sizeof(head), i;

    if (cap < n + mbs + 1 || !mbs)
        return 0;
    memcpy(out, head, n);
    out[n++] = 0x80 | 0x27 >> 1;
    for (i = 1; i < mbs; i++)
        out[n++] = (uint8_t)(0x27 << 7 | 0x27 >> 1);
    out[n++] = (uint8_t)(0x27 << 7 | 0x40);     /* the last bit, then rbsp_trailing_bits */
    return n;
}

static int all_are(const uint8_t *p, unsigned n, uint8_t a, uint8_t b)
{
    unsigned i;

    for (i = 0; i < n; i++)
        if (p[i] != (i & 1 ? b : a))
            return 0;
    return 1;
}

static int try_large(unsigned width, unsigned height, char *err, size_t errlen)
{
    const unsigned mbs = (width / 16) * (height / 16);
    V383_DXVA_PicParams_H264 pp;
    vdec_options opt;
    vdec_picture pic;
    uint8_t *slice = (uint8_t *)malloc(mbs + 16u), *row = (uint8_t *)malloc(width);
    vdec *d = NULL;
    unsigned n, y;
    int ok = 0;

    memset(&opt, 0, sizeof(opt));
    opt.no_zero_copy = 1;
    if (slice && row)
        d = vdec_create(VDEC_CODEC_H264, width, height, &opt, err, errlen);
    else
        set_err(err, errlen, "no memory for a picture of %ux%u", width, height);
    if (!d)
        goto out;
    n = vdec_grey_slice(mbs, slice, mbs + 16u);
    memset(&pp, 0, sizeof(pp));
    pp.wFrameWidthInMbsMinus1 = (unsigned short)(width / 16 - 1);
    pp.wFrameHeightInMbsMinus1 = (unsigned short)(height / 16 - 1);
    memset(pp.RefFrameList, 0xFF, sizeof(pp.RefFrameList));
    pp.num_ref_frames = 1;
    V383_PP_SET(&pp, V383_PP_CHROMA_FORMAT_IDC, 2, 1);
    V383_PP_SET(&pp, V383_PP_REF_PIC_FLAG, 1, 1);
    V383_PP_SET(&pp, V383_PP_MBS_CONSECUTIVE, 1, 1);
    V383_PP_SET(&pp, V383_PP_FRAME_MBS_ONLY, 1, 1);
    V383_PP_SET(&pp, V383_PP_INTRA_PIC, 1, 1);
    pp.pic_order_cnt_type = 2;
    pp.direct_8x8_inference_flag = 1;
    pp.ContinuationFlag = 1;
    pp.StatusReportFeedbackNumber = 128;        /* the fake's pattern is then grey too, but for Cr */
    if (vdec_h264_decode(d, &pp, NULL, slice, n, &pic, err, errlen))
        goto out;
    /* a row of every macroblock row; copied first, the memory is uncached */
    ok = pic.data != NULL;
    for (y = 8; ok && y < height + height / 2; y += y < height ? 16 : 8) {
        memcpy(row, pic.data + (size_t)(y < height ? y : pic.luma_rows + y - height) * pic.stride, width);
        ok = all_are(row, width, 128, g_fake && y >= height ? vdec_fake_chroma_v(0) : 128);
    }
    if (!ok)
        set_err(err, errlen, "a grey picture of %ux%u came out wrong", width, height);
out:
    if (d)
        vdec_destroy(d);
    free(slice);
    free(row);
    return ok;
}

int vdec_large_tried(vdec_codec codec, unsigned width, unsigned height, char *err, size_t errlen)
{
    static struct { unsigned w, h; int ok; } tried[8];
    static unsigned count;
    unsigned i;
    int ok;

    width = align_up(width, 16);
    height = align_up(height, 16);
    if (codec != VDEC_CODEC_H264 || (uint64_t)width * height <= VDEC_LARGE)
        return 1;
    GLOCK();
    for (i = 0; i < count && i < 8; i++)
        if (tried[i].w == width && tried[i].h == height) {
            ok = tried[i].ok;
            GUNLOCK();
            if (!ok)
                set_err(err, errlen, "the decoder failed at %ux%u before", width, height);
            return ok;
        }
    GUNLOCK();
    ok = try_large(width, height, err, errlen);
    GLOCK();
    tried[count % 8].w = width;
    tried[count % 8].h = height;
    tried[count % 8].ok = ok;
    count++;
    GUNLOCK();
    return ok;
}

void vdec_get_stats(vdec_stats *s)
{
    *s = g_stats;
    s->can_import = (unsigned)g_can_import;
    s->driver_runs = 0;
    s->kmd_calls = g_kmd_calls;
    if (g_state == 1 && g_path != VDEC_PATH_MEM) {
        VDPU383_INFO info;
        unsigned got = 0;
        memset(&info, 0, sizeof(info));
        if (dev_call(IOCTL_VDPU383_GET_INFO, NULL, 0, &info, sizeof(info), &got)) {
            s->driver_runs = info.runs;
            if (got >= offsetof(VDPU383_INFO, iommu) + sizeof(info.iommu))
                s->iommu = info.iommu;
            if (got >= offsetof(VDPU383_INFO, session_runs) + sizeof(info.session_runs))
                s->session_runs = info.session_runs;
        }
    }
}
