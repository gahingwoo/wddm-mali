// SPDX-License-Identifier: GPL-2.0
/*
 * One test for each defect the 2026-12-22 review of the user-mode boundary
 * found in code that runs on the host, over stub.c. `test corpus DIR`
 * writes the fuzzer's seeds instead.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stub.h"
#include "../../drivers/maliwddm/bounds.h"

static int checks, failures;

#define CHECK(c) do { checks++; if (!(c)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void test_pixels(void)
{
    MW_CLIP c;

    puts("== a picture's size against its memory");
    CHECK(MwPixelsFit(1920, 1080, 7680, 1920 * 1080 * 4));
    CHECK(MwPixelsFit(1920, 1080, 0, 1920 * 1080 * 4));
    CHECK(!MwPixelsFit(1920, 1080, 7680, 1920 * 1080 * 4 - 1));
    CHECK(MwPixelsFit(100, 2, 512, 512 + 400));         /* no padding after the last row */
    CHECK(!MwPixelsFit(100, 2, 512, 512 + 399));
    CHECK(!MwPixelsFit(100, 2, 396, 4096));             /* rows overlap */
    CHECK(!MwPixelsFit(100, 2, 402, 4096));             /* not whole pixels */
    CHECK(!MwPixelsFit(0, 2, 512, 4096) && !MwPixelsFit(2, 0, 512, 4096));
    CHECK(!MwPixelsFit(0x40000000, 1, 0, 4096));        /* W * 4 is 0 in 32 bits */
    CHECK(!MwPixelsFit(0x40000001, 1, 4, 4096));
    CHECK(!MwPixelsFit(1, 0x80000000u, 4, 4096) && !MwPixelsFit(1, 1, 0x80000000u, 4096));

    puts("== a present's rectangle, whatever its numbers");
    CHECK(MwClipBlt(10, 10, 20, 20, 1, 0, 0, 10, 10, 100, 100, 100, 100, &c) &&
          c.Left == 10 && c.Right == 20 && c.Dx == -10 && c.Dy == -10);
    CHECK(MwClipBlt(-5, -5, 200, 200, 0, 7, 7, 1, 1, 100, 50, 0, 0, &c) &&
          c.Left == 0 && c.Top == 0 && c.Right == 100 && c.Bottom == 50 && c.Dx == 0);
    CHECK(MwClipBlt(0, 0, 100, 100, 1, 50, 60, 0, 0, 100, 100, 80, 100, &c) &&
          c.Right == 30 && c.Bottom == 40);             /* cut by the source */
    CHECK(!MwClipBlt(0, 0, 100, 100, 1, INT32_MIN, 0, INT32_MAX, 0, 100, 100, 100, 100, &c));
    CHECK(!MwClipBlt(0, 0, 100, 100, 1, INT32_MAX, 0, INT32_MIN, 0, 100, 100, 100, 100, &c));
    CHECK(!MwClipBlt(0, 0, 100, 100, 1, INT32_MIN, INT32_MIN, 0, 0, 100, 100, 100, 100, &c));
    CHECK(!MwClipBlt(50, 0, 40, 10, 0, 0, 0, 0, 0, 100, 100, 0, 0, &c));
}

static void test_commands(void)
{
    MW_CSF_COMMAND c = { MW_CMD_CSF, 0, 0x2000000, 64, 0, 0, 0 };
    MW_COMMAND j = { MW_CMD_JOB, 1, 0x2000000 };

    puts("== the commands of a render");
    CHECK(MwCsfCommandOk(&c, 0, 1));
    c.StreamAddr = ~63ull;
    c.StreamSize = 128;
    CHECK(!MwCsfCommandOk(&c, 0, 1));                   /* past the end of the address space */
    c.StreamAddr = 0x2000000;
    c.Queue = 1;
    CHECK(!MwCsfCommandOk(&c, 0, 1));
    c.Group = 5;
    CHECK(!MwCsfCommandOk(&c, 0, 1) && MwCsfCommandOk(&c, 5, 2) && !MwCsfCommandOk(&c, 5, 0));
    c.Queue = MW_CSF_QUEUE_AFTER_ALL;
    CHECK(MwCsfCommandOk(&c, 5, 2));
    c.Group = 0;
    CHECK(!MwCsfCommandOk(&c, 0, 1));
    /* The shared group's state stream may be marked; a group of its own has none. */
    c.Queue = MW_CSF_QUEUE_STATE;
    CHECK(MwCsfCommandOk(&c, 0, 1));
    c.Queue = MW_CSF_QUEUE_STATE | 1;
    CHECK(!MwCsfCommandOk(&c, 0, 1));
    c.Group = 5;
    CHECK(!MwCsfCommandOk(&c, 5, 2));
    c.Queue = MW_CSF_QUEUE_STATE;
    CHECK(!MwCsfCommandOk(&c, 5, 2));
    c.Group = 0;
    c.Queue = MW_CSF_QUEUE_STATE | 0x20000000u;
    CHECK(!MwCsfCommandOk(&c, 0, 1));
    CHECK(MwJobCommandOk(&j));
    j.Slot = 2;
    CHECK(!MwJobCommandOk(&j));
}

static void test_escapes(void)
{
    puts("== the escapes that change the machine");
    CHECK(!MwEscapeNeedsAdmin(MW_ESCAPE_GPUCLK, 0));
    CHECK(MwEscapeNeedsAdmin(MW_ESCAPE_GPUCLK, 1) && MwEscapeNeedsAdmin(MW_ESCAPE_GPUCLK, 2) &&
          MwEscapeNeedsAdmin(MW_ESCAPE_GPUCLK, 3));
    CHECK(!MwEscapeNeedsAdmin(MW_ESCAPE_SCANOUT, 3) && !MwEscapeNeedsAdmin(MW_ESCAPE_SCANOUT, 99));
    CHECK(MwEscapeNeedsAdmin(MW_ESCAPE_SCANOUT, 0) && MwEscapeNeedsAdmin(MW_ESCAPE_SCANOUT, 1) &&
          MwEscapeNeedsAdmin(MW_ESCAPE_SCANOUT, 2) && MwEscapeNeedsAdmin(MW_ESCAPE_SCANOUT, 4) &&
          MwEscapeNeedsAdmin(MW_ESCAPE_SCANOUT, 5));
    CHECK(MwEscapeNeedsAdmin(MW_ESCAPE_HITCH, MW_HITCH_OP_SET) &&
          MwEscapeNeedsAdmin(MW_ESCAPE_HITCH, MW_HITCH_OP_CLEAR) &&
          !MwEscapeNeedsAdmin(MW_ESCAPE_HITCH, MW_HITCH_OP_READ));
    /* what the UMD itself sends */
    CHECK(!MwEscapeNeedsAdmin(MW_ESCAPE_CSF, MW_CSF_OP_INFO) && !MwEscapeNeedsAdmin(MW_ESCAPE_CSF, MW_CSF_OP_DRM));
    CHECK(MwEscapeNeedsAdmin(MW_ESCAPE_CSF, MW_CSF_OP_PROBE) && MwEscapeNeedsAdmin(MW_ESCAPE_CSF, MW_CSF_OP_HANG));
    CHECK(!MwEscapeNeedsAdmin(MW_ESCAPE_ALLOC_INFO, 1) && !MwEscapeNeedsAdmin(MW_ESCAPE_STATS, 1));
}

/* ---- the CSF core ---- */

static struct stub st;
static struct csf_file f;
static struct csf_wddm w;

static s32 call(u32 nr, void *b, usize len)
{
    s32 r;

    st.os.lock(&st);
    r = csf_ioctl(&st.dev, &f, nr, b, len);
    st.os.unlock(&st);
    return r;
}

static void open_file(void)
{
    stub_init(&st, 64u << 20);
    CHECK(stub_up(&st) == 0);
    csf_file_open(&st.dev, &f);
}

static void done(void)
{
    CHECK(st.error == NULL);
    if (st.error)
        fprintf(stderr, "  %s\n", st.error);
    CHECK(st.allocs == 0);
    stub_drain(&st);
}

static void close_file(void)
{
    csf_file_close(&st.dev, &f);
    csf_fini(&st.dev);
    done();
}

static void test_query_overlap(void)
{
    struct { struct csf_syncobj_timeline_array a; u32 room[8]; } m;
    struct { struct csf_dev_query a; u32 room[4]; } q;
    struct csf_syncobj_create so = { 0, CSF_SYNCOBJ_CREATE_SIGNALED };
    u32 i;

    puts("== SYNCOBJ_QUERY whose answers lie over its handles");
    open_file();
    CHECK(call(MALIKM_NR_SYNCOBJ_CREATE, &so, sizeof(so)) == 0);
    memset(&m, 0, sizeof(m));
    m.a.handles = m.a.points = sizeof(m.a);
    m.a.count_handles = 4;
    m.room[0] = m.room[1] = m.room[2] = m.room[3] = so.handle;
    CHECK(call(MALIKM_NR_SYNCOBJ_QUERY, &m, sizeof(m)) == -MK_EINVAL);
    m.a.points += 16;
    m.a.count_handles = 2;
    m.room[0] = m.room[1] = so.handle;
    CHECK(call(MALIKM_NR_SYNCOBJ_QUERY, &m, sizeof(m)) == 0);

    puts("== ... over its own count, and DEV_QUERY's answer over its own size and place");
    memset(&m, 0, sizeof(m));
    m.a.handles = sizeof(m.a);
    m.a.points = offsetof(__typeof__(m), room) + 16;
    m.a.count_handles = 1;
    for (i = 0; i < 8; i++)
        m.room[i] = so.handle;
    m.room[4] = 4096;
    m.room[5] = 0;
    CHECK(call(MALIKM_NR_SYNCOBJ_TIMELINE_SIGNAL, &m, sizeof(m)) == 0);
    m.a.points = offsetof(struct csf_syncobj_timeline_array, count_handles);
    for (i = 0; i < 8; i++)
        m.room[i] = so.handle;
    CHECK(call(MALIKM_NR_SYNCOBJ_QUERY, &m, sizeof(m)) == 0);
    CHECK(m.a.count_handles == 4096);
    memset(&q, 0, sizeof(q));
    q.a.type = CSF_QUERY_MMU_INFO;
    q.a.size = 24;
    q.a.pointer = offsetof(struct csf_dev_query, size);
    CHECK(call(MALIKM_NR_PANTHOR_DEV_QUERY, &q, sizeof(q)) == 0);
    CHECK(q.a.size == 4096);
    close_file();
}

static void test_bind(void)
{
    struct { struct csf_vm_bind_args a; struct csf_vm_bind_op op[2]; } m;
    struct csf_vm_create_args vm = { 0, 0, 0 };
    struct csf_bo_create_args bo = { 8192, 0, 0, 0, 0 };
    u8 raw[96];
    u32 i;

    puts("== VM_BIND: the addresses come back, whatever the message overlaps");
    open_file();
    CHECK(call(MALIKM_NR_PANTHOR_VM_CREATE, &vm, sizeof(vm)) == 0);
    CHECK(call(MALIKM_NR_PANTHOR_BO_CREATE, &bo, sizeof(bo)) == 0);
    memset(&m, 0, sizeof(m));
    m.a.vm_id = vm.id;
    m.a.ops.stride = sizeof(m.op[0]);
    m.a.ops.count = 2;
    m.a.ops.array = offsetof(__typeof__(m), op);
    for (i = 0; i < 2; i++) {
        m.op[i].flags = MALIKM_PANTHOR_VM_BIND_OP_MAP_KMD_VA;
        m.op[i].bo_handle = bo.handle;
        m.op[i].size = 8192;
    }
    CHECK(call(MALIKM_NR_PANTHOR_VM_BIND, &m, sizeof(m)) == 0);
    CHECK(m.op[0].va && m.op[1].va && m.op[0].va != m.op[1].va);
    for (i = 1; i < 24; i++) {
        memset(raw, 0, sizeof(raw));
        memcpy(raw, &m.a, sizeof(m.a));
        ((struct csf_vm_bind_args *)(void *)raw)->ops.array = i;
        ((struct csf_vm_bind_args *)(void *)raw)->ops.count = 1;
        (void)call(MALIKM_NR_PANTHOR_VM_BIND, raw, sizeof(raw));
    }

    /* Hours, page by page. */
    puts("== VM_BIND: the whole range unmapped at once");
    memset(&m.op[0], 0, sizeof(m.op[0]));
    m.a.ops.count = 1;
    m.op[0].flags = CSF_BIND_TYPE_UNMAP;
    m.op[0].size = vm.user_va_range;
    CHECK(vm.user_va_range >> 32 != 0);
    CHECK(csf_vm_get(&f, vm.id)->nmaps != 0);
    CHECK(call(MALIKM_NR_PANTHOR_VM_BIND, &m, sizeof(m)) == 0);
    CHECK(csf_vm_get(&f, vm.id)->nmaps == 0);
    close_file();
}

static s32 heap(const void *owner, u32 initial, u32 max, u32 size, u32 *handle)
{
    struct csf_heap_create_args a;
    s32 r;

    memset(&a, 0, sizeof(a));
    a.initial_chunk_count = initial;
    a.max_chunks = max;
    a.chunk_size = size;
    a.target_in_flight = 65535;
    st.os.lock(&st);
    r = csf_wddm_drm(&w, owner, MALIKM_NR_PANTHOR_TILER_HEAP_CREATE, (u8 *)&a, sizeof(a));
    st.os.unlock(&st);
    if (handle)
        *handle = a.handle;
    return r;
}

static void open_wddm(u64 memory)
{
    stub_init(&st, memory);
    CHECK(csf_wddm_init(&w, &st.dev, &st.os, NULL, 0) == 0);
    w.client_max = CSF_WDDM_CLIENTS;
}

static void close_wddm(void)
{
    csf_wddm_fini(&w);
    done();
}

static void test_heaps(void)
{
    static char one, two;
    u32 h, i, n = 0;

    puts("== tiler heaps: how large, and how many of one device");
    open_wddm(512u << 20);
    CHECK(heap(&one, 129, 200, 2u << 20, NULL) == -MK_ENOMEM);  /* 258 MB at once */
    CHECK(heap(&one, 1, 0xffffffffu, 2u << 20, &h) == 0);
    CHECK(csf_wddm_vm(&w)->heaps[h & 0xffff].max_chunks == 512);
    for (i = 0; i < CSF_HEAP_MAX; i++)
        n += heap(&one, 1, 4, 128u << 10, NULL) == 0;
    CHECK(n == CSF_WDDM_OWNER_HEAPS - 1);
    CHECK(heap(&two, 5, 64, 2u << 20, NULL) == 0);              /* room for the others */
    csf_wddm_owner_gone(&w, &one);
    CHECK(heap(&one, 5, 64, 2u << 20, NULL) == 0);
    close_wddm();
}

static void test_mmu_silent(void)
{
    static char one;
    u64 pa[4] = { 0x200000000ull, 0x200001000ull, 0x200002000ull, 0x200003000ull };

    puts("== an MMU that stops answering: no page stays mapped once its memory goes");
    open_wddm(64u << 20);
    CHECK(heap(&one, 2, 4, 128u << 10, NULL) == 0);
    st.mmu_dead = 1;
    csf_wddm_owner_gone(&w, &one);              /* stub.c looks at each free */
    CHECK(st.error == NULL);
    st.mmu_dead = 0;
    close_wddm();

    open_wddm(64u << 20);
    st.flush_dead = 1;
    CHECK(csf_wddm_map(&w, 0x2000000, pa, 4, 0) != 0);
    CHECK(w.nmaps == 0);
    CHECK(!stub_mapped(&st, pa[0], sizeof(pa) / sizeof(pa[0]) * 4096));
    st.flush_dead = 0;
    CHECK(csf_wddm_map(&w, 0x2000000, pa, 4, 0) == 0);
    CHECK(stub_mapped(&st, pa[0], 4096));
    csf_wddm_unmap(&w, 0x2000000);
    CHECK(!stub_mapped(&st, pa[0], 4096));
    close_wddm();
}

static void test_seqno(void)
{
    static char one, two;
    struct csf_wddm_cmd c;
    struct csf_group *g;
    u32 fence = 0;

    puts("== a stream that writes its queue's sync object ends the group");
    open_wddm(64u << 20);
    memset(&c, 0, sizeof(c));
    c.stream_addr = 0x2000000;
    c.stream_size = 64;
    CHECK(csf_wddm_submit_owned(&w, 1, &one, &c, 1) == 0);
    g = w.f.groups[w.group - 1];
    stub_seqno(g, 0, 1, 0);
    CHECK(csf_wddm_poll(&w, &fence) == 1 && fence == 1);
    CHECK(csf_wddm_submit_owned(&w, 2, &one, &c, 1) == 0);
    stub_seqno(g, 0, ~0ull, 0);
    CHECK(csf_wddm_poll(&w, &fence) == 0);
    CHECK(w.state & CSF_WDDM_HUNG);
    CHECK(csf_wddm_recover(&w, &fence) == 1 && fence == 2);
    /* the next one is not done before it ran */
    CHECK(csf_wddm_submit_owned(&w, 3, &two, &c, 1) == 0);
    CHECK(csf_wddm_poll(&w, &fence) == 0);
    stub_seqno(w.f.groups[w.group - 1], 0, 1, 0);
    CHECK(csf_wddm_poll(&w, &fence) == 1 && fence == 3);
    close_wddm();
}

/* Start, work, stop, again and again. close_wddm() looks at what is left
 * each time; here also with the memory running out half way through. */
static void test_restart(void)
{
    struct csf_heap_create_args hc = { 0, 1, 128u << 10, 4, 65535, 0, 0, 0 };
    struct csf_wddm_cmd c;
    u64 pa[4] = { 0x200000000ull, 0x200001000ull, 0x200002000ull, 0x200003000ull };
    static int one, two;
    u32 i, fence = 0;

    puts("== 50 starts and stops of the CSF backend: nothing is left");
    for (i = 0; i < 50; i++) {
        struct csf_heap_create_args a = hc, b = hc;

        if (i & 1) {            /* a start that fails, at a new place each time */
            memset(&w, 0, sizeof(w));
            stub_init(&st, (u64)i * 16384);
            if (csf_wddm_init(&w, &st.dev, &st.os, NULL, 0)) {
                close_wddm();
                continue;
            }
        } else {
            open_wddm(32u << 20);
            CHECK(csf_wddm_map(&w, 0x2000000, pa, 4, 0) == 0);
        }
        (void)csf_wddm_drm(&w, &one, MALIKM_NR_PANTHOR_TILER_HEAP_CREATE, (u8 *)&a, sizeof(a));
        (void)csf_wddm_drm(&w, &two, MALIKM_NR_PANTHOR_TILER_HEAP_CREATE, (u8 *)&b, sizeof(b));
        memset(&c, 0, sizeof(c));
        c.stream_addr = 0x2000000;
        c.stream_size = 64;
        (void)csf_wddm_submit_owned(&w, ++fence, &one, &c, 1);  /* still running at the stop */
        if (i % 3 == 0)
            csf_wddm_owner_gone(&w, &one);
        if (i % 5 == 0)
            (void)csf_wddm_reset(&w);
        close_wddm();
    }
}

/* The truth about the CSF path in this tree (docs/GPU-ISOLATION.md): every
 * program's work runs in one VM, so an address of one resolves for the
 * other. The setting G610ProcessAs (branch gpu-process-as, with tests of its
 * own in tests/g610-host) gives each a VM; when it is here, this is the
 * test of its being off. */
static void test_shared(void)
{
    u64 pa[1] = { 0x200000000ull };
    u32 i, vms = 0;

    puts("== two programs on the CSF path: one address space");
    open_wddm(32u << 20);
    CHECK(csf_wddm_map(&w, 0x2000000, pa, 1, 0) == 0);
    for (i = 0; i < CSF_FILE_VMS; i++)
        vms += w.f.vms[i] != NULL;
    CHECK(vms == 1);
    CHECK((csf_vm_lookup(&st.dev, csf_wddm_vm(&w), 0x2000000) & PTE_ADDR_MASK) == pa[0]);
    csf_wddm_unmap(&w, 0x2000000);
    CHECK(csf_vm_lookup(&st.dev, csf_wddm_vm(&w), 0x2000000) == 0);
    close_wddm();
}

/* ---- seeds ---- */

struct seed {
    u8 b[4096];
    usize n;
};

static void add(struct seed *s, const void *p, usize n)
{
    memcpy(s->b + s->n, p, n);
    s->n += n;
}

static void add_step(struct seed *s, u8 kind, const void *p, usize n)
{
    u16 len = (u16)n;

    add(s, &kind, 1);
    add(s, &len, 2);
    add(s, p, n);
}

static void save(struct seed *s, const char *dir, const char *name)
{
    char path[512];
    FILE *o;

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    o = fopen(path, "wb");
    if (o) {
        fwrite(s->b, 1, s->n, o);
        fclose(o);
    }
    s->n = 0;
}

static int corpus(const char *dir)
{
    static struct seed s;
    u8 t;

    {
        u32 v[14] = { 64, 32, 0, 64, 32, 256, 0, 0, 40, 20, 4, 4, 0, 0 };
        u16 size[2] = { 64 * 32, 64 * 32 };

        t = 0;
        add(&s, &t, 1);
        add(&s, v, sizeof(v));
        add(&s, size, 4);
        t = 1;
        add(&s, &t, 1);
        save(&s, dir, "pixels");
    }
    {
        MW_CSF_COMMAND c = { MW_CMD_CSF, 1, 0x2000000, 64, 0, 0, 5 };
        MW_COMMAND j = { MW_CMD_JOB, 1, 0x2000000 };
        u32 group = 5;

        t = 1;
        add(&s, &t, 1);
        add(&s, &group, 4);
        t = 3;
        add(&s, &t, 1);
        add(&s, &c, sizeof(c));
        add(&s, &j, sizeof(j));
        save(&s, dir, "commands");
    }
    {
        u8 z[64] = { 2, 0, 1, 10 };

        add(&s, z, sizeof(z));
        save(&s, dir, "decoder");
    }
    {
        struct csf_vm_create_args vm = { 0, 0, 0 };
        struct csf_bo_create_args bo = { 8192, 0, 0, 0, 0 };
        struct { struct csf_vm_bind_args a; struct csf_vm_bind_op op; struct csf_sync_op s; } bind;
        struct { struct csf_group_create_args a; struct csf_queue_create q[2]; } grp;
        struct { struct csf_group_submit_args a; struct csf_queue_submit q; struct csf_sync_op s; } sub;
        struct csf_syncobj_create so = { 0, CSF_SYNCOBJ_CREATE_SIGNALED };
        struct { struct csf_syncobj_wait a; u32 h[2]; } wt;
        struct { struct csf_syncobj_timeline_array a; u64 p; u32 h[2]; } q;
        struct csf_heap_create_args hp = { 1, 1, 128u << 10, 4, 65535, 0, 0, 0 };
        u8 oom[24] = { 0, 0 }, now[2] = { 0, 0 };
        u32 one = 1;

        t = 3;
        add(&s, &t, 1);
        add_step(&s, 2, &vm, sizeof(vm));
        add_step(&s, 6, &bo, sizeof(bo));
        add_step(&s, 19, &so, sizeof(so));
        memset(&bind, 0, sizeof(bind));
        bind.a.vm_id = 1;
        bind.a.flags = CSF_VM_BIND_ASYNC;
        bind.a.ops.stride = sizeof(bind.op);
        bind.a.ops.count = 1;
        bind.a.ops.array = offsetof(__typeof__(bind), op);
        bind.op.flags = MALIKM_PANTHOR_VM_BIND_OP_MAP_KMD_VA;
        bind.op.bo_handle = 1;
        bind.op.size = 8192;
        bind.op.syncs.stride = sizeof(bind.s);
        bind.op.syncs.count = 1;
        bind.op.syncs.array = offsetof(__typeof__(bind), s);
        bind.s.handle = 1;
        add_step(&s, 4, &bind, sizeof(bind));
        memset(&grp, 0, sizeof(grp));
        grp.a.queues.stride = 8;
        grp.a.queues.count = 2;
        grp.a.queues.array = offsetof(__typeof__(grp), q);
        grp.a.max_compute_cores = grp.a.max_fragment_cores = 4;
        grp.a.max_tiler_cores = 1;
        grp.a.compute_core_mask = grp.a.fragment_core_mask = 0x50005;
        grp.a.tiler_core_mask = 1;
        grp.a.vm_id = 1;
        grp.q[0].ringbuf_size = grp.q[1].ringbuf_size = 4096;
        add_step(&s, 12, &grp, sizeof(grp));
        add_step(&s, 16, &hp, sizeof(hp));
        memset(&sub, 0, sizeof(sub));
        sub.a.group_handle = 1;
        sub.a.queue_submits.stride = sizeof(sub.q);
        sub.a.queue_submits.count = 1;
        sub.a.queue_submits.array = offsetof(__typeof__(sub), q);
        sub.q.stream_size = 64;
        sub.q.stream_addr = 0x2000000;
        sub.q.syncs.stride = sizeof(sub.s);
        sub.q.syncs.count = 1;
        sub.q.syncs.array = offsetof(__typeof__(sub), s);
        sub.s.flags = CSF_SYNC_OP_SIGNAL | CSF_SYNC_OP_TIMELINE;
        sub.s.handle = 1;
        sub.s.timeline_value = 1;
        add_step(&s, 14, &sub, sizeof(sub));
        add_step(&s, 0xf9, oom, sizeof(oom));
        memset(&q, 0, sizeof(q));
        q.a.handles = offsetof(__typeof__(q), h);
        q.a.points = offsetof(__typeof__(q), p);
        q.a.count_handles = 1;
        q.h[0] = 1;
        add_step(&s, 26, &q, sizeof(q));
        memset(&wt, 0, sizeof(wt));
        wt.a.handles = offsetof(__typeof__(wt), h);
        wt.a.count_handles = 1;
        wt.a.timeout_nsec = 1000000;
        wt.h[0] = 1;
        add_step(&s, 21, &wt, sizeof(wt));
        add_step(&s, 0xfd, now, 2);
        add_step(&s, 3, &one, 4);
        save(&s, dir, "transport");
    }
    {
        struct { u8 nr; struct csf_heap_create_args a; } __attribute__((packed)) hp =
            { 16, { 0, 1, 128u << 10, 4, 65535, 0, 0, 0 } };
        struct { u8 nr; struct csf_group_create_args a; struct csf_queue_create q[2]; } __attribute__((packed)) grp;
        struct { u8 n, node, prio, ctx; struct csf_wddm_cmd c; } __attribute__((packed)) sub;
        u8 map[32] = { 0, 0, 0, 0, 0, 4 }, seq[3] = { 5, 0, 0 };
        u32 k;

        t = 4;
        add(&s, &t, 1);
        t = 5;
        add(&s, &t, 1);
        add_step(&s, 3, map, sizeof(map));
        add_step(&s, 0, &hp, sizeof(hp));
        memset(&grp, 0, sizeof(grp));
        grp.nr = 12;
        grp.a.queues.stride = 8;
        grp.a.queues.count = 2;
        grp.a.queues.array = sizeof(grp.a);
        grp.a.max_compute_cores = 1;
        grp.a.compute_core_mask = 0x50005;
        grp.q[0].ringbuf_size = grp.q[1].ringbuf_size = 4096;
        add_step(&s, 0, &grp, sizeof(grp));
        memset(&sub, 0, sizeof(sub));
        sub.n = 1;
        sub.c.stream_addr = 0x2000000;
        sub.c.stream_size = 64;
        for (k = 0; k < 3; k++)
            add_step(&s, k == 2 ? 0x15 : 5, &sub, sizeof(sub));
        sub.c.client = 4;       /* the first client group's handle */
        add_step(&s, 5, &sub, sizeof(sub));
        add_step(&s, 15, seq, sizeof(seq));
        for (k = 8; k < 15; k++)
            add_step(&s, (u8)k, map, 1);
        add_step(&s, 4, map, 1);
        save(&s, dir, "wddm");

        /* The same two devices with an address space each. */
        {
            u8 how[2] = { 4, 1 | 4 | 16 | 32 }, own[2] = { 0x90, 0 }, shut[2] = { 0xb0, 0 }, gone[2] = { 0xe1, 0 };

            add(&s, how, 2);
            add_step(&s, 3, map, sizeof(map));
            add_step(&s, 13, own, 2);
            add_step(&s, 0, &hp, sizeof(hp));
            add_step(&s, 0x10, &grp, sizeof(grp));
            sub.c.client = 0;
            for (k = 0; k < 6; k++) {
                sub.prio = k == 3;
                add_step(&s, k & 1 ? 0x15 : 5, &sub, sizeof(sub));
            }
            sub.c.client = 4;
            add_step(&s, 0x15, &sub, sizeof(sub));
            add_step(&s, 15, seq, sizeof(seq));
            add_step(&s, 8, map, 1);
            add_step(&s, 0x1d, shut, 2);
            add_step(&s, 0x1e, map, 1);
            add_step(&s, 8, map, 1);
            add_step(&s, 0x1d, gone, 2);
            add_step(&s, 0x15, &sub, sizeof(sub));
            for (k = 9; k < 12; k++)
                add_step(&s, (u8)k, map, 1);
            save(&s, dir, "processes");
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "corpus"))
        return corpus(argv[2]);
    test_pixels();
    test_commands();
    test_escapes();
    test_query_overlap();
    test_bind();
    test_heaps();
    test_mmu_silent();
    test_seqno();
    test_restart();
    test_shared();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
