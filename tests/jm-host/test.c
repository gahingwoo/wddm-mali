/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * maliwddm's queue, page tables and allocations for the Mali-G52
 * (command.c, memory.c, cut out by the Makefile) on the simulated G52, as
 * dxgkrnl calls them: processes with devices, allocations they open and
 * share, pages that come and go, jobs that write where they may and where
 * they may not. With G52ProcessAs 0 every process reaches everything; with
 * 1 only what it has open, and a fault is the one's who made it.
 */
#include <stdio.h>
#include <stdlib.h>
#include "maliwddm.h"
#include "wddm2.h"
#include "hitch.h"
#include "../malikm-host/sim.h"

static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; if (fails < 30) { \
    printf("FAIL line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } } while (0)

/* ---- the DDI structures these functions take, as documented ---- */
typedef struct { HANDLE hDevice; struct { UINT Value; UINT SystemDevice; } Flags; } DXGKARG_CREATEDEVICE;
typedef struct { ULONG NodeOrdinal, EngineAffinity; struct { UINT Value; } Flags; HANDLE hContext;
    struct { UINT DmaBufferSize, DmaBufferSegmentSet, DmaBufferPrivateDataSize, AllocationListSize,
             PatchLocationListSize; } ContextInfo; } DXGKARG_CREATECONTEXT;
typedef struct { D3DKMT_HANDLE hAllocation; HANDLE hDeviceSpecificAllocation; } DXGK_OPENALLOCATIONINFO;
typedef struct { UINT NumAllocations; DXGK_OPENALLOCATIONINFO *pOpenAllocation; } DXGKARG_OPENALLOCATION;
typedef struct { UINT NumAllocations; HANDLE const *pOpenHandleList; } DXGKARG_CLOSEALLOCATION;
typedef struct { HANDLE hAllocation; SIZE_T Size, PitchAlignedSize; UINT Alignment; struct { UINT Value; } HintedBank;
    struct { UINT Value, SegmentId0; } PreferredSegment; UINT SupportedReadSegmentSet, SupportedWriteSegmentSet,
    EvictionSegmentSet, MaximumRenamingListLength; void *pAllocationUsageHint; UINT AllocationPriority;
    struct { UINT Value, CpuVisible, Cached; } Flags; } DXGK_ALLOCATIONINFO;
enum { DXGK_OPERATION_MAP_APERTURE_SEGMENT = 3, DXGK_OPERATION_UNMAP_APERTURE_SEGMENT = 4 };
struct DXGKARG_BUILDPAGINGBUFFER_ {
    int Operation;
    struct { HANDLE hAllocation; SIZE_T NumberOfPages, MdlOffset; PMDL pMdl; } MapApertureSegment;
    struct { HANDLE hAllocation; } UnmapApertureSegment;
};
#define D3DDDI_ALLOCATIONPRIORITY_NORMAL 0x78000000
#define STATUS_GRAPHICS_NO_VIDEO_MEMORY ((NTSTATUS)0xC01E0100)
#define STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER ((NTSTATUS)0xC01E0001)
#define MwCreateDevice HostCreateDevice
#define MwDestroyDevice HostDestroyDevice
#define MwCreateContext HostCreateContext
#define MwDestroyContext HostDestroyContext
#define MwOpenAllocation HostOpenAllocation
#define MwCloseAllocation HostCloseAllocation

/* ---- the rest of the driver ---- */
static ULONG64 now;                     /* 100 ns */
static ULONG set_as, pid;
static BOOLEAN IsDwm(void) { return FALSE; }
static ULONG setting(PCWSTR n) { return n[0] == 'G' && n[1] == '5' ? set_as : 0; }
static void ArmNothing(void) { }
static void TdrSnap(MW_ADAPTER *a) { }
static void Unpin(MW_ALLOCATION *p) { InterlockedDecrement(&p->Pins); }
static void WaitForPins(MW_ALLOCATION *p) { CHECK(p->Pins == 0, "pins %d", p->Pins); }
static void MemCreated(MW_ADAPTER *a, MW_ALLOCATION *p) { }
static void MemDestroyed(MW_ADAPTER *a, MW_ALLOCATION *p) { }
static void MemResident(MW_ADAPTER *a, MW_ALLOCATION *p, BOOLEAN r) { }
static MK_SPACE *space_of(HANDLE d) { return ((MW_DEVICE *)d)->Space; }
#define MwBc(...) ((void)0)
static void SpaceLeave(MW_DEVICE *Dev);
static BOOLEAN SpaceJoin(MW_DEVICE *Dev);
static BOOLEAN Synchronize(MW_ADAPTER *A, PKSYNCHRONIZE_ROUTINE Routine, PVOID Context);
static MW_ADAPTER *A;
#include "drv.inc"

MW2_PLAN MwPlan;
MW_HITCH *volatile MwHitchOn;
ULONG MwWddmProbe;
void MwHitchPut(MW_HITCH *H, ULONG64 t, ULONG c, ULONG p, ULONG a, ULONG64 b) { }
void MwHitchSubmitted(ULONG f, ULONG i, ULONG p, BOOLEAN d, BOOLEAN x, ULONG64 t) { }
void MwHitchDone(ULONG f) { }
void MwHitchForget(void) { }
void MwRing(ULONG c, ULONG64 a, ULONG64 b) { }
void MwLog(MW_ADAPTER *a, PCWSTR n, ULONG v) { }
ULONG MwSetting(MW_ADAPTER *a, PCWSTR n, ULONG d) { return setting(n) ? setting(n) : d; }
void MwGpuClkBetweenChains(MW_ADAPTER *a) { }
void MwArmPoll(MW_ADAPTER *a) { }
void MwGpuClkFallback(MW_ADAPTER *a) { }
void MwGpuClkResetFault(MW_ADAPTER *a) { }
BOOLEAN MwAfbcAllocOk(MW_ADAPTER *a, const MW_ALLOCATION_INFO *i) { return FALSE; }
void MwScanLeave(MW_ADAPTER *a, MW_ALLOCATION *p) { }
void MwScanUnmap(MW_ADAPTER *a, MW_ALLOCATION *p) { }
void MwScanMap(MW_ADAPTER *a, MW_ALLOCATION *p, PPFN_NUMBER f, ULONG n) { }
void MwVdecGone(MW_ADAPTER *a, MW_ALLOCATION *p, ULONG w) { }
void MwVdecKmdDeviceGone(MW_DEVICE *d) { }
void MwCopyForget(MW_ADAPTER *a, MW_ALLOCATION *p, BOOLEAN g) { }
void MwAllocKvaRelease(MW_ALLOCATION *p) { }
PUCHAR MwAllocKva(MW_ALLOCATION *p, PMDL m) { return NULL; }
void MwDcCleanInvalidate(PVOID p, SIZE_T n) { }
void MwCsfUnmap(MW_CSF *c, ULONG64 v) { }
void MwCsfForget(MW_CSF *c, ULONG64 v) { }
NTSTATUS MwCsfMap(MW_CSF *c, ULONG64 v, const PFN_NUMBER *p, ULONG n, BOOLEAN u) { return 0; }
NTSTATUS MwCsfJoin(MW_CSF *c, const void *o, ULONG p) { return 0; }
NTSTATUS MwCsfOpen(MW_CSF *c, const void *o, ULONG64 v) { return 0; }
void MwCsfClose(MW_CSF *c, const void *o, ULONG64 v) { }
void MwCsfOwnerGone(MW_CSF *c, const void *o) { }
void MwCsfContextGone(MW_CSF *c, const void *x) { }
BOOLEAN MwCsfProcessAs(const MW_CSF *c) { return FALSE; }
MW_ALLOCATION *MwAllocFromHandle(MW_ADAPTER *a, D3DKMT_HANDLE h);
BOOLEAN ExAcquireRundownProtection(EX_RUNDOWN_REF *r) { return TRUE; }
void ExReleaseRundownProtection(EX_RUNDOWN_REF *r) { }

void MkLock(int *h) { CHECK(!*h, "a lock taken twice"); *h = 1; }
void MkUnlock(int *h) { CHECK(*h, "a lock not held"); *h = 0; }
LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER hz)
{ LARGE_INTEGER t; if (hz) hz->QuadPart = 10000000; t.QuadPart = (LONGLONG)now; return t; }
HANDLE PsGetCurrentProcessId(void) { return (HANDLE)(ULONG_PTR)pid; }
static ULONG delays;
extern ULONG64 mock_later;
static void (*on_delay)(void);
NTSTATUS KeDelayExecutionThread(int m, BOOLEAN a, PLARGE_INTEGER t)
{ now += (ULONG64)-t->QuadPart; mock_later += (ULONG64)-t->QuadPart; delays++; if (on_delay) on_delay(); return 0; }

/* ---- the pretend dxgkrnl ---- */
static ULONG done, completions, dpcs;
static NTSTATUS cb_sync(HANDLE h, PKSYNCHRONIZE_ROUTINE f, PVOID c, ULONG m, BOOLEAN *r) { *r = f(c); return 0; }
static BOOLEAN cb_dpc(HANDLE h) { dpcs++; return TRUE; }
static void cb_notify(HANDLE h, DXGKARGCB_NOTIFY_INTERRUPT_DATA *n)
{
    if (n->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED) {
        CHECK(n->DmaCompleted.SubmissionFenceId == done + 1, "fence %u after %u", n->DmaCompleted.SubmissionFenceId, done);
        done = n->DmaCompleted.SubmissionFenceId;
        completions++;
    }
}

#define ALLOCS 64
static MW_ALLOCATION *allocs[ALLOCS];
static void *mem[ALLOCS];
MW_ALLOCATION *MwAllocFromHandle(MW_ADAPTER *a, D3DKMT_HANDLE h) { return h < ALLOCS ? allocs[h] : NULL; }

typedef struct { ULONG pid; HANDLE dev, ctx; ULONG cmd; ULONG64 jc; } prog;

static void start(ULONG as)
{
    A = calloc(1, sizeof(*A));
    set_as = as;
    done = completions = 0;
    ExInitializeFastMutex(&A->MmuLock);
    InitializeListHead(&A->LiveAllocs);
    A->PerfHz = 10000000;
    A->Dxgk.DxgkCbSynchronizeExecution = cb_sync;
    A->Dxgk.DxgkCbQueueDpc = cb_dpc;
    A->Dxgk.DxgkCbNotifyInterrupt = cb_notify;
    sim_reset_soc(MK_SOC_RK3576);
    sim_spaces = (int)as;
    A->Gpu.Soc = MkSocById(MK_SOC_RK3576);
    A->Gpu.Regs = sim_regs;
    A->Gpu.RegsLength = sizeof(sim_regs);
    CHECK(MkMmuInit(&A->Gpu) == 0 && MkGpuInit(&A->Gpu) == 0, "the GPU");
    A->GpuUp = TRUE;
    MwSpacesStart(A);
    CHECK(A->Spaces.On == (as == 1), "on %d", A->Spaces.On);
}

static void stop(void)
{
    MkGpuStop(&A->Gpu);         /* adapter.c StopGpu's order */
    MwSpacesStop(A);
    MkMmuFree(&A->Gpu);
    A->GpuUp = FALSE;
}

static D3DKMT_HANDLE create(void)
{
    MW_ALLOCATION_INFO in = {.Size = 8192};
    DXGK_ALLOCATIONINFO out = {0};
    D3DKMT_HANDLE h = 1;

    while (allocs[h])
        h++;
    CHECK(NewAllocation(A, &in, &out) == 0, "create");
    allocs[h] = out.hAllocation;
    mem[h] = aligned_alloc(4096, 8192);
    memset(mem[h], 0, 8192);
    return h;
}

static void destroy(D3DKMT_HANDLE h)
{
    FreeAllocation(A, allocs[h]);
    free(mem[h]);
    allocs[h] = NULL;
    mem[h] = NULL;
}

static NTSTATUS page_in(D3DKMT_HANDLE h)
{
    static MDL m;                       /* VidMm's: not there to be read later */
    DXGKARG_BUILDPAGINGBUFFER p = {.Operation = DXGK_OPERATION_MAP_APERTURE_SEGMENT};
    NTSTATUS st;

    m.Pfn[5] = (uintptr_t)mem[h] >> 12;
    m.Pfn[6] = m.Pfn[5] + 1;
    p.MapApertureSegment.hAllocation = allocs[h];
    p.MapApertureSegment.NumberOfPages = 2;
    p.MapApertureSegment.MdlOffset = 5;
    p.MapApertureSegment.pMdl = &m;
    st = BuildPaging1x(A, &p);
    memset(&m, 0xEE, sizeof(m));
    return st;
}

static void page_out(D3DKMT_HANDLE h)
{
    DXGKARG_BUILDPAGINGBUFFER p = {.Operation = DXGK_OPERATION_UNMAP_APERTURE_SEGMENT};
    p.UnmapApertureSegment.hAllocation = allocs[h];
    CHECK(BuildPaging1x(A, &p) == 0, "page out");
}

static NTSTATUS open_in(HANDLE dev, D3DKMT_HANDLE h)
{
    DXGK_OPENALLOCATIONINFO i = {.hAllocation = h};
    DXGKARG_OPENALLOCATION o = {1, &i};
    NTSTATUS st = MwOpenAllocation(dev, &o);
    CHECK(i.hDeviceSpecificAllocation == allocs[h], "the handle");
    return st;
}

static void close_in(HANDLE dev, D3DKMT_HANDLE h)
{
    HANDLE l[1] = {allocs[h]};
    DXGKARG_CLOSEALLOCATION c = {1, l};
    CHECK(MwCloseAllocation(dev, &c) == 0, "close");
}

static HANDLE device(ULONG p)
{
    DXGKARG_CREATEDEVICE d = {0};
    pid = p;
    CHECK(MwCreateDevice(A, &d) == 0, "device");
    return d.hDevice;
}

static prog begin(ULONG p)
{
    DXGKARG_CREATECONTEXT c = {0};
    prog g = {p};

    g.dev = device(p);
    CHECK(MwCreateContext(g.dev, &c) == 0, "context");
    g.ctx = c.hContext;
    g.cmd = create();
    CHECK(open_in(g.dev, g.cmd) == 0 && page_in(g.cmd) == 0, "its job buffer");
    return g;
}

static void end(prog *g)
{
    close_in(g->dev, g->cmd);
    destroy(g->cmd);
    MwDestroyContext(g->ctx);
    MwDestroyDevice(g->dev);
    memset(g, 0, sizeof(*g));
}

/* DxgkDdiSubmitCommand's part for a job: WRITE_VALUE of v at va, tiles != 0
 * a fragment job that long instead. */
static void submit(prog *g, ULONG64 va, ULONG v, ULONG tiles)
{
    MW_SUBMISSION s = {0};
    MW_SYNC sync = {A, &s, STATUS_UNSUCCESSFUL};
    const ULONG at = (A->Submissions & 15) * 128;       /* one that waits is left alone */
    ULONG *j = (ULONG *)((char *)mem[g->cmd] + at);

    memset(j, 0, 64);
    j[4] = (tiles ? 9 : 2) << 1;
    j[8] = (ULONG)va;
    j[9] = (ULONG)(va >> 32);
    j[10] = tiles ? tiles : 6;
    j[12] = v;
    now += 10000;
    s.FenceId = A->LastSubmittedFence + 1;
    s.SubmitTick = now;
    s.Ctx = g->ctx;
    s.Count = 1;
    s.Commands[0].Type = MW_CMD_JOB;
    s.Commands[0].Slot = tiles ? 0 : 1;
    s.Commands[0].Jc = g->jc = allocs[g->cmd]->GpuVa + at;
    CHECK(Synchronize(A, SyncSubmit, &sync) && sync.Status == 0, "submit");
}

static void irq(void) { if (MkIsr(&A->Gpu)) MwJobInterrupt(A); }

/* TRUE: it wrote. Its fence completes either way. */
static int writes(prog *g, D3DKMT_HANDLE h, ULONG at, ULONG v)
{
    ULONG *p = (ULONG *)((char *)mem[h] + at), was = *p;

    submit(g, allocs[h]->GpuVa + at, v, 0);
    irq();
    CHECK(done == A->LastSubmittedFence && !A->Running && A->QCount == 0 && A->GpuUp, "fence %u of %u", done,
          A->LastSubmittedFence);
    CHECK(*p == v || *p == was, "0x%x", *p);
    return *p == v;
}

static void isolation(ULONG as)
{
    prog a, b, c;
    D3DKMT_HANDLE secret, both;
    ULONG failed;

    printf("== G52ProcessAs %u\n", as);
    start(as);
    a = begin(100);
    b = begin(200);
    secret = create();
    both = create();
    CHECK(open_in(b.dev, secret) == 0 && page_in(secret) == 0, "secret");
    CHECK(open_in(a.dev, both) == 0 && page_in(both) == 0 && open_in(b.dev, both) == 0, "both");
    CHECK(writes(&b, secret, 0, 1), "its own");
    failed = A->JobsFailed;
    CHECK(writes(&a, secret, 0, 2) == !as, "another's");
    CHECK(A->JobsFailed == failed + as && A->SpaceFaults == as && A->SpaceFaultPid == (as ? 100 : 0), "failed %u, pid %u",
          A->JobsFailed, A->SpaceFaultPid);
    CHECK(writes(&b, secret, 4096, 3) && writes(&a, both, 0, 4) && writes(&b, both, 4, 5), "both go on");

    /* A second device of the process sees the first one's. */
    c = begin(200);
    CHECK(writes(&c, secret, 0, 6), "the same process");
    CHECK(open_in(c.dev, both) == 0, "open again");
    close_in(b.dev, both);
    CHECK(writes(&b, both, 0, 7), "still open in the process");
    close_in(c.dev, both);
    CHECK(writes(&b, both, 0, 8) == !as, "closed");

    /* Evicted and back, at other pages. */
    page_out(both);
    CHECK(!writes(&a, both, 0, 9), "not resident");
    {
        void *was = mem[both];
        mem[both] = aligned_alloc(4096, 8192);
        memset(mem[both], 0, 8192);
        CHECK(page_in(both) == 0 && writes(&a, both, 0, 10), "elsewhere");
        CHECK(*(ULONG *)was != 10, "the old page");
        free(was);
    }

    /* A TDR: nobody has an AS after it, and everybody gets one again. */
    CHECK(Synchronize(A, SyncReset, A) && A->GpuUp, "TDR");
    CHECK(writes(&a, both, 0, 11) && writes(&b, secret, 0, 12) && writes(&c, secret, 0, 13), "after a TDR");

    /* Destroyed while open: no view of it is left, and the next allocation
     * at that address is nobody's but its owner's. */
    {
        ULONG64 va = allocs[both]->GpuVa;
        destroy(both);
        both = create();
        CHECK(allocs[both]->GpuVa == va, "the address again");
        CHECK(open_in(b.dev, both) == 0 && page_in(both) == 0, "b's now");
        CHECK(writes(&b, both, 0, 14) && writes(&a, both, 0, 15) == !as, "not a's");
    }
    destroy(both);
    destroy(secret);
    end(&a); end(&b); end(&c);
    CHECK(A->Spaces.Count == 0 && A->SpaceLeaks == 0 && A->SpaceNoOwner == 0, "spaces %u, leaks %u, no owner %u",
          A->Spaces.Count, A->SpaceLeaks, A->SpaceNoOwner);
    stop();
    free(A);
}

/* A device goes while its chain is on the GPU: its tables wait for it. */
static void run_more(void) { if (delays == 3) sim_run(0, 0); irq(); }
static void poll(void) { (void)Synchronize(A, SyncPoll, A); }

static void leaving(void)
{
    prog a, b;
    D3DKMT_HANDLE t;
    HANDLE late;

    printf("== a process ends with work on the GPU\n");
    start(1);
    b = begin(2);
    a = begin(1);
    t = create();
    CHECK(open_in(a.dev, t) == 0 && page_in(t) == 0, "target");
    sim_tile_budget = 10;
    submit(&a, allocs[t]->GpuVa, 0, 50);
    CHECK(A->Running, "running");
    submit(&a, allocs[t]->GpuVa, 77, 0);        /* and one that waits */
    delays = 0;
    on_delay = run_more;
    MwDestroyDevice(a.dev);
    on_delay = NULL;
    CHECK(delays >= 3 && done == A->LastSubmittedFence && A->SpaceNoOwner == 1, "delays %u, done %u", delays, done);
    CHECK(((ULONG *)mem[t])[49] == 1 && ((ULONG *)mem[t])[0] == 1, "the chain ran to its end, the next did not");
    CHECK(A->Spaces.Count == 1, "its space is gone");
    destroy(a.cmd);
    free(a.ctx);

    /* One that never ends: the timeout ends it, and the reset. */
    a = begin(3);
    CHECK(open_in(a.dev, t) == 0, "target");
    sim_tile_budget = 1;
    submit(&a, allocs[t]->GpuVa, 0, 50);
    delays = 0;
    on_delay = poll;
    MwDestroyDevice(a.dev);
    on_delay = NULL;
    sim_tile_budget = 0;
    CHECK(delays > 1000 && A->JobsTimedOut == 1 && A->SpaceLeaks == 0 && A->Spaces.Count == 1, "delays %u", delays);
    destroy(a.cmd);
    free(a.ctx);
    CHECK(open_in(b.dev, t) == 0 && writes(&b, t, 0, 5), "the other goes on");

    /* The adapter stops under a device, and starts again. */
    late = device(9);
    stop();
    A->GpuUp = TRUE;
    CHECK(MkMmuInit(&A->Gpu) == 0 && MkGpuInit(&A->Gpu) == 0, "again");
    MwSpacesStart(A);
    CHECK(MwDeviceSpace(late) == NULL && open_in(late, t) == 0, "a device from before has no space");
    MwDestroyDevice(late);
    CHECK(A->Spaces.Count == 0, "%u", A->Spaces.Count);
    submit(&b, allocs[t]->GpuVa, 6, 0);
    CHECK(done == A->LastSubmittedFence && *(ULONG *)mem[t] == 5, "and runs nothing");
    destroy(t);
    end(&b);
    stop();
    free(A);
}

/* TimeSlice: stopped part way, another process's work, then the rest. */
static void sliced(void)
{
    prog a, b;
    D3DKMT_HANDLE ta, tb;

    printf("== a chain stopped part way\n");
    start(1);
    A->Slice = 5;
    a = begin(1);
    b = begin(2);
    ta = create();
    tb = create();
    CHECK(open_in(a.dev, ta) == 0 && page_in(ta) == 0 && open_in(b.dev, tb) == 0 && page_in(tb) == 0, "targets");
    sim_tile_budget = 20;
    submit(&a, allocs[ta]->GpuVa, 0, 50);
    CHECK(A->Running && !A->StopAsked, "running");
    A->PreemptPending = TRUE;
    A->PreemptFence = A->LastSubmittedFence + 1;
    mock_later += 100000;                       /* longer than the slice */
    poll();
    irq();
    CHECK(!A->Running && A->QCount == 0 && A->PreemptAnswered == 1 && A->StopsTaken == 1, "stopped");
    A->LastSubmittedFence--;                    /* it comes back with the next number */
    sim_tile_budget = 0;
    {
        ULONG n = A->LastSubmittedFence;
        MW_SUBMISSION s = {0};
        MW_SYNC sync = {A, &s, STATUS_UNSUCCESSFUL};
        done = n + 1;
        s.FenceId = n + 2;                      /* b's */
        A->LastSubmittedFence = n + 1;
        CHECK(writes(&b, tb, 0, 3), "another's meanwhile");
        s.FenceId = A->LastSubmittedFence + 1;
        s.Ctx = a.ctx;
        s.Count = 1;
        s.Commands[0].Slot = 0;
        s.Commands[0].Jc = a.jc;
        CHECK(Synchronize(A, SyncSubmit, &sync), "again");
        irq();
    }
    CHECK(A->Resumes == 1 && !A->Running, "resumed");
    for (int i = 0; i < 50; i++)
        CHECK(((ULONG *)mem[ta])[i] == 1, "tile %d drawn %u times", i, ((ULONG *)mem[ta])[i]);
    destroy(ta);
    destroy(tb);
    end(&a); end(&b);
    stop();
    free(A);
}

/* PowerResume (command.c, docs/dev/POWER.md): the adapter's D3 and D0 on
 * the job manager, with a hibernation between them: the GPU's registers are
 * all gone, the page tables and the queue are memory and are there. */
static void hibernate(BOOLEAN powered, BOOLEAN expect)
{
    MwJmPowerDown(A);
    CHECK(A->PwDown && !A->Gpu.Ready && !A->Running, "down");
    sim_power_cycle();
    CHECK(MwJmPowerUp(A, powered) == expect && !A->PwDown, "up");
    irq();
}

static void power(ULONG as, ULONG soc)
{
    prog a, b;
    D3DKMT_HANDLE ta, tb;
    ULONG *pa, *pb, downs;
    LONG64 pages;
    static ULONG regs[sizeof(sim_regs) / sizeof(sim_regs[0])];

    printf("== D3, a hibernation and D0: G52ProcessAs %u, SoC %u\n", as, soc);
    start(as);
    if (soc != MK_SOC_RK3576) {
        /* the other G52 (RK3566): one shader core */
        stop();
        sim_reset_soc(soc);
        sim_spaces = (int)as;
        A->Gpu.Soc = MkSocById(soc);
        CHECK(MkMmuInit(&A->Gpu) == 0 && MkGpuInit(&A->Gpu) == 0, "the GPU");
        A->GpuUp = TRUE;
        MwSpacesStart(A);
    }
    a = begin(1);
    b = begin(2);
    ta = create();
    tb = create();
    CHECK(open_in(a.dev, ta) == 0 && page_in(ta) == 0 && open_in(b.dev, tb) == 0 && page_in(tb) == 0, "targets");
    pa = mem[ta]; pb = mem[tb];
    CHECK(writes(&a, ta, 0, 1) && writes(&b, tb, 0, 2), "before");

    /* Idle, as dxgkrnl calls it. A submission that comes while the adapter
     * is down waits, and no register is touched for it. */
    MwJmPowerDown(A);
    CHECK(A->PwDown && A->PwDowns == 1 && A->PwCut == 0 && !A->Gpu.Ready && sim_regs[JOB_INT_MASK / 4] == 0, "down");
    memcpy(regs, sim_regs, sizeof(regs));
    submit(&a, allocs[ta]->GpuVa + 4, 3, 0);
    irq();
    poll();
    CHECK(done + 1 == A->LastSubmittedFence && A->QCount == 1 && !A->Running && pa[1] == 0, "it waits");
    CHECK(memcmp(regs, sim_regs, sizeof(regs)) == 0, "a register written out of D0");
    sim_power_cycle();
    CHECK(MwJmPowerUp(A, TRUE) && A->PwUps == 1 && A->Gpu.Ready && !A->GpuLost, "up");
    irq();
    CHECK(done == A->LastSubmittedFence && A->QCount == 0 && pa[1] == 3, "what waited ran: fence %u of %u", done,
          A->LastSubmittedFence);
    CHECK(sim_regs[JOB_INT_MASK / 4] == 0x00070007 && sim_regs[MMU_INT_MASK / 4] == 0xffffffff, "interrupts");
    CHECK(writes(&a, ta, 0, 4) && writes(&b, tb, 0, 5), "both processes, in their address spaces again");
    CHECK(writes(&a, tb, 8, 9) == !as, "and only in their own");

    /* What Windows evicted for the hibernation comes back at other pages. */
    page_out(ta);
    hibernate(TRUE, TRUE);
    {
        void *was = mem[ta];
        mem[ta] = aligned_alloc(4096, 8192);
        memset(mem[ta], 0, 8192);
        CHECK(page_in(ta) == 0 && writes(&a, ta, 0, 6), "paged in again");
        CHECK(*(ULONG *)was != 6, "the old page");
        free(was);
    }

    /* Not idle after all: the chain that runs is ended, its fence and the
     * next one's are not lost, and the next one runs. */
    sim_tile_budget = 10;
    submit(&a, allocs[ta]->GpuVa, 0, 50);
    CHECK(A->Running, "running");
    submit(&b, allocs[tb]->GpuVa + 12, 7, 0);
    MwJmPowerDown(A);
    CHECK(A->PwCut == 1 && !A->Running && A->PwDown && A->QCount == 2, "cut");
    sim_tile_budget = 0;
    sim_power_cycle();
    CHECK(MwJmPowerUp(A, TRUE), "up");
    irq();
    CHECK(done == A->LastSubmittedFence && A->QCount == 0 && !A->Running && ((ULONG *)mem[tb])[3] == 7, "fence %u of %u", done,
          A->LastSubmittedFence);
    CHECK(writes(&a, ta, 0, 8) && writes(&b, tb, 0, 9), "after it");

    /* 50 hibernations: nothing left behind, everything still runs. */
    pages = MkPagesLive;
    downs = A->PwDowns;
    for (ULONG i = 0; i < 50; i++) {
        hibernate(TRUE, TRUE);
        CHECK(writes(&a, ta, 0, 100 + i) && writes(&b, tb, 0, 200 + i), "round %u", i);
    }
    CHECK(MkPagesLive == pages && A->PwDowns == downs + 50 && A->PwUps == A->PwDowns && A->PwGpuFails == 0,
          "pages %lld, were %lld; downs %u ups %u", (long long)MkPagesLive, (long long)pages, A->PwDowns, A->PwUps);
    CHECK(A->Spaces.Count == (as ? 2u : 0u) && A->SpaceLeaks == 0, "spaces %u", A->Spaces.Count);
    CHECK(A->GpuLosses == 0 && A->JobsTimedOut == 0, "losses %u", A->GpuLosses);

    /* The GPU does not answer after one (its reset never completes): tried
     * again as after a reset that failed, nothing waits for it for good. */
    MwJmPowerDown(A);
    sim_power_cycle();
    {
        ULONG lost = A->GpuLosses;
        sim_reset_fails = 1;
        CHECK(!MwJmPowerUp(A, TRUE) && A->GpuLost && A->GpuLosses == lost + 1 && A->PwGpuFails == 1, "a reset that fails");
        sim_reset_fails = 0;
        mock_later += 30000000;
        poll();
        submit(&a, allocs[ta]->GpuVa, 31, 0);
        mock_later += 30000000;
        poll();
        irq();
        CHECK(!A->GpuLost && done == A->LastSubmittedFence, "it came back at a later try");
        CHECK(writes(&a, ta, 0, 32), "and runs");
    }

    /* PD_GPU is off after one: no register is touched again, submissions
     * complete without running, the adapter stops as always. */
    MwJmPowerDown(A);
    sim_power_cycle();
    memcpy(regs, sim_regs, sizeof(regs));
    CHECK(!MwJmPowerUp(A, FALSE) && A->PwDead && A->GpuUp && !A->Gpu.Ready, "no power");
    pb[0] = 0;
    submit(&b, allocs[tb]->GpuVa, 41, 0);
    irq();
    for (int i = 0; i < 50; i++) {
        mock_later += 20000000;
        poll();
    }
    CHECK(done == A->LastSubmittedFence && A->QCount == 0 && pb[0] == 0, "completed, not run");
    page_out(tb);
    CHECK(page_in(tb) == 0, "paging goes on");
    /* A TDR all the same (Windows can be made to): nothing is reset. */
    CHECK(Synchronize(A, SyncReset, A) && A->PwDead && !A->Gpu.Ready, "a TDR without power");
    CHECK(memcmp(regs, sim_regs, sizeof(regs)) == 0, "a register written without power");
    MwJmPowerDown(A);
    CHECK(!A->PwDown, "a dead GPU is not taken down again");

    destroy(ta);
    destroy(tb);
    end(&a); end(&b);
    CHECK(A->Spaces.Count == 0 && A->SpaceLeaks == 0, "spaces %u, leaks %u", A->Spaces.Count, A->SpaceLeaks);
    stop();
    free(A);
}

int main(void)
{
    isolation(0);
    isolation(1);
    power(0, MK_SOC_RK3576);
    power(1, MK_SOC_RK3576);
    power(0, MK_SOC_RK3566);
    leaving();
    sliced();
    CHECK(sim.bad_config == 0 && sim.flush_without_lock == 0 && sim.started_while_locked == 0 &&
          sim.started_unpowered == 0 && sim.started_while_active == 0, "the simulator");
    printf("%d checks, %d failed -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails != 0;
}
