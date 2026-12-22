// SPDX-License-Identifier: GPL-2.0
/* See stub.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stub.h"

#define S(ctx)          ((struct stub *)(ctx))
#define SLOTS           8u
#define STREAMS         8u
#define WORDS           64u             /* of each interface block */
#define PAGE_VALID      3ull

static u64 pa_of(const void *p)
{
    return (u64)(uintptr_t)p;           /* host addresses fit PTE_ADDR_MASK */
}

/* ---- memory ---- */

static void live_add(struct stub *s, void *p)
{
    if (s->nlive == s->caplive) {
        s->caplive = s->caplive ? s->caplive * 2 : 256;
        s->live = realloc(s->live, s->caplive * sizeof(*s->live));
        if (!s->live)
            abort();
    }
    s->live[s->nlive++] = p;
}

static void live_del(struct stub *s, void *p)
{
    u32 i;

    for (i = s->nlive; i > 0; i--)
        if (s->live[i - 1] == p) {
            s->live[i - 1] = s->live[--s->nlive];
            return;
        }
    s->error = "freed twice, or never allocated";
}

void stub_drain(struct stub *s)
{
    while (s->nlive)
        free(s->live[--s->nlive]);
    free(s->live);
    free(s->shared);
    s->live = NULL;
    s->shared = NULL;
    s->caplive = 0;
}

static void *pages(struct stub *s, u64 size)
{
    void *p;

    if (!size || size > s->left)
        return NULL;
    p = aligned_alloc(4096, (usize)((size + 4095) & ~4095ull));
    if (!p)
        return NULL;
    memset(p, 0, (usize)size);
    s->left -= size;
    s->allocs++;
    live_add(s, p);
    return p;
}

static void *plat_alloc(void *ctx, usize size, u64 limit, u64 *pa)
{
    void *p = pages(S(ctx), (size + 4095) & ~(usize)4095);

    (void)limit;
    if (p)
        *pa = pa_of(p);
    return p;
}

static void plat_free(void *ctx, void *va, usize size)
{
    if (!va)
        return;
    S(ctx)->left += (size + 4095) & ~(usize)4095;
    S(ctx)->allocs--;
    live_del(S(ctx), va);
    free(va);
}

static void *zalloc(void *ctx, usize n);
static void kfree(void *ctx, void *p);

static int mem_alloc(void *ctx, u64 size, u32 flags, struct csf_mem *m)
{
    u64 i, n = size / 4096;

    memset(m, 0, sizeof(*m));
    if (size > S(ctx)->left)
        return -MK_ENOMEM;
    m->pa = zalloc(ctx, (usize)n * sizeof(u64));
    m->kva = pages(S(ctx), size);
    if (!m->pa || !m->kva) {
        if (m->kva)
            plat_free(ctx, m->kva, size);
        kfree(ctx, m->pa);
        memset(m, 0, sizeof(*m));
        return -MK_ENOMEM;
    }
    for (i = 0; i < n; i++)
        m->pa[i] = pa_of(m->kva) + i * 4096;
    m->size = size;
    m->flags = flags;
    return 0;
}

static int walk(const struct csf_ptn *n, u64 pa, u64 size, u32 depth)
{
    u32 i;

    if (!n || !n->kva || depth > 4)
        return 0;
    for (i = 0; i < 512; i++) {
        if (n->child) {
            if (walk(n->child[i], pa, size, depth + 1))
                return 1;
        } else if ((n->kva[i] & 3) == PAGE_VALID) {
            u64 at = n->kva[i] & PTE_ADDR_MASK;

            if (at >= pa && at < pa + size)
                return 1;
        }
    }
    return 0;
}

int stub_mapped(struct stub *s, u64 pa, u64 size)
{
    u32 i;

    for (i = 0; i < 8; i++)
        if (s->dev.as_owner[i] && walk(&s->dev.as_owner[i]->root, pa, size, 0))
            return 1;
    return 0;
}

static void mem_free(void *ctx, struct csf_mem *m)
{
    struct stub *s = S(ctx);

    if (m->kva) {
        if (!s->dev.gone && stub_mapped(s, pa_of(m->kva), m->size))
            s->error = "memory freed while the GPU can reach it";
        plat_free(ctx, m->kva, m->size);
    }
    kfree(ctx, m->pa);
    memset(m, 0, sizeof(*m));
}

static int map_user(void *ctx, struct csf_mem *m, u64 size, u64 *uva, void **cookie)
{
    if (size > m->size)
        S(ctx)->error = "more mapped than there is";
    *uva = pa_of(m->kva);
    *cookie = NULL;
    S(ctx)->allocs++;
    return 0;
}

static void unmap_user(void *ctx, struct csf_mem *m, void *cookie)
{
    (void)m;
    (void)cookie;
    S(ctx)->allocs--;
}

static void mem_sync(void *ctx, struct csf_mem *m, u64 off, u64 size, int invalidate)
{
    (void)invalidate;
    if (off > m->size || size > m->size - off)
        S(ctx)->error = "cache maintenance past the object";
}

static int mmio_map(void *ctx, u64 *uva, void **cookie)
{
    *uva = 4096;
    *cookie = NULL;
    S(ctx)->allocs++;
    return 0;
}

static void mmio_unmap(void *ctx, void *cookie)
{
    (void)cookie;
    S(ctx)->allocs--;
}

static void *zalloc(void *ctx, usize n)
{
    void *p = n <= (64u << 20) ? calloc(1, n ? n : 1) : NULL;

    if (p) {
        S(ctx)->allocs++;
        live_add(S(ctx), p);
    }
    return p;
}

static void kfree(void *ctx, void *p)
{
    if (p) {
        S(ctx)->allocs--;
        live_del(S(ctx), p);
    }
    free(p);
}

/* ---- the MCU ---- */

static void take(volatile u32 *in, volatile u32 *out, u32 mask)
{
    *out = (*out & ~mask) | (*in & mask);
}

static void mcu(struct stub *s)
{
    u32 i, q;

    if (s->mcu_dead || !s->shared)
        return;
    for (i = 0; i < SLOTS; i++) {
        struct csf_slot *sl = &s->dev.slots[i];
        volatile u32 *out = (volatile u32 *)sl->csg_out;

        if (!out)
            return;
        take(&sl->csg_in[CSG_IN_REQ], &out[CSG_OUT_ACK], CSG_STATE_MASK | CSG_ENDPOINT_CONFIG | CSG_STATUS_UPDATE);
        out[CSG_OUT_DOORBELL_ACK] = sl->csg_in[CSG_IN_DOORBELL_REQ];
        for (q = 0; q < STREAMS; q++)
            take(&sl->cs_in[q][CS_IN_REQ], (volatile u32 *)&sl->cs_out[q][CS_OUT_ACK], CS_STATE_MASK);
    }
    ((volatile u32 *)s->dev.g.glb_out)[GLB_OUT_ACK] = s->dev.g.glb_in[GLB_IN_REQ];
    ((volatile u32 *)s->dev.g.glb_out)[GLB_OUT_DOORBELL_ACK] = s->dev.g.glb_in[GLB_IN_DOORBELL_REQ];
}

void stub_seqno(struct csf_group *g, u32 q, u64 v, u32 status)
{
    volatile u64 *so;

    if (!g || !g->syncobjs.kva || q >= g->nqueues)
        return;
    so = (volatile u64 *)((u8 *)g->syncobjs.kva + (usize)q * 16);
    so[0] = v;
    *(volatile u32 *)(so + 1) = status;
}

void stub_oom(struct stub *s, u32 slot, u32 cs, u64 heap, u32 vt_start, u32 vt_end, u32 frag_end)
{
    struct csf_slot *sl = &s->dev.slots[slot % SLOTS];
    volatile u32 *out = (volatile u32 *)sl->cs_out[cs % STREAMS], *csg = (volatile u32 *)sl->csg_out;

    if (!out)
        return;
    out[CS_OUT_HEAP_ADDRESS] = (u32)heap;
    out[CS_OUT_HEAP_ADDRESS + 1] = (u32)(heap >> 32);
    out[CS_OUT_HEAP_VT_START] = vt_start;
    out[CS_OUT_HEAP_VT_END] = vt_end;
    out[CS_OUT_HEAP_FRAG_END] = frag_end;
    out[CS_OUT_ACK] ^= CS_TILER_OOM;
    csg[CSG_OUT_CS_IRQ_REQ] ^= 1u << (cs % STREAMS);
}

/* ---- registers and time ---- */

static u32 rd(void *ctx, u32 off)
{
    u32 as;

    S(ctx)->now += S(ctx)->step;
    for (as = 0; as < 8; as++)
        if (off == (u32)AS_BASE(as) + AS_STATUS)
            return S(ctx)->mmu_dead ? AS_STATUS_ACTIVE : 0;
    return 0;
}

static void wr(void *ctx, u32 off, u32 v)
{
    (void)off;
    (void)v;
    mcu(S(ctx));
}

static void udelay(void *ctx, u32 us)
{
    S(ctx)->now += us;
    mcu(S(ctx));
}

static void barrier(void *ctx)
{
    (void)ctx;
}

static u32 wait_job(void *ctx, u32 mask, u32 ms)
{
    (void)mask;
    S(ctx)->now += (u64)ms * 1000;
    mcu(S(ctx));
    return 0;
}

static u32 wait_gpu(void *ctx, u32 mask, u32 ms)
{
    (void)ms;
    return S(ctx)->mmu_dead || S(ctx)->flush_dead ? 0 : mask;
}

static u64 now_us(void *ctx)
{
    return S(ctx)->now += S(ctx)->step;
}

static void lock(void *ctx)
{
    if (S(ctx)->locked)
        S(ctx)->error = "locked twice";
    S(ctx)->locked = 1;
}

static void unlock(void *ctx)
{
    if (!S(ctx)->locked)
        S(ctx)->error = "unlocked twice";
    S(ctx)->locked = 0;
}

/* Every wait is longer than the last, so no timeout takes many. */
static void wait(void *ctx, u32 us)
{
    struct stub *s = S(ctx);

    s->now += us + (s->now < 1ull << 60 ? s->now : 0);
    mcu(s);
    if (s->in_wait)
        s->in_wait(s);
}

static void nolog(void *ctx, const char *name, u64 v)
{
    (void)ctx;
    if (getenv("STUB_LOG"))
        fprintf(stderr, "    %s 0x%llx\n", name, (unsigned long long)v);
}

static void nomsg(void *ctx, const char *t) { (void)ctx; (void)t; }
static void wake(void *ctx) { (void)ctx; }
static u32 no_irq(void *ctx, u32 *st, u64 *addr) { (void)ctx; *st = 0; *addr = 0; return 0; }

void stub_init(struct stub *s, u64 memory)
{
    memset(s, 0, sizeof(*s));
    s->left = memory;
    s->step = 1;
    s->now = 1000000;
    s->os.p.ctx = s;
    s->os.p.rd = rd;
    s->os.p.wr = wr;
    s->os.p.udelay = udelay;
    s->os.p.alloc = plat_alloc;
    s->os.p.free = plat_free;
    s->os.p.barrier = barrier;
    s->os.p.wait_job_irq = wait_job;
    s->os.p.wait_gpu_irq = wait_gpu;
    s->os.p.now_us = now_us;
    s->os.p.timer_hz = 24000000;
    s->os.p.log = nolog;
    s->os.p.msg = nomsg;
    s->os.mem_alloc = mem_alloc;
    s->os.mem_free = mem_free;
    s->os.mem_map_user = map_user;
    s->os.mem_unmap_user = unmap_user;
    s->os.mem_sync = mem_sync;
    s->os.mmio_map_user = mmio_map;
    s->os.mmio_unmap_user = mmio_unmap;
    s->os.zalloc = zalloc;
    s->os.kfree = kfree;
    s->os.lock = lock;
    s->os.unlock = unlock;
    s->os.wait = wait;
    s->os.wake = wake;
    s->os.take_mmu_irq = no_irq;
}

/* The Makefile renames csf_core.c's own csf_init, which boots the firmware;
 * csf_wddm.c gets this one. The numbers are the RK3588's. */
int csf_init(struct csf_dev *d, const struct csf_os *os, const u8 *fw, usize fw_size)
{
    struct stub *s = S(os->p.ctx);
    u32 *w, i, q;

    (void)fw;
    (void)fw_size;
    memset(d, 0, sizeof(*d));
    d->os = os;
    d->g.p = &os->p;
    if (g610_vm_init(&os->p, &d->g.vm, 40, 48))
        return -MK_ENOMEM;
    if (!s->shared)
        s->shared = malloc((2 + SLOTS * (2 + 2 * STREAMS)) * WORDS * sizeof(u32));
    if (!s->shared)
        abort();
    memset(s->shared, 0, (2 + SLOTS * (2 + 2 * STREAMS)) * WORDS * sizeof(u32));
    w = s->shared;
    d->g.glb_in = w;
    d->g.glb_out = w + WORDS;
    w += 2 * WORDS;
    for (i = 0; i < SLOTS; i++) {
        d->slots[i].csg_in = w;
        d->slots[i].csg_out = w + WORDS;
        w += 2 * WORDS;
        for (q = 0; q < STREAMS; q++, w += 2 * WORDS) {
            d->slots[i].cs_in[q] = w;
            d->slots[i].cs_out[q] = w + WORDS;
        }
    }
    d->g.glb.version = 0x01050000;
    d->info.gpu_id = 0xa8670005;
    d->info.mmu_features = 0x2830;
    d->info.l2_features = 0x07120206;
    d->info.shader_present = 0x50005;
    d->info.tiler_present = 1;
    d->info.l2_present = 1;
    d->info.as_present = 0xff;
    d->csg_count = SLOTS;
    d->cs_count = STREAMS;
    d->cs_regs = 96;
    d->scoreboards = 8;
    d->suspend_size = 4096;
    d->mcu_va_start = 0x04100000;
    d->mcu_va_end = 0x08000000;
    d->up = 1;
    return 0;
}

int stub_up(struct stub *s)
{
    return csf_init(&s->dev, &s->os, NULL, 0);
}
