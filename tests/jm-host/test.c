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

/* G52Isolate: DxgkDdiResetEngine's part for the job manager (SyncReset,
 * then JmAborted). The chain on the GPU is the aborted fence and becomes
 * the last completed one; the other program's work runs after the reset.
 * Off, or with nothing on the GPU, nothing is named. */
static void hung(ULONG on)
{
    prog a, b;
    D3DKMT_HANDLE t;
    ULONG f = 0, was;

    printf("== a chain that never ends, G52Isolate %u\n", on);
    start(0);
    A->JmIsolate = (BOOLEAN)on;
    a = begin(1);
    b = begin(2);
    t = create();
    CHECK(open_in(a.dev, t) == 0 && page_in(t) == 0 && open_in(b.dev, t) == 0, "target");
    CHECK(writes(&b, t, 0, 1), "before");
    was = A->LastCompletedFence;
    sim_tile_budget = 1;
    submit(&a, allocs[t]->GpuVa, 0, 50);
    CHECK(A->Running && A->QCount == 1, "running");
    CHECK(Synchronize(A, SyncReset, A), "reset");
    sim_tile_budget = 0;
    CHECK(!A->Running && A->QCount == 0 && A->ResetHadJob && A->ResetFence == A->LastSubmittedFence, "found");
    if (on) {
        CHECK(JmAborted(A, &f) && f == A->LastSubmittedFence && A->LastCompletedFence == f && A->JmIsolated == 1,
              "aborted %u of %u", f, A->LastSubmittedFence);
    } else {
        CHECK(!JmAborted(A, &f) && A->LastCompletedFence == was && A->JmIsolated == 0, "as before");
    }
    /* dxgkrnl's view from here: a's fence is over (aborted), or it resets
     * the adapter; either way the queue takes the next number. */
    A->LastCompletedFence = A->LastSubmittedFence;
    done = A->LastSubmittedFence;
    CHECK(writes(&b, t, 0, 2), "the other goes on");
    /* A second reset with nothing on the GPU names nothing. */
    CHECK(Synchronize(A, SyncReset, A) && !A->ResetHadJob && !JmAborted(A, &f), "idle");
    /* A fence outside (completed, submitted] is not reported. */
    A->ResetHadJob = TRUE;
    A->ResetFence = A->LastSubmittedFence + 1;
    CHECK(!JmAborted(A, &f), "after the last submitted");
    A->ResetFence = A->LastCompletedFence;
    CHECK(!JmAborted(A, &f), "not after the last completed");
    /* A GPU that did not come back is the adapter's. */
    A->ResetFence = A->LastSubmittedFence;
    A->LastCompletedFence = A->LastSubmittedFence - 1;
    A->GpuLost = TRUE;
    CHECK(!JmAborted(A, &f), "lost");
    A->GpuLost = FALSE;
    A->LastCompletedFence = A->LastSubmittedFence;
    A->ResetHadJob = FALSE;
    close_in(a.dev, t);
    close_in(b.dev, t);
    destroy(t);
    end(&a); end(&b);
    stop();
    free(A);
}

/* G52HangTest: with the driver's own timeout at 10 s a chain that never
 * ends is still on the GPU after 3 s (Windows' TDR comes first) and is
 * stopped after 11 s. */
static void slow_timeout(void)
{
    prog a;
    D3DKMT_HANDLE t;
    ULONG was;

    printf("== a chain that never ends, G52HangTest\n");
    start(0);
    A->JobTimeoutMs = 10000;
    a = begin(1);
    t = create();
    CHECK(open_in(a.dev, t) == 0 && page_in(t) == 0, "target");
    was = A->JobsTimedOut;
    sim_tile_budget = 1;
    submit(&a, allocs[t]->GpuVa, 0, 50);
    CHECK(A->Running, "running");
    mock_later += 3000 * 10000ull;
    poll();
    CHECK(A->Running && A->JobsTimedOut == was, "not after 3 s");
    mock_later += 8000 * 10000ull;
    poll();
    CHECK(A->JobsTimedOut == was + 1, "after 11 s");
    CHECK(Synchronize(A, SyncReset, A), "reset");
    sim_tile_budget = 0;
    A->ResetHadJob = FALSE;
    A->LastCompletedFence = A->LastSubmittedFence;
    done = A->LastSubmittedFence;
    close_in(a.dev, t);
    destroy(t);
    end(&a);
    stop();
    free(A);
}

int main(void)
{
    hung(0);
    hung(1);
    slow_timeout();
    isolation(0);
    isolation(1);
    leaving();
    sliced();
    CHECK(sim.bad_config == 0 && sim.flush_without_lock == 0 && sim.started_while_locked == 0 &&
          sim.started_unpowered == 0 && sim.started_while_active == 0, "the simulator");
    printf("%d checks, %d failed -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails != 0;
}
