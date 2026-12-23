// SPDX-License-Identifier: GPL-2.0
/*
 * One entry for libFuzzer: the first byte picks what the rest is given to.
 *   0  the size and clipping checks before a CPU copy (bounds.h, rotate.h),
 *      followed by the copy itself
 *   1  the commands of a render, and the escapes' rule
 *   2  a video decoder call (video/vdec_kmd.h) and its register check
 *   3  malicsf's requests, as its device receives them
 *   4  maliwddm's CSF backend: allocations, submissions, escapes, resets
 * 3 and 4 take a list of steps: a byte for the kind, two for the length,
 * the bytes; or a request built from those bytes by shape.h. A step can
 * also run while another one waits, as a second thread's would, the last
 * close of the file among them. Anything but a clean return is a bug: the sanitizers', a
 * rule of stub.c broken, or memory left at the end.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stub.h"
#include "shape_csf.h"
#ifndef FILE_READ_ACCESS
#define FILE_READ_ACCESS 1
#define FILE_WRITE_ACCESS 2
#endif
#include "../../drivers/maliwddm/bounds.h"
#include "../../drivers/maliwddm/rotate.h"
#include "../../video/vdpu383/vdpu383_ioctl.h"
#include "../../video/vdpu383/lib/vdpu383_h264.h"
#include "../../video/vdec_kmd.h"

#define NEED(c) do { if (!(c)) { fprintf(stderr, "fuzz: %s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

/* ---- 0: pixels ---- */

static void pixels(struct in *in)
{
    struct { u32 w, h, pitch; } d, s;
    s32 r[4], sl, st, dl, dt;
    static const u32 degs[4] = { 0, 90, 180, 270 };
    u32 dbytes, sbytes, deg, y;
    u8 *dst, *src;
    MW_CLIP c;
    int blt;

    get(in, &d, sizeof(d));
    get(in, &s, sizeof(s));
    get(in, r, sizeof(r));
    sl = (s32)get32(in);
    st = (s32)get32(in);
    dl = (s32)get32(in);
    dt = (s32)get32(in);
    dbytes = get16(in) * 4u;
    sbytes = get16(in) * 4u;
    blt = get8(in);
    deg = degs[blt >> 6];
    blt &= 1;
    if (!MwPixelsFit(d.w, d.h, d.pitch, dbytes) || (blt && !MwPixelsFit(s.w, s.h, s.pitch, sbytes)))
        return;
    if (!d.pitch) d.pitch = d.w * 4;
    if (!s.pitch) s.pitch = s.w * 4;
    dst = calloc(1, dbytes);
    src = calloc(1, sbytes ? sbytes : 1);
    NEED(dst && src);
    if (deg && blt) {
        unsigned lw, lh;

        MwRotLogicalSize(deg, d.w, d.h, &lw, &lh);
        if (MwClipBlt(r[0], r[1], r[2], r[3], 1, sl, st, dl, dt, (s32)lw, (s32)lh, (s32)s.w, (s32)s.h, &c)) {
            MW_ROT_RECT l = { c.Left, c.Top, c.Right, c.Bottom };

            MwRotCopy(deg, dst, (long)d.pitch, d.w, d.h, src, (long)s.pitch, c.Dx, c.Dy, &l);
        }
    } else if (MwClipBlt(r[0], r[1], r[2], r[3], blt, sl, st, dl, dt, (s32)d.w, (s32)d.h, (s32)s.w, (s32)s.h, &c)) {
        NEED(c.Left >= 0 && c.Top >= 0 && c.Right <= (s32)d.w && c.Bottom <= (s32)d.h);
        for (y = (u32)c.Top; y < (u32)c.Bottom; y++) {
            u8 *to = dst + (usize)y * d.pitch + (usize)c.Left * 4;
            usize n = (usize)(c.Right - c.Left) * 4;

            if (blt)
                memcpy(to, src + (usize)((s32)y + c.Dy) * s.pitch + (usize)(c.Left + c.Dx) * 4, n);
            else
                memset(to, 0x5a, n);
        }
    }
    free(dst);
    free(src);
}

/* ---- 1: commands ---- */

static void commands(struct in *in)
{
    MW_CSF_COMMAND c;
    MW_COMMAND j;
    u32 group = get32(in), queues = get8(in) % 5;

    get(in, &c, sizeof(c));
    get(in, &j, sizeof(j));
    if (MwCsfCommandOk(&c, group, queues)) {
        NEED((c.Queue & 0xff) < queues && c.Group == group);
        NEED(!(c.StreamAddr & 63) && !(c.StreamSize & 7) && c.StreamSize);
        NEED(c.StreamAddr + c.StreamSize > c.StreamAddr);
    }
    if (MwJobCommandOk(&j))
        NEED(j.Slot < 2 && j.Jc);
    (void)MwEscapeNeedsAdmin(get32(in), get32(in));
}

/* ---- 2: the video decoder ---- */

static unsigned lookup(void *ctx, unsigned addr)
{
    (void)ctx;
    return addr & 1 ? V383_ADDR_OK : addr & 2 ? V383_ADDR_DEAD : 99;
}

static void decoder(struct in *in)
{
    static const unsigned ips[3] = { 383, 381, 981 };
    VDEC_KMD_CALL c;
    unsigned regs[V383_NUM_REGS], mask[V383_NUM_REGS / 32 + 1], r, bad = 0, ip = ips[get8(in) % 3];
    unsigned size = get8(in) & 1 ? (unsigned)sizeof(c) : get16(in);

    get(in, &c, sizeof(c));
    if (vdec_kmd_check(&c, size, get8(in) & 1) == VDEC_KMD_OK && c.Ioctl != VDEC_KMD_PROBE) {
        NEED(size >= sizeof(c) && c.InSize <= VDEC_KMD_DATA && c.OutSize <= VDEC_KMD_DATA);
        if (c.Ioctl == IOCTL_VDPU383_RUN)
            NEED(((VDPU383_RUN_IN *)(void *)c.Data)->timeout_ms <= V383_SESSION_TIMEOUT_MS);
    }
    get(in, mask, sizeof(mask));
    for (r = 0; r < V383_NUM_REGS; r++)
        regs[r] = in->n ? get8(in) : 1;
    if (v38x_check_addrs(ip, regs, mask, lookup, NULL, &bad) == VDPU383_RUN_OK) {
        for (r = 0; r < V383_NUM_REGS; r++)
            if ((mask[r / 32] >> (r % 32) & 1) && ip == 381)
                NEED(r < 320);
    } else {
        NEED(bad < V383_NUM_REGS);
    }
}

/* ---- 3 and 4: steps ---- */

static struct stub st;
static struct in steps;
static int waiting;
static u32 waits;               /* in the request that runs now */

static void rules(void)
{
    if (st.error) {
        fprintf(stderr, "fuzz: %s\n", st.error);
        abort();
    }
}

/* The next step's bytes, in memory of its exact size (so ASan sees its
 * end), with room for room more in front. */
static u8 *step(u8 *kind, usize *len, usize room)
{
    u8 *b;

    if (!steps.n)
        return NULL;
    *kind = get8(&steps);
    *len = get16(&steps) & 0xfff;
    if (*len > steps.n)
        *len = steps.n;
    b = malloc(room + *len + (room + *len == 0));
    NEED(b);
    memset(b, 0, room);
    get(&steps, b + room, *len);
    return b;
}

static void finish(void)
{
    rules();
    /* A group the MCU never let go of keeps its memory on purpose. */
    if (st.allocs && !st.mcu_dead && !st.mmu_dead) {
        fprintf(stderr, "fuzz: %u allocations left\n", st.allocs);
        abort();
    }
    stub_drain(&st);
}

/* Two programs with the device open. */
static struct csf_file files[2];
static int closed[2];

/* No answer names the driver's own memory. */
static NO_COVERAGE void no_pointers(const u8 *b, u8 *was, usize len)
{
    size_t i = 0;
    uint64_t v;
    u32 k;

    while (shape_word(b, was, len, &i, &v))
        for (k = 0; k < st.nlive; k++)
            NEED(v != (uint64_t)(uintptr_t)st.live[k]);
    free(was);
}

static const u32 nrs[] = {
    MALIKM_NR_GET_CAP, MALIKM_NR_PANTHOR_DEV_QUERY, MALIKM_NR_PANTHOR_VM_CREATE, MALIKM_NR_PANTHOR_VM_DESTROY,
    MALIKM_NR_PANTHOR_VM_BIND, MALIKM_NR_PANTHOR_VM_GET_STATE, MALIKM_NR_PANTHOR_BO_CREATE,
    MALIKM_NR_PANTHOR_BO_MMAP_OFFSET, MALIKM_NR_GEM_CLOSE, MALIKM_NR_PANTHOR_BO_SET_LABEL,
    MALIKM_NR_PANTHOR_BO_SYNC, MALIKM_NR_PANTHOR_BO_QUERY_INFO, MALIKM_NR_PANTHOR_GROUP_CREATE,
    MALIKM_NR_PANTHOR_GROUP_DESTROY, MALIKM_NR_PANTHOR_GROUP_SUBMIT, MALIKM_NR_PANTHOR_GROUP_GET_STATE,
    MALIKM_NR_PANTHOR_TILER_HEAP_CREATE, MALIKM_NR_PANTHOR_TILER_HEAP_DESTROY,
    MALIKM_NR_PANTHOR_SET_USER_MMIO_OFFSET, MALIKM_NR_SYNCOBJ_CREATE, MALIKM_NR_SYNCOBJ_DESTROY,
    MALIKM_NR_SYNCOBJ_WAIT, MALIKM_NR_SYNCOBJ_TIMELINE_WAIT, MALIKM_NR_SYNCOBJ_RESET, MALIKM_NR_SYNCOBJ_SIGNAL,
    MALIKM_NR_SYNCOBJ_TIMELINE_SIGNAL, MALIKM_NR_SYNCOBJ_QUERY, MALIKM_NR_SYNCOBJ_TRANSFER,
    MALIKM_NR_SYNCOBJ_EXPORT_SEQ, MALIKM_NR_SYNCOBJ_IMPORT_SEQ,
};
#define NNR (sizeof(nrs) / sizeof(nrs[0]))

/* What the GPU, the firmware or the clock does: kinds 0xf8 and up. */
static void hardware(u8 kind, struct in in, struct csf_file *f)
{
    u32 g = get8(&in) % CSF_FILE_GROUPS, q = get8(&in) % CSF_MAX_QUEUES;

    switch (kind) {
    case 0xf8:
        stub_seqno(f->groups[g], q, get64v(&in), get8(&in) & 1);
        break;
    case 0xf9: {
        u64 heap = get64v(&in);
        struct csf_vm *vm = f->vms[0];
        u32 a = get32(&in), b = get32(&in), c = get32(&in);

        /* a stream names any address; one near the VM's heaps is likelier */
        stub_oom(&st, g, q, vm && heap < 4096 ? vm->heap_ctx_va + heap : heap, a, b, c);
        break;
    }
    case 0xfa:
        st.mmu_dead = 1;
        break;
    case 0xfb:
        st.mcu_dead = 1;
        break;
    case 0xfc:
        st.left = get32(&in) & 0xfffff;
        break;
    case 0xfd:          /* the queue's jobs so far are done */
        if (f->groups[g] && q < f->groups[g]->nqueues)
            stub_seqno(f->groups[g], q, f->groups[g]->queues[q]->submitted, 0);
        break;
    default:
        st.now += get32(&in);
        break;
    }
    csf_service(&st.dev);
}

static int transport_step(void)
{
    u8 kind, *b;
    usize len, info = 0, room = sizeof(MALIKM_DRM_HEADER);
    int raw;
    u32 i;

    if (steps.n && *steps.p == 0xf0)
        room = 0;               /* a whole request, header and all */
    b = step(&kind, &len, room);
    if (!b)
        return 0;
    raw = kind == 0xf0;
    for (i = 0; i < 2 && !waiting; i++)
        if (closed[i]) {
            csf_file_open(&st.dev, &files[i]);
            closed[i] = 0;
        }
    if (kind >= 0xf8) {
        struct in in = { b + room, len };

        st.os.lock(&st);
        hardware(kind, in, &files[0]);
        st.os.unlock(&st);
    } else if (kind == 0xf4) {
        /* The last handle closes, whether or not a request still waits. */
        i = len ? b[room] & 1 : 0;
        if (!closed[i]) {
            st.os.lock(&st);
            csf_file_close(&st.dev, &files[i]);
            st.os.unlock(&st);
            closed[i] = 1;
        }
    } else if (kind >= 0xd0 && kind <= 0xef) {
        struct in in = { b + room, len };
        const struct shape *s = &csf_shapes[get8(&in) % NSHAPES];
        usize n = shape_len(&in, s), tail = s->size;
        u8 *m = malloc(room + n);

        NEED(m);
        memset(m, 0, room + n);
        ((MALIKM_DRM_HEADER *)(void *)m)->Nr = s->nr;
        ((MALIKM_DRM_HEADER *)(void *)m)->Size = (u32)n;
        shape_fill(&in, m + room, n, 0, s, &tail, 0);
        i = kind < 0xe0;        /* the second program */
        if (!closed[i]) {
            u8 *was = shape_copy(m, room + n);

            NEED(csf_transport(&st.dev, &files[i], IOCTL_MALIKM_DRM, m, room + n, room + n, &info) == 0);
            NEED(info == room + n);
            no_pointers(m, was, room + n);
        }
        free(m);
    } else if (!closed[0]) {
        u32 code = kind == 0xf1 ? IOCTL_MALIKM_MAP : kind == 0xf2 ? IOCTL_MALIKM_UNMAP :
                   kind == 0xf3 ? IOCTL_MALIKM_VERSION : IOCTL_MALIKM_DRM;
        u8 *was;

        if (!raw) {
            ((MALIKM_DRM_HEADER *)(void *)b)->Nr = nrs[kind % NNR];
            ((MALIKM_DRM_HEADER *)(void *)b)->Size = (u32)len;
        }
        was = shape_copy(b, room + len);
        (void)csf_transport(&st.dev, &files[0], code, b, room + len, room + len, &info);
        NEED(info <= room + len);
        /* a mapping's address is the program's own */
        if (code == IOCTL_MALIKM_DRM)
            no_pointers(b, was, room + len);
        else
            free(was);
    }
    free(b);
    rules();
    return 1;
}

static void transport_wait(struct stub *s)
{
    if (waiting)
        return;
    /* A wait without a timeout ends when its syncobj goes, here at the
     * latest. */
    if (++waits > 80) {
        u32 h, i;

        s->os.lock(s);
        for (i = 0; i < 2; i++)
            for (h = 1; h <= files[i].nsos; h++) {
                struct csf_syncobj_destroy a = { h, 0 };

                (void)csf_ioctl(&s->dev, &files[i], MALIKM_NR_SYNCOBJ_DESTROY, (u8 *)&a, sizeof(a));
            }
        s->os.unlock(s);
        return;
    }
    waiting = 1;
    (void)transport_step();
    waiting = 0;
}

static void transport(struct in in)
{
    steps = in;
    stub_init(&st, 24u << 20);
    if (stub_up(&st))
        return;
    st.in_wait = transport_wait;
    csf_file_open(&st.dev, &files[0]);
    csf_file_open(&st.dev, &files[1]);
    closed[0] = closed[1] = 0;
    waits = 0;
    while (transport_step())
        waits = 0;
    st.in_wait = NULL;
    st.os.lock(&st);
    if (!closed[0])
        csf_file_close(&st.dev, &files[0]);
    if (!closed[1])
        csf_file_close(&st.dev, &files[1]);
    st.os.unlock(&st);
    csf_fini(&st.dev);
    finish();
}

/* ---- 4 ---- */

static struct csf_wddm wd;
static u8 owners[3], ctxs[4];

static void wddm_step(u8 kind, u8 *b, usize len, u32 *fence)
{
    struct in in = { b, len };
    const void *owner = &owners[kind >> 4 & 1];
    u32 f = 0;

    switch (kind & 15) {
    case 1: {
        const struct shape *s = &csf_shapes[get8(&in) % NSHAPES];
        usize n = shape_len(&in, s), tail = s->size;
        u8 *was;

        b = malloc(n + !n);
        NEED(b);
        memset(b, 0, n);
        shape_fill(&in, b, n, 0, s, &tail, 0);
        was = shape_copy(b, n);
        (void)csf_wddm_drm(&wd, owner, s->nr, b, n);
        no_pointers(b, was, n);
        free(b);
        break;
    }
    case 0: case 2: {
        u32 nr = nrs[get8(&in) % NNR];

        /* its own memory: the call may use all of it */
        b = malloc(in.n + !in.n);
        NEED(b);
        memcpy(b, in.p, in.n);
        (void)csf_wddm_drm(&wd, owner, nr, b, in.n);
        free(b);
        break;
    }
    case 3: {
        u64 pa[16], va = get32(&in) & 1 ? get64v(&in) : 0x2000000ull + (u64)get8(&in) * 4096;
        u64 n = get8(&in) % 17, i;

        for (i = 0; i < 16; i++)
            pa[i] = 0x200000000ull + (u64)get8(&in) * 4096;
        (void)csf_wddm_map(&wd, va, pa, n, get32(&in) & 7);
        break;
    }
    case 4:
        csf_wddm_unmap(&wd, 0x2000000ull + (u64)get8(&in) * 4096);
        break;
    case 5: case 6: case 7: {
        struct csf_wddm_cmd c[CSF_WDDM_MAX_CMDS + 1];
        u32 n = get8(&in) % (CSF_WDDM_MAX_CMDS + 2), node = get8(&in) & 1, prio = get8(&in) & 1;
        const void *ctx = &ctxs[get8(&in) & 3];

        get(&in, c, sizeof(c));
        (void)csf_wddm_submit_node(&wd, ++*fence, node && wd.nodes > 1, prio, owner, ctx, n ? c : NULL, n);
        break;
    }
    case 8:
        (void)csf_wddm_poll(&wd, &f);
        break;
    case 9:
        (void)csf_wddm_recover(&wd, &f);
        break;
    case 10:
        (void)csf_wddm_reset(&wd);
        break;
    case 11:
        (void)csf_wddm_reset_engine(&wd, &f);
        break;
    case 12:
        (void)csf_wddm_preempt(&wd);
        break;
    case 13: {
        u8 what = get8(&in);
        u64 va = 0x2000000ull + (u64)get8(&in) * 4096;

        /* 0x80 and up: what process_as is told */
        switch (what >> 4) {
        case 8: case 9: case 10: (void)csf_wddm_open(&wd, owner, va); break;
        case 11: case 12: csf_wddm_close(&wd, owner, va); break;
        case 13: csf_wddm_forget(&wd, va); break;
        case 14: case 15: (void)csf_wddm_join(&wd, owner, &owners[what & 1]); break;
        default: csf_wddm_context_gone(&wd, &ctxs[what & 3]); break;
        }
        break;
    }
    case 14:
        csf_wddm_owner_gone(&wd, owner);
        break;
    default:
        hardware(0xf8 | (get8(&in) & 7), in, &wd.f);
        break;
    }
}

static void wddm(struct in in)
{
    u8 how = get8(&in), kind, *b;
    u32 fence = 0;
    usize len;

    steps = in;
    stub_init(&st, 24u << 20);
    if (csf_wddm_init(&wd, &st.dev, &st.os, NULL, 0) == 0) {
        wd.isolate = how & 1;
        wd.preempt = how >> 1 & 1;
        wd.client_max = CSF_WDDM_CLIENTS;
        if (how & 4)
            (void)csf_wddm_set_lanes(&wd, 2);
        if (how & 8)
            (void)csf_wddm_set_nodes(&wd, 2);
        if (how & 16 && csf_wddm_set_process_as(&wd) == 0) {
            u32 i;

            (void)csf_wddm_join(&wd, &owners[0], &owners[0]);
            (void)csf_wddm_join(&wd, &owners[1], &owners[how >> 5 & 1]);
            for (i = 0; i < 32; i++)
                (void)csf_wddm_open(&wd, &owners[i & 1], 0x2000000ull + i / 2 * 4096);
        }
        while ((b = step(&kind, &len, 0)) != NULL) {
            st.os.lock(&st);
            wddm_step(kind, b, len, &fence);
            st.os.unlock(&st);
            free(b);
            rules();
        }
    }
    csf_wddm_fini(&wd);
    finish();
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct in in = { data, size };

    switch (get8(&in) % 5) {
    case 0: pixels(&in); break;
    case 1: commands(&in); break;
    case 2: decoder(&in); break;
    case 3: transport(in); break;
    default: wddm(in); break;
    }
    return 0;
}
