// SPDX-License-Identifier: GPL-2.0
/*
 * malikm's requests (the Panfrost uAPI of the RK3566 and RK3576 driver,
 * drivers/malikm/uapi.c, with its BOs, page tables and queue) for the
 * fuzzer: built by shape.h, from two programs, with jobs that finish or
 * not, and with what another thread does while one waits, the last close
 * of the file among it. Time only moves when the driver looks or waits.
 *
 * Pages are never freed while the GPU's page tables or a program still have
 * them, no answer names the driver's memory, and nothing is left at the end.
 *
 * As the fuzzer's entry (jm-fuzz, jm-replay), or with JM_TEST the defects
 * found and a sweep of every request at every length (jm-test).
 */
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include "ntddk.h"
#include "../../drivers/malikm/malikm.h"
#include "shape.h"

#define NEED(c) do { if (!(c)) { fprintf(stderr, "jm: %s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

extern volatile LONG64 MkPagesLive;     /* drivers/common/memcount.h */
static DEVICE_CONTEXT dev;
static FILE_CONTEXT files[2];
static int closed[2];
static ULONG64 now;
static unsigned waits;
static int waiting, partial;
static SIZE_T left;                     /* bytes of BO memory there still are */
static int contig_left;                 /* page tables there still are */
static unsigned live;
static struct { void *p; SIZE_T n; } pool[8192];
static unsigned npool;
static PKSTART_ROUTINE worker;
static PVOID worker_ctx;

/* ---- the WDK, for one thread and a clock of its own ---- */

void *MockThreadType;

static void in_wait(void);

void KeInitializeEvent(PKEVENT e, int type, BOOLEAN state) { e->signalled = state; e->autoreset = type == SynchronizationEvent; }
LONG KeSetEvent(PKEVENT e, LONG incr, BOOLEAN wait) { (void)incr; (void)wait; e->signalled = 1; return 0; }
void KeClearEvent(PKEVENT e) { e->signalled = 0; }

NTSTATUS KeWaitForSingleObject(PVOID obj, int reason, int mode, BOOLEAN alertable, PLARGE_INTEGER timeout)
{
    (void)reason; (void)mode; (void)alertable;
    if (obj != &dev.ProgressEvent)
        return STATUS_SUCCESS;          /* the worker's own */
    NEED(timeout && timeout->QuadPart < 0);
    /* a wait that ends at once every time is a processor lost */
    waits++;
    if (dev.ProgressEvent.signalled) {
        now += 10;
    } else {
        now += (ULONG64)-timeout->QuadPart + waits * 100000ull;
    }
    in_wait();
    return dev.ProgressEvent.signalled ? STATUS_SUCCESS : STATUS_TIMEOUT;
}

ULONG64 KeQueryInterruptTime(void) { return ++now; }
BOOLEAN PsIsThreadTerminating(PETHREAD t) { (void)t; return waits > 64; }

NTSTATUS PsCreateSystemThread(HANDLE *h, ULONG access, OBJECT_ATTRIBUTES *oa, HANDLE proc, void *cid,
                              PKSTART_ROUTINE start, PVOID ctx)
{
    (void)access; (void)oa; (void)proc; (void)cid;
    worker = start;
    worker_ctx = ctx;
    *h = &worker;
    return STATUS_SUCCESS;
}
NTSTATUS PsTerminateSystemThread(NTSTATUS st) { return st; }
NTSTATUS ObReferenceObjectByHandle(HANDLE h, ULONG access, void *type, int mode, PVOID *obj, void *info)
{
    (void)access; (void)type; (void)mode; (void)info;
    *obj = h;
    return STATUS_SUCCESS;
}
void ObDereferenceObject(PVOID obj) { (void)obj; }

static void pool_add(void *p, SIZE_T n)
{
    NEED(npool < 8192);
    pool[npool].p = p;
    pool[npool++].n = n;
    live++;
}

static void pool_del(void *p)
{
    unsigned i;

    for (i = npool; i > 0 && pool[i - 1].p != p; i--)
        ;
    NEED(i > 0);
    pool[i - 1] = pool[--npool];
    live--;
}

PVOID ExAllocatePool2(ULONG flags, SIZE_T size, ULONG tag)
{
    void *p = size <= 16u << 20 ? calloc(1, size ? size : 1) : NULL;

    (void)flags; (void)tag;
    if (p)
        pool_add(p, size);
    return p;
}
void ExFreePoolWithTag(PVOID p, ULONG tag) { (void)tag; pool_del(p); free(p); }
void ExFreePool(PVOID p) { pool_del(p); free(p); }

PVOID MmAllocateContiguousMemorySpecifyCache(SIZE_T n, PHYSICAL_ADDRESS lo, PHYSICAL_ADDRESS hi,
                                             PHYSICAL_ADDRESS b, MEMORY_CACHING_TYPE c)
{
    void *p;

    (void)lo; (void)hi; (void)b; (void)c;
    if (contig_left <= 0)
        return NULL;
    contig_left--;
    p = aligned_alloc(PAGE_SIZE, ROUND_TO_PAGES(n));
    NEED(p);
    memset(p, 0xa5, n);
    live++;
    return p;
}
void MmFreeContiguousMemorySpecifyCache(PVOID p, SIZE_T n, MEMORY_CACHING_TYPE c) { (void)n; (void)c; live--; free(p); }
PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID p) { PHYSICAL_ADDRESS pa = { (int64_t)(uintptr_t)p }; return pa; }

/* The pages of an MDL, and how often a program has them mapped. */
#define MDLS 512
static struct { PMDL m; int maps; } mdls[MDLS];

PMDL MmAllocatePagesForMdlEx(PHYSICAL_ADDRESS lo, PHYSICAL_ADDRESS hi, PHYSICAL_ADDRESS skip, SIZE_T n,
                             MEMORY_CACHING_TYPE c, ULONG flags)
{
    SIZE_T pages = ROUND_TO_PAGES(n) / PAGE_SIZE, i;
    PMDL m;
    int k;

    (void)lo; (void)hi; (void)skip; (void)c; (void)flags;
    if (n > left)
        return NULL;
    for (k = 0; k < MDLS && mdls[k].m; k++)
        ;
    if (k == MDLS)
        return NULL;
    if (partial && pages > 1)
        pages--;
    m = ExAllocatePool2(0, sizeof(*m) + pages * sizeof(PFN_NUMBER), 0);
    NEED(m);
    m->Base = aligned_alloc(PAGE_SIZE, pages * PAGE_SIZE);
    NEED(m->Base);
    m->ByteCount = pages * PAGE_SIZE;
    left -= m->ByteCount;
    for (i = 0; i < pages; i++)
        m->Pfn[i] = ((uintptr_t)m->Base >> PAGE_SHIFT) + i;
    mdls[k].m = m;
    mdls[k].maps = 0;
    live++;
    return m;
}

static int mdl_of(PMDL m)
{
    int k;

    for (k = 0; k < MDLS && mdls[k].m != m; k++)
        ;
    NEED(k < MDLS);
    return k;
}

/* Is a page of m in the GPU's tables? */
static int gpu_has(PMDL m)
{
    ULONG64 lo = (ULONG64)(uintptr_t)m->Base, hi = lo + m->ByteCount;
    unsigned g, i, k;

    for (g = 0; g < 4; g++)
        for (i = 0; i < 512; i++)
            for (k = 0; dev.Gpu.T.L3[g][i] && k < 512; k++) {
                ULONG64 e = dev.Gpu.T.L3[g][i][k];

                if ((e & 3) == 1 && (e & 0xfffffffff000ull) >= lo && (e & 0xfffffffff000ull) < hi)
                    return 1;
            }
    return 0;
}

void MmFreePagesFromMdl(PMDL m)
{
    int k = mdl_of(m);

    NEED(mdls[k].maps == 0);            /* a program still has them */
    NEED(!gpu_has(m));                  /* the GPU still has them */
    mdls[k].m = NULL;
    left += m->ByteCount;
    free(m->Base);
    m->Base = NULL;
    live--;
}

PVOID MmMapLockedPagesSpecifyCache(PMDL m, int mode, MEMORY_CACHING_TYPE c, PVOID base, ULONG bug, ULONG prio)
{
    (void)mode; (void)c; (void)base; (void)bug; (void)prio;
    mdls[mdl_of(m)].maps++;
    return m->Base;
}
void MmUnmapLockedPages(PVOID va, PMDL m) { NEED(va == m->Base); mdls[mdl_of(m)].maps--; }

static ULONG other[1024];
PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS pa, SIZE_T n, ULONG prot) { (void)pa; (void)n; (void)prot; return other; }
void MmUnmapIoSpace(PVOID va, SIZE_T n) { (void)va; (void)n; }
NTSTATUS IoGetDeviceProperty(PDEVICE_OBJECT pdo, DEVICE_REGISTRY_PROPERTY p, ULONG len, PVOID buf, PULONG out)
{
    (void)pdo; (void)p; (void)len; (void)buf; (void)out;
    return STATUS_UNSUCCESSFUL;
}
ULONG READ_REGISTER_ULONG(volatile ULONG *p) { (void)p; return 0; }
void WRITE_REGISTER_ULONG(volatile ULONG *p, ULONG v) { (void)p; (void)v; }

/* First fit; the map is a million bits, mostly clear. */
void RtlInitializeBitMap(PRTL_BITMAP b, PULONG buf, ULONG n) { b->Buffer = buf; b->SizeOfBitMap = n; }
void RtlClearAllBits(PRTL_BITMAP b) { memset(b->Buffer, 0, (b->SizeOfBitMap + 31) / 32 * 4); }
static int bit(PRTL_BITMAP b, ULONG i) { return b->Buffer[i / 32] >> (i % 32) & 1; }
void RtlSetBits(PRTL_BITMAP b, ULONG s, ULONG n)
{
    NEED(s < b->SizeOfBitMap && n <= b->SizeOfBitMap - s);
    for (; n; n--, s++) {
        NEED(!bit(b, s));               /* an address given out twice */
        b->Buffer[s / 32] |= 1u << (s % 32);
    }
}
void RtlClearBits(PRTL_BITMAP b, ULONG s, ULONG n)
{
    NEED(s < b->SizeOfBitMap && n <= b->SizeOfBitMap - s);
    for (; n; n--, s++) {
        NEED(bit(b, s));
        b->Buffer[s / 32] &= ~(1u << (s % 32));
    }
}
ULONG RtlFindClearBits(PRTL_BITMAP b, ULONG n, ULONG hint)
{
    ULONG i, run;
    int pass;

    if (n == 0 || n > b->SizeOfBitMap)
        return 0xffffffff;
    for (pass = 0; pass < 2; pass++) {
        for (run = 0, i = pass ? 0 : hint; i < b->SizeOfBitMap; i++) {
            run = bit(b, i) ? 0 : run + 1;
            if (run == n)
                return i + 1 - n;
        }
    }
    return 0xffffffff;
}

/* ---- the requests ---- */

static const struct shape jm_shapes[] = {
    { MALIKM_NR_PANFROST_SUBMIT, sizeof(MK_SUBMIT), {
        SF(MK_SUBMIT, jc, SF_VA), SA(MK_SUBMIT, in_syncs, in_sync_count, &sh_handle),
        SF(MK_SUBMIT, out_sync, SF_COUNT), SA(MK_SUBMIT, bo_handles, bo_handle_count, &sh_handle),
        SF(MK_SUBMIT, requirements, SF_COUNT) } },
    { MALIKM_NR_PANFROST_WAIT_BO, sizeof(MK_WAIT_BO), {
        SF(MK_WAIT_BO, handle, SF_HANDLE), SF(MK_WAIT_BO, timeout_ns, SF_TIME) } },
    { MALIKM_NR_PANFROST_CREATE_BO, sizeof(MK_CREATE_BO), {
        SF(MK_CREATE_BO, size, SF_SIZE), SF(MK_CREATE_BO, flags, SF_COUNT) } },
    { MALIKM_NR_PANFROST_MMAP_BO, sizeof(MK_MMAP_BO), { SF(MK_MMAP_BO, handle, SF_HANDLE) } },
    { MALIKM_NR_PANFROST_GET_PARAM, sizeof(MK_GET_PARAM), { SF(MK_GET_PARAM, param, SF_ARRAY) } },
    { MALIKM_NR_PANFROST_GET_BO_OFFSET, sizeof(MK_GET_BO_OFFSET), { SF(MK_GET_BO_OFFSET, handle, SF_HANDLE) } },
    { MALIKM_NR_PANFROST_MADVISE, sizeof(MK_MADVISE), { SF(MK_MADVISE, handle, SF_HANDLE) } },
    { MALIKM_NR_GEM_CLOSE, sizeof(MK_GEM_CLOSE), { SF(MK_GEM_CLOSE, handle, SF_HANDLE) } },
    { MALIKM_NR_SYNCOBJ_CREATE, sizeof(MK_SYNCOBJ_CREATE), { SF(MK_SYNCOBJ_CREATE, flags, SF_COUNT) } },
    { MALIKM_NR_SYNCOBJ_DESTROY, sizeof(MK_SYNCOBJ_DESTROY), { SF(MK_SYNCOBJ_DESTROY, handle, SF_HANDLE) } },
    { MALIKM_NR_SYNCOBJ_WAIT, sizeof(MK_SYNCOBJ_WAIT), {
        SA(MK_SYNCOBJ_WAIT, handles, count_handles, &sh_handle), SF(MK_SYNCOBJ_WAIT, timeout_nsec, SF_TIME),
        SF(MK_SYNCOBJ_WAIT, flags, SF_COUNT) } },
    { MALIKM_NR_SYNCOBJ_RESET, sizeof(MK_SYNCOBJ_ARRAY), { SA(MK_SYNCOBJ_ARRAY, handles, count_handles, &sh_handle) } },
    { MALIKM_NR_SYNCOBJ_SIGNAL, sizeof(MK_SYNCOBJ_ARRAY), { SA(MK_SYNCOBJ_ARRAY, handles, count_handles, &sh_handle) } },
    { MALIKM_NR_SYNCOBJ_EXPORT_SEQ, sizeof(MALIKM_SYNCOBJ_SEQ), {
        SF(MALIKM_SYNCOBJ_SEQ, Handle, SF_HANDLE), SF(MALIKM_SYNCOBJ_SEQ, Seq, SF_SMALL) } },
    { MALIKM_NR_SYNCOBJ_IMPORT_SEQ, sizeof(MALIKM_SYNCOBJ_SEQ), {
        SF(MALIKM_SYNCOBJ_SEQ, Handle, SF_HANDLE), SF(MALIKM_SYNCOBJ_SEQ, Seq, SF_SMALL) } },
    { 0x77, 16, { { 0, 4, SF_ANY, NONE, NONE, NULL } } },
};
#define NSHAPES (sizeof(jm_shapes) / sizeof(jm_shapes[0]))

static NO_COVERAGE void check(const uint8_t *b, uint8_t *was, size_t len)
{
    size_t i = 0;
    uint64_t v;
    unsigned k;

    while (shape_word(b, was, len, &i, &v))
        for (k = 0; k < npool; k++)
            NEED(!(v >= (uint64_t)(uintptr_t)pool[k].p && v < (uint64_t)(uintptr_t)pool[k].p + pool[k].n));
    free(was);
}

/* As MkEvtIoInCallerContext hands a request on: exactly the bytes sent. */
static mk_s32 request(int f, ULONG nr, uint8_t *b, size_t len)
{
    uint8_t *was;
    mk_s32 r;

    if (closed[f])
        return -1;
    was = shape_copy(b, len);
    r = MkDrmIoctl(&dev, &files[f], nr, b, len);
    check(b, was, len);
    return r;
}

/* Every job queued so far is over. */
static void run_jobs(void)
{
    dev.StopWorker = TRUE;
    worker(worker_ctx);
    dev.StopWorker = FALSE;
}

static void up(void)
{
    memset(&dev, 0, sizeof(dev));
    memset(files, 0, sizeof(files));
    memset(mdls, 0, sizeof(mdls));
    closed[0] = closed[1] = 0;
    now = 1000000;
    waits = 0;
    waiting = partial = 0;
    left = 16u << 20;
    contig_left = 64;
    ExInitializeFastMutex(&dev.Lock);
    KeInitializeSpinLock(&dev.QueueLock);
    InitializeListHead(&dev.Queue);
    InitializeListHead(&dev.Zombies);
    KeInitializeEvent(&dev.QueueEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&dev.JobIrqEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&dev.ProgressEvent, NotificationEvent, FALSE);
    InitializeListHead(&files[0].Mappings);
    InitializeListHead(&files[1].Mappings);
    dev.Gpu.Regs = other;
    dev.Gpu.RegsLength = sizeof(other);
    NEED(MkMmuInit(&dev.Gpu) == STATUS_SUCCESS);
    dev.Gpu.Ready = TRUE;               /* registers answer 0: an idle GPU */
    NEED(MkWorkerStart(&dev) == STATUS_SUCCESS);
}

static void down(void)
{
    int i;

    for (i = 0; i < 2; i++)
        if (!closed[i])
            MkFileCleanup(&dev, &files[i]);
    run_jobs();
    NEED(IsListEmpty(&dev.Zombies) && IsListEmpty(&dev.Queue));
    MkWorkerStop(&dev);
    MkMmuFree(&dev.Gpu);
    NEED(MkPagesLive == 0);
    if (live) {
        fprintf(stderr, "jm: %u allocations left\n", live);
        abort();
    }
}

#ifdef JM_TEST

static void in_wait(void) { }
static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static mk_s32 call(int f, ULONG nr, void *arg, size_t len)
{
    uint8_t *b = malloc(len ? len : 1);
    mk_s32 r;

    NEED(b);
    memcpy(b, arg, len);
    waits = 0;
    r = request(f, nr, b, len);
    memcpy(arg, b, len);
    free(b);
    return r;
}

static void test_short_submit(void)
{
    struct { MK_SUBMIT s; } m;
    struct { uint8_t old[40]; mk_u32 bo[2]; } o;
    MK_CREATE_BO c = { 4096, 0, 0, 0, 0 };

    puts("== the older, 40 byte submit: nothing behind it is read");
    up();
    CHECK(call(0, MALIKM_NR_PANFROST_CREATE_BO, &c, sizeof(c)) == 0);
    memset(&m, 0, sizeof(m));
    m.s.jc = c.offset;
    CHECK(call(0, MALIKM_NR_PANFROST_SUBMIT, &m, 40) == 0);
    /* its array follows it at once: a BO, not a context handle */
    m.s.bo_handles = 40;
    m.s.bo_handle_count = 1;
    memcpy(o.old, &m, 40);
    o.bo[0] = o.bo[1] = c.handle;
    CHECK(call(0, MALIKM_NR_PANFROST_SUBMIT, &o, 44) == 0);
    CHECK(files[0].Bos[c.handle - 1]->LastSeq == 2);
    m.s.bo_handle_count = 2;            /* and as long as the newer one */
    memcpy(o.old, &m, 40);
    CHECK(call(0, MALIKM_NR_PANFROST_SUBMIT, &o, 48) == 0);
    CHECK(files[0].Bos[c.handle - 1]->LastSeq == 3);
    m.s.jm_ctx_handle = 1;
    m.s.bo_handle_count = 0;
    CHECK(call(0, MALIKM_NR_PANFROST_SUBMIT, &m, sizeof(m)) == -MK_EINVAL);
    down();
}

static void test_waits(void)
{
    struct { MK_SYNCOBJ_WAIT w; mk_u32 h; } m;
    MK_SYNCOBJ_CREATE s = { 0, 0 };
    MALIKM_SYNCOBJ_SEQ q = { 0, 0, 1000 };
    MK_WAIT_BO w = { 0, 0, 0 };
    MK_CREATE_BO c = { 4096, 0, 0, 0, 0 };
    MK_SUBMIT j = { 0 };

    puts("== waits: a time in the past, and a processor not kept busy");
    up();
    CHECK(call(0, MALIKM_NR_SYNCOBJ_CREATE, &s, sizeof(s)) == 0);
    CHECK(call(0, MALIKM_NR_PANFROST_CREATE_BO, &c, sizeof(c)) == 0);
    j.jc = c.offset;
    j.bo_handles = sizeof(j);
    CHECK(call(0, MALIKM_NR_PANFROST_SUBMIT, &j, sizeof(j)) == 0);
    run_jobs();                         /* the progress event is set from here on */
    files[0].Bos[0]->LastSeq = 5;       /* a job that is not done */
    w.handle = c.handle;
    w.timeout_ns = LLONG_MIN;
    CHECK(call(0, MALIKM_NR_PANFROST_WAIT_BO, &w, sizeof(w)) == -MK_ETIMEDOUT && waits == 0);
    memset(&m, 0, sizeof(m));
    m.w.handles = sizeof(m.w);
    m.w.count_handles = 1;
    m.w.flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT;
    m.w.timeout_nsec = LLONG_MIN;
    m.h = s.handle;
    CHECK(call(0, MALIKM_NR_SYNCOBJ_WAIT, &m, sizeof(m)) == -MK_ETIME && waits == 0);
    m.w.timeout_nsec = 100000000;       /* 100 ms: ten looks, not a hundred thousand */
    CHECK(call(0, MALIKM_NR_SYNCOBJ_WAIT, &m, sizeof(m)) == -MK_ETIME && waits <= 32);
    /* a number of a job never submitted: everything so far, as LATEST */
    q.Handle = s.handle;
    CHECK(call(0, MALIKM_NR_SYNCOBJ_IMPORT_SEQ, &q, sizeof(q)) == 0);
    CHECK(call(0, MALIKM_NR_SYNCOBJ_WAIT, &m, sizeof(m)) == 0);
    files[0].Bos[0]->LastSeq = 0;
    down();
}

/* The truth about the job-manager GPUs: one address space for everybody
 * (docs/GPU-ISOLATION.md). What a second program would have to be kept
 * from is there at the first one's address; a driver that separates them
 * must turn this around. */
static void test_shared(void)
{
    MK_CREATE_BO a = { 4096, PANFROST_BO_NOEXEC, 0, 0, 0 }, b = { 4096, PANFROST_BO_NOEXEC, 0, 0, 0 };
    ULONG64 e;

    puts("== two programs, one address space (RK3566, RK3576)");
    up();
    CHECK(call(0, MALIKM_NR_PANFROST_CREATE_BO, &a, sizeof(a)) == 0);
    CHECK(call(1, MALIKM_NR_PANFROST_CREATE_BO, &b, sizeof(b)) == 0);
    CHECK(a.offset != b.offset);        /* no address is given out twice */
    CHECK(a.handle == 1 && b.handle == 1);      /* handles are each program's own */
    CHECK(files[0].Bos[0] != files[1].Bos[0]);
    e = dev.Gpu.T.L3[(a.offset >> 30) & 3][(a.offset >> 21) & 511][(a.offset >> 12) & 511];
    CHECK((e & 0xfffffffff000ull) == files[0].Bos[0]->Mdl->Pfn[0] << PAGE_SHIFT);
    down();
}

/* Start, work, stop, again and again: the same as before each time. */
static void test_restart(void)
{
    unsigned i, k, before;

    puts("== 50 starts and stops: nothing is left");
    before = live;
    for (i = 0; i < 50; i++) {
        up();
        if (i & 1)
            contig_left = (int)(i % 7);         /* and with page tables running out */
        for (k = 0; k < 8; k++) {
            MK_CREATE_BO c = { 4096u << (k & 3), k & 1, 0, 0, 0 };
            MALIKM_MAP map = { 0, 4096, 0 };
            MK_SUBMIT s = { 0 };

            if (call((int)(k & 1), MALIKM_NR_PANFROST_CREATE_BO, &c, sizeof(c)))
                continue;
            map.Offset = MALIKM_MMAP_OFFSET(c.handle);
            CHECK(MkMap(&dev, &files[k & 1], &map) == 0);
            s.jc = c.offset;
            CHECK(call((int)(k & 1), MALIKM_NR_PANFROST_SUBMIT, &s, sizeof(s)) == 0);
        }
        down();
        CHECK(live == before);
    }
}

int main(void)
{
    unsigned i, v, n = 0;
    size_t len;

    test_short_submit();
    test_waits();
    test_shared();
    test_restart();
    puts("== every request at every length");
    for (v = 0; v < 2; v++) {
        up();
        for (i = 0; i < NSHAPES; i++)
            for (len = 0; len <= jm_shapes[i].size + 12u; len++) {
                uint8_t b[128];

                memset(b, 0, sizeof(b));
                shape_plain(b, len, &jm_shapes[i], v);
                (void)call((int)(len & 1), jm_shapes[i].nr, b, len);
                if (len % 8 == 0)
                    run_jobs();
                n++;
            }
        down();
    }
    printf("%u requests, %d checks, %d failures\n", n, checks, failures);
    return failures != 0;
}

#else

static struct in steps;

static int step(void)
{
    uint8_t kind;
    int i;

    if (!steps.n)
        return 0;
    kind = get8(&steps);
    for (i = 0; i < 2 && !waiting; i++)
        if (closed[i]) {
            memset(&files[i], 0, sizeof(files[i]));
            InitializeListHead(&files[i].Mappings);
            closed[i] = 0;
        }
    i = kind & 1;
    if (kind < 0xc0) {
        const struct shape *s = &jm_shapes[get8(&steps) % NSHAPES];
        size_t n = shape_len(&steps, s), tail = s->size;
        uint8_t *b = malloc(n + !n);

        NEED(b);
        memset(b, 0, n);
        shape_fill(&steps, b, n, 0, s, &tail, 0);
        (void)request(i, s->nr, b, n);
        free(b);
        return 1;
    }
    switch (kind >> 1 & 7) {
    case 0: {
        MALIKM_MAP m = { MALIKM_MMAP_OFFSET(get8(&steps) % 8), (mk_u64)(get8(&steps) % 40) * 512, 0 };

        if (!closed[i] && get8(&steps) == 0xff)
            m.Offset |= (mk_u64)get32(&steps) << 32;
        if (!closed[i])
            (void)MkMap(&dev, &files[i], &m);
        break;
    }
    case 1: {
        PLIST_ENTRY e = files[i].Mappings.Flink;
        PVOID at = NULL;

        if (closed[i])
            break;
        if (e != &files[i].Mappings)
            at = CONTAINING_RECORD(e, MK_MAPPING, Link)->Address;
        (void)MkUnmap(&dev, &files[i], get8(&steps) == 0xff ? (PVOID)(uintptr_t)get64v(&steps) : at);
        break;
    }
    case 2:
        run_jobs();
        break;
    case 3:
        if (!closed[i]) {
            MkFileCleanup(&dev, &files[i]);
            closed[i] = 1;
        }
        break;
    case 4:
        left = get16(&steps) * 256u;
        break;
    case 5:
        contig_left = get8(&steps) % 16;
        break;
    case 6:
        partial = get8(&steps) & 1;
        break;
    default:
        now += get32(&steps);
        break;
    }
    return 1;
}

static void in_wait(void)
{
    if (waiting)
        return;
    waiting = 1;
    (void)step();
    waiting = 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct in in = { data, size };
    int n;

    steps = in;
    up();
    for (n = 0; n < 400 && step(); n++)
        waits = 0;
    steps.n = 0;
    down();
    return 0;
}
#endif
