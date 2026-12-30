// SPDX-License-Identifier: GPL-2.0
/*
 * maliwddm on the Mali-G610 (M4, docs/G610-M4.md): the malicsf core under
 * the WDDM driver. struct csf_os over the WDK (the same as malicsf's
 * device.c, without KMDF), the interrupt lines, the firmware file, and a
 * worker thread that owns the core: it takes the DMA buffers SubmitCommand
 * queued (at DISPATCH_LEVEL, where the core's lock cannot be taken), puts
 * their jobs on the queue (csf_wddm.c), runs csf_service on every interrupt
 * and every millisecond while work is in flight, and tells maliwddm which
 * fence is done.
 *
 * Firmware contract as for malicsf: GPU0 is ACPI\RKCP7410, one
 * Memory32Fixed at 0xFB000000 (2 MiB) and three interrupts (job, mmu, gpu);
 * the firmware powers PD_GPU and ungates the GPU clocks; mali_csffw.bin
 * (arch10.8) is in System32\drivers.
 */
#include <ntddk.h>
#include <ntstrsafe.h>
#if defined(_M_ARM64)
#include <intrin.h>
#ifndef ARM64_SYSREG
#define ARM64_SYSREG(op0, op1, crn, crm, op2) \
    ((((op0) & 1) << 14) | (((op1) & 7) << 11) | (((crn) & 15) << 7) | (((crm) & 15) << 3) | ((op2) & 7))
#endif
#endif
#include "../malicsf/csf_wddm.h"
#include "maliwddm_abi.h"
#include "csfgpu.h"
#include "csffault_calc.h"
#include "hitch.h"
#include "stage.h"
#include "../common/memcount.h"

#define CSF_TAG         'fcwM'
#define FW_MAX          (4u * 1024 * 1024)
#define MMIO_MIN        0x200000u       /* doorbells and the LATEST_FLUSH_ID page */
#define IN_DEPTH        CSF_WDDM_DEPTH  /* DMA buffers between SubmitCommand and the worker */
#define PREEMPT_RETRIES 20              /* worker rounds a suspend may be "not now" (G610Csg 2) */

/* cache.asm: DC CVAC / DC CIVAC by VA, then DSB SY. */
VOID MwDcClean(PVOID Va, SIZE_T Length);
VOID MwDcCleanInvalidate(PVOID Va, SIZE_T Length);

typedef struct {
    ULONG Fence, Count, Prio;
    ULONG Node;                         /* csf_wddm's: 0, or 1 the desktop node (G610Csg 3) */
    const void *Owner;                  /* the WDDM device, NULL for paging */
    const void *Ctx;                    /* the WDDM context, NULL for paging */
    MW_CSF_COMMAND Cmds[MW_MAX_CSF_COMMANDS];
} MW_CSF_IN;

/* CsfFaultLog (docs/dev/G610-FAULTS.md): csffault_calc.h decides what an
 * MMU fault's address was. */
C_ASSERT(MW_FL_WHERE_RESIDENT == CSF_FAULT_RESIDENT && MW_FL_WHERE_GONE == CSF_FAULT_GONE &&
         MW_FL_WHERE_UNKNOWN == CSF_FAULT_UNKNOWN && MW_FL_WHERE_OUTSIDE == CSF_FAULT_OUTSIDE);
/* What the shim's emulated G610 allows, too. */
C_ASSERT(MW_CSF_CLIENT_GROUPS == CSF_WDDM_CLIENTS);
#define FL_KINDS        MW_FL_KINDS
#define FL_RECS         CSF_WDDM_FAULT_RECS
#define FL_PIDS         4
#define FL_OWNERS       32
typedef struct {
    struct csf_wddm_fault F;
    MW_CSF_FAULT_ALLOC A;
    ULONG Kind, RunPid;
} MW_CSF_FL;

/* A registry value waiting for the trace writer. */
#define TRACE_DEPTH     128
#define TRACE_NAME      48
typedef struct {
    WCHAR Name[TRACE_NAME];
    ULONG Value;
} MW_TRACE_ENT;

struct _MW_CSF {
    MW_CSF_HOOKS Hooks;
    volatile UCHAR *Regs;
    SIZE_T RegsLength;

    /* What the ISR (or a poll of the raw status) saw, for the waits. */
    volatile LONG JobBits, GpuBits, MmuBits;
    volatile LONG MmuFaultStatus[CSF_AS_COUNT];
    volatile LONG64 MmuFaultAddr[CSF_AS_COUNT];
    volatile LONG Irqs;
    KEVENT JobEvent, GpuEvent;          /* synchronization: the core's waits */
    KEVENT WorkEvent;                   /* synchronization: the worker */
    KEVENT ProgressEvent;               /* notification: csf_os wait/wake */

    ERESOURCE Lock;                     /* the core's lock, PASSIVE or APC level */
    BOOLEAN LockReady;
    PUCHAR Fw;
    SIZE_T FwSize;
    PKTHREAD Worker;
    volatile LONG StopWorker;

    KSPIN_LOCK InLock;
    MW_CSF_IN In[IN_DEPTH];
    ULONG InHead, InCount;
    /* G610Csg 2 (MwCsfPreempt): In entries ever queued and taken (or
     * dropped by a reset), the request's serial and where it cuts; the
     * worker's last one served. Under InLock but PreemptServed. */
    ULONG64 InTotal, InTaken, PreemptAt;
    ULONG PreemptSerial, PreemptServed;
    ULONG PreemptRetries, PreemptAtIdle;
    volatile LONG Busy;                 /* DMA buffers submitted and not done */
    volatile LONG BusyNode[CSF_WDDM_NODES];     /* the same per node (csf_wddm's numbering) */
    /* Busy time for the clock governor (r88dvfs.c), under InLock: from the
     * submission that made Busy 1 to the round that saw it 0 again
     * (panthor_devfreq.c's busy and idle accounting, at this driver's
     * grain: queued work counts as busy). Interrupt time, 100 ns. */
    BOOLEAN BusyOn;
    ULONG64 BusySince, BusyTotal;
    MW_CSF_IN WorkIn;                   /* the worker's copy of the one it takes */
    ULONG InRefused, BadCommands, Completions;
    volatile ULONG LastCompleted;
    ULONG64 PublishedAt;                /* interrupt time of the last live trace */
    ULONG64 RecoverPublishedAt;         /* the same, of the last one a recovery asked for */
    ULONG PublishedJobs;
    ULONG64 OwnerPublishedAt;           /* interrupt time of the last Hooks.Publish */

    /* The trace writer (Tracer): every registry value the worker, the
     * core or the reset path wants written goes through it. */
    KSPIN_LOCK TraceLock;
    MW_TRACE_ENT Trace[TRACE_DEPTH];
    ULONG TraceCount, TraceDropped;
    KEVENT TraceEvent;                  /* synchronization */
    PKTHREAD Tracer;
    volatile LONG StopTracer, TraceRunning;
    volatile LONG WantPublish, WantOwnerPublish;
    /* CsfFaultLog. FlSeen, Fl, FlKind, FlReq, FlPid: the worker's, under
     * the core's lock; FlKept is written last, FlLogged is the trace
     * writer's. FlOwner under InLock. */
    ULONG FlSeen, FlLogged;
    volatile LONG FlKept;
    MW_CSF_FL Fl[FL_RECS], FlLast;
    ULONG FlKind[FL_KINDS], FlTmu, FlListMax;
    struct { ULONG Pid, N; } FlPid[FL_PIDS];
    struct { const void *Owner; ULONG Pid; } FlOwner[FL_OWNERS];
    ULONG FlOwnerNext;
    ULONG WorkMaxMs;                    /* the longest Work() round */
    /* When the worker was first called since it last woke (a submission,
     * the DPC), 0 not; and the longest it was ready and did not run. */
    volatile LONG64 WakeTick;
    ULONG WakeMaxUs;
    ULONG64 LockAt;                     /* when the core's lock was taken, by its holder */
    ULONG LockWaitUs;                   /* and how long its holder waited for it */
    ULONG RoundWaitUs;                  /* the same, of the worker's last round */
    /* Always on, in memory: what the longest hold of the lock and the
     * longest round were spent on (MW_HXO_*, MW_HXP_*, MW_HXS_*). The first
     * group is the holder's, the second the worker's. */
    volatile ULONG LockOp, LockPid;
    ULONG PartUs[MW_HXP_COUNT];
    ULONG HoldMaxUs, HoldMaxOp, HoldMaxPid, HoldMaxPart, HoldMaxPartUs;
    ULONG64 StepAt;
    ULONG Step, StepUs[MW_HXS_COUNT];
    ULONG64 RoundEnd;                   /* when the worker last went to wait */
    ULONG RoundMaxUs, RoundMaxStep, RoundMaxStepUs, RoundMaxWaitUs;
    ULONG BellsSeen;                    /* Dev.doorbell_retries at the last round */
    ULONG OomSeen;                      /* Dev.oom_grown at the last round */
    int LanesResult;                    /* csf_wddm_set_lanes at boot (G610Csg) */
    int NodesResult;                    /* csf_wddm_set_nodes at boot (G610Csg 3) */
    ULONG InRefusedDesktop;             /* of InRefused, the desktop node's */
    ULONG HighSubmits;                  /* DMA buffers from high-priority contexts */
    ULONG PublishRounds;                /* of the 5 s trace */

    struct csf_os Os;
    struct csf_dev Dev;
    struct csf_wddm W;
};

static MW_CSF *C(void *Ctx)
{
    return (MW_CSF *)Ctx;
}

/* ---------------------------------------------------------------- */
/* Log                                                               */
/* ---------------------------------------------------------------- */

/*
 * A registry value is written by the trace writer, never by the thread
 * that has it. Every value maliwddm writes is flushed to disk (ZwFlushKey
 * of the SYSTEM hive), which on the 4M's eMMC during logon takes long
 * enough to matter: until 2026-12-16 the worker wrote the core's values
 * under the core's lock, the counters and the present trace (some 80
 * values, every 5 s) itself. The board run of 6a04043 had the worker away
 * for 4.7 s and 11 s (DMA buffers still queued for it, fences of plain
 * presents never done, a preemption request unanswered, two TDRs), and a
 * laggy desktop: VidMm's maps wait for the same lock.
 *
 * Values queue here (the newest value of a name replaces the one waiting)
 * and the writer writes them; before it runs (MwCsfBoot) and after it
 * stops (MwCsfHalt) they are written at once.
 */
static BOOLEAN SameName(PCWSTR A, PCWSTR B)
{
    for (ULONG i = 0; i < TRACE_NAME; i++) {
        if (A[i] != B[i])
            return FALSE;
        if (A[i] == 0)
            return TRUE;
    }
    return TRUE;
}

static void Defer(MW_CSF *c, PCWSTR Name, ULONG Value)
{
    KIRQL irql;
    ULONG i;

    KeAcquireSpinLock(&c->TraceLock, &irql);
    for (i = 0; i < c->TraceCount; i++)
        if (SameName(c->Trace[i].Name, Name))
            break;
    if (i == c->TraceCount) {
        if (c->TraceCount == TRACE_DEPTH) {
            c->TraceDropped++;
            KeReleaseSpinLock(&c->TraceLock, irql);
            return;
        }
        (void)RtlStringCchCopyW(c->Trace[i].Name, TRACE_NAME, Name);
        c->TraceCount++;
    }
    c->Trace[i].Value = Value;
    KeReleaseSpinLock(&c->TraceLock, irql);
    KeSetEvent(&c->TraceEvent, IO_NO_INCREMENT, FALSE);
}

/* Written by this thread now: before the writer runs, after it stopped,
 * and on the writer itself. */
static BOOLEAN WriteNow(MW_CSF *c)
{
    return !c->TraceRunning || KeGetCurrentThread() == c->Tracer;
}

void MwCsfOwnerPid(MW_CSF *c, const void *Owner, ULONG Pid)
{
    KIRQL irql;
    ULONG i;

    if (c == NULL || !c->Hooks.FaultLog || Owner == NULL)
        return;
    KeAcquireSpinLock(&c->InLock, &irql);
    for (i = 0; i < FL_OWNERS; i++)
        if (c->FlOwner[i].Owner == Owner)
            break;
    if (i == FL_OWNERS) {
        i = c->FlOwnerNext;
        c->FlOwnerNext = (c->FlOwnerNext + 1) % FL_OWNERS;
        c->FlOwner[i].Owner = Owner;
    }
    c->FlOwner[i].Pid = Pid;
    KeReleaseSpinLock(&c->InLock, irql);
}

/* The fault csf_wddm_poll just noted: with the adapter's word on the
 * address, one of MW_FL_*. The worker, under the core's lock. */
static void FaultTake(MW_CSF *c)
{
    const struct csf_wddm *w = &c->W;
    MW_CSF_FL r;
    KIRQL irql;
    ULONG i, least = 0;

    c->FlSeen = w->fault_n;
    RtlZeroMemory(&r, sizeof(r));
    r.F = w->fault_last;
    if (c->Hooks.FaultAlloc != NULL)
        c->Hooks.FaultAlloc(c->Hooks.Owner, r.F.addr, &r.A);
    r.Kind = MwFlKind(r.F.where, r.F.va, r.A.Va, r.A.Maps, r.A.Mapped != 0, r.A.Past != 0 || r.F.past != 0);
    if (r.F.owner != NULL) {
        KeAcquireSpinLock(&c->InLock, &irql);
        for (i = 0; i < FL_OWNERS; i++)
            if (c->FlOwner[i].Owner == r.F.owner)
                r.RunPid = c->FlOwner[i].Pid;
        KeReleaseSpinLock(&c->InLock, irql);
    }
    c->FlKind[r.Kind]++;
    c->FlListMax = r.A.ListMax;
    if (MwFlIsTextureRead(r.F.status))
        c->FlTmu++;
    for (i = 0; i < FL_PIDS; i++) {
        if (c->FlPid[i].N != 0 && c->FlPid[i].Pid == r.RunPid)
            break;
        if (c->FlPid[i].N < c->FlPid[least].N)
            least = i;
    }
    if (i == FL_PIDS) {
        i = least;
        c->FlPid[i].Pid = r.RunPid;
        c->FlPid[i].N = 0;
    }
    c->FlPid[i].N++;
    c->FlLast = r;
    if (c->FlKept < FL_RECS) {
        c->Fl[c->FlKept] = r;
        InterlockedIncrement(&c->FlKept);
    }
}

static void Log(MW_CSF *c, PCWSTR Name, ULONG Value)
{
    if (c->Hooks.Log == NULL || KeGetCurrentIrql() > DISPATCH_LEVEL)
        return;
    if (WriteNow(c)) {
        if (KeGetCurrentIrql() == PASSIVE_LEVEL)
            c->Hooks.Log(c->Hooks.Owner, Name, Value);
        return;
    }
    Defer(c, Name, Value);
}

static void PlatLog(void *Ctx, const char *Name, u64 Val)
{
    MW_CSF *c = C(Ctx);
    WCHAR wname[TRACE_NAME];
    ULONG i;

    if (MwKdPrintOn)
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "maliwddm csf: %s = 0x%llx\n", Name,
                   (unsigned long long)Val);
    for (i = 0; Name[i] && i + 1 < ARRAYSIZE(wname); i++)
        wname[i] = (WCHAR)(UCHAR)Name[i];
    wname[i] = 0;
    Log(c, wname, (ULONG)(Val > 0xffffffffull ? 0xffffffffu : Val));
}

static void PlatMsg(void *Ctx, const char *Text)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (MwKdPrintOn)
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "maliwddm csf: %s\n", Text);
}

/* ---------------------------------------------------------------- */
/* g610_plat                                                         */
/* ---------------------------------------------------------------- */

static u32 Rd(MW_CSF *c, u32 Off)
{
    if (c->Regs == NULL || Off + 4 > c->RegsLength)
        return 0;
    return READ_REGISTER_ULONG((volatile ULONG *)(c->Regs + Off));
}

static void Wr(MW_CSF *c, u32 Off, u32 Val)
{
    if (c->Regs == NULL || Off + 4 > c->RegsLength)
        return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(c->Regs + Off), Val);
}

static u32 PlatRd(void *Ctx, u32 Off)
{
    return Rd(C(Ctx), Off);
}

static void PlatWr(void *Ctx, u32 Off, u32 Val)
{
    Wr(C(Ctx), Off, Val);
}

static void PlatUdelay(void *Ctx, u32 Us)
{
    UNREFERENCED_PARAMETER(Ctx);
    KeStallExecutionProcessor(Us);
}

static u64 PlatNowUs(void *Ctx)
{
    LARGE_INTEGER f, t = KeQueryPerformanceCounter(&f);

    UNREFERENCED_PARAMETER(Ctx);
    if (f.QuadPart <= 0)
        return 0;
    return (u64)(t.QuadPart / f.QuadPart) * 1000000ull +
           (u64)(t.QuadPart % f.QuadPart) * 1000000ull / (u64)f.QuadPart;
}

/* Page tables and the firmware's sections: contiguous, uncached. */
static void *PlatAlloc(void *Ctx, usize Size, u64 PaLimit, u64 *Pa)
{
    PHYSICAL_ADDRESS low, high, skip;
    SIZE_T sz = ROUND_TO_PAGES(Size);
    PVOID va;

    UNREFERENCED_PARAMETER(Ctx);
    low.QuadPart = 0;
    high.QuadPart = (LONGLONG)PaLimit;
    skip.QuadPart = 0;
    va = MmAllocateContiguousMemorySpecifyCache(sz, low, high, skip, MmNonCached);
    if (!va)
        return NULL;
    RtlZeroMemory(va, sz);
    *Pa = (u64)MmGetPhysicalAddress(va).QuadPart;
    return va;
}

static void PlatFree(void *Ctx, void *Va, usize Size)
{
    UNREFERENCED_PARAMETER(Ctx);
    MmFreeContiguousMemorySpecifyCache(Va, ROUND_TO_PAGES(Size), MmNonCached);
}

static void PlatBarrier(void *Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    KeMemoryBarrier();
#if defined(_M_ARM64)
    __dsb(_ARM64_BARRIER_SY);
#endif
}

/* The raw status of a line, taken and cleared here: the ISR is not
 * connected yet while StartDevice brings the MCU up, and interrupts are
 * not trusted on these boards (docs/M3.md). */
static u32 PollRaw(MW_CSF *c, u32 RawOff, u32 ClearOff, u32 Mask)
{
    u32 raw = Rd(c, RawOff) & Mask;

    if (raw)
        Wr(c, ClearOff, raw);
    return raw;
}

static u32 WaitBits(MW_CSF *c, volatile LONG *Bits, PKEVENT Ev, u32 RawOff, u32 ClearOff, u32 Mask, u32 Ms)
{
    u64 end = PlatNowUs(c) + (u64)Ms * 1000;
    u32 got = (u32)InterlockedExchange(Bits, 0) | PollRaw(c, RawOff, ClearOff, 0xffffffffu);

    while (Mask && !(got & Mask)) {
        LARGE_INTEGER to;
        u64 now = PlatNowUs(c);

        if (now >= end)
            break;
        to.QuadPart = -(LONGLONG)CSF_MIN(end - now, 1000ull) * 10;
        (void)KeWaitForSingleObject(Ev, Executive, KernelMode, FALSE, &to);
        got |= (u32)InterlockedExchange(Bits, 0) | PollRaw(c, RawOff, ClearOff, 0xffffffffu);
    }
    return got;
}

static ULONG64 Tick(void)
{
    return (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
}

static ULONG UsSince(ULONG64 T0)
{
    LARGE_INTEGER hz;
    ULONG64 now = (ULONG64)KeQueryPerformanceCounter(&hz).QuadPart, us;

    us = now > T0 ? MwHxUs(now - T0, (ULONG64)hz.QuadPart) : 0;
    return us > 0xFFFFFFFFu ? 0xFFFFFFFFu : (ULONG)us;
}

/* The index of the largest. */
static ULONG Largest(const ULONG *Us, ULONG N)
{
    ULONG best = 0;

    for (ULONG i = 1; i < N; i++)
        if (Us[i] > Us[best])
            best = i;
    return best;
}

static u32 PlatWaitJob(void *Ctx, u32 Mask, u32 Ms)
{
    MW_CSF *c = C(Ctx);
    ULONG64 t0;
    u32 got;

    if (Mask == 0)              /* what the ISR saw, no wait: every round */
        return WaitBits(c, &c->JobBits, &c->JobEvent, JOB_INT_RAWSTAT, JOB_INT_CLEAR, Mask, Ms);
    t0 = Tick();
    got = WaitBits(c, &c->JobBits, &c->JobEvent, JOB_INT_RAWSTAT, JOB_INT_CLEAR, Mask, Ms);
    c->PartUs[MW_HXP_ACK] += UsSince(t0);
    return got;
}

static u32 PlatWaitGpu(void *Ctx, u32 Mask, u32 Ms)
{
    MW_CSF *c = C(Ctx);
    ULONG64 t0 = Tick();
    u32 got = WaitBits(c, &c->GpuBits, &c->GpuEvent, GPU_INT_RAWSTAT, GPU_INT_CLEAR, Mask, Ms);

    c->PartUs[MW_HXP_FLUSH] += UsSince(t0);
    return got;
}

static u32 TimerHz(void)
{
#if defined(_M_ARM64)
    return (u32)_ReadStatusReg(ARM64_SYSREG(3, 3, 14, 0, 0));    /* CNTFRQ_EL0 */
#else
    return 0;
#endif
}

/* ---------------------------------------------------------------- */
/* csf_os: memory (malicsf device.c's)                               */
/* ---------------------------------------------------------------- */

typedef struct _CSF_MEM_OS {
    PMDL Mdl;
    MEMORY_CACHING_TYPE Cache;
} CSF_MEM_OS;

static int MemAlloc(u64 Size, u32 Flags, struct csf_mem *M)
{
    PHYSICAL_ADDRESS low, high, skip;
    CSF_MEM_OS *o;
    PPFN_NUMBER pfn;
    SIZE_T i, n = (SIZE_T)(Size >> PAGE_SHIFT);

    RtlZeroMemory(M, sizeof(*M));
    o = (CSF_MEM_OS *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*o), CSF_TAG);
    M->pa = (u64 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, n * sizeof(u64), CSF_TAG);
    if (!o || !M->pa)
        goto fail;
    o->Cache = (Flags & CSF_MEM_CACHED) ? MmCached : MmWriteCombined;
    low.QuadPart = 0;
    high.QuadPart = 0xFFFFFFFFFFLL;
    skip.QuadPart = 0;
    o->Mdl = MmAllocatePagesForMdlEx(low, high, skip, (SIZE_T)Size, o->Cache,
                                     MM_ALLOCATE_FULLY_REQUIRED | MM_DONT_ZERO_ALLOCATION);
    if (!o->Mdl)
        goto fail;
    if (MmGetMdlByteCount(o->Mdl) != Size) {
        MmFreePagesFromMdl(o->Mdl);
        ExFreePool(o->Mdl);
        goto fail;
    }
    M->kva = MmMapLockedPagesSpecifyCache(o->Mdl, KernelMode, o->Cache, NULL, FALSE,
                                          (ULONG)NormalPagePriority | MdlMappingNoExecute);
    if (!M->kva) {
        MmFreePagesFromMdl(o->Mdl);
        ExFreePool(o->Mdl);
        goto fail;
    }
    RtlZeroMemory(M->kva, (SIZE_T)Size);
    if (Flags & CSF_MEM_CACHED)
        MwDcCleanInvalidate(M->kva, (SIZE_T)Size);
    pfn = MmGetMdlPfnArray(o->Mdl);
    for (i = 0; i < n; i++)
        M->pa[i] = (u64)pfn[i] << PAGE_SHIFT;
    M->size = Size;
    M->flags = Flags;
    M->os = o;
    return 0;

fail:
    if (M->pa)
        ExFreePoolWithTag(M->pa, CSF_TAG);
    if (o)
        ExFreePoolWithTag(o, CSF_TAG);
    RtlZeroMemory(M, sizeof(*M));
    return -MK_ENOMEM;
}

/* With the core's lock held, as nearly every call of the core's: the time
 * goes to the hold (OsUnlock). */
static int OsMemAlloc(void *Ctx, u64 Size, u32 Flags, struct csf_mem *M)
{
    ULONG64 t0 = Tick();
    int r = MemAlloc(Size, Flags, M);

    C(Ctx)->PartUs[MW_HXP_MEM] += UsSince(t0);
    return r;
}

static void OsMemFree(void *Ctx, struct csf_mem *M)
{
    CSF_MEM_OS *o = (CSF_MEM_OS *)M->os;
    ULONG64 t0 = Tick();

    if (o) {
        if (M->kva)
            MmUnmapLockedPages(M->kva, o->Mdl);
        MmFreePagesFromMdl(o->Mdl);
        ExFreePool(o->Mdl);
        ExFreePoolWithTag(o, CSF_TAG);
    }
    if (M->pa)
        ExFreePoolWithTag(M->pa, CSF_TAG);
    RtlZeroMemory(M, sizeof(*M));
    C(Ctx)->PartUs[MW_HXP_MEM] += UsSince(t0);
}

/* No process maps the core's objects under WDDM: buffers are allocations,
 * mapped by VidMm's Lock. These are never called (csf_map is not used). */
static int OsMemMapUser(void *Ctx, struct csf_mem *M, u64 Size, u64 *Uva, void **Cookie)
{
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(M);
    UNREFERENCED_PARAMETER(Size);
    *Uva = 0;
    *Cookie = NULL;
    return -MK_ENOSYS;
}

static void OsMemUnmapUser(void *Ctx, struct csf_mem *M, void *Cookie)
{
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(M);
    UNREFERENCED_PARAMETER(Cookie);
}

static void OsMemSync(void *Ctx, struct csf_mem *M, u64 Off, u64 Size, int Invalidate)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Invalidate)
        MwDcCleanInvalidate((PUCHAR)M->kva + Off, (SIZE_T)Size);
    else
        MwDcClean((PUCHAR)M->kva + Off, (SIZE_T)Size);
}

static int OsMmioMapUser(void *Ctx, u64 *Uva, void **Cookie)
{
    UNREFERENCED_PARAMETER(Ctx);
    *Uva = 0;
    *Cookie = NULL;
    return -MK_ENOSYS;
}

static void OsMmioUnmapUser(void *Ctx, void *Cookie)
{
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(Cookie);
}

static void *OsZalloc(void *Ctx, usize Size)
{
    UNREFERENCED_PARAMETER(Ctx);
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, Size ? Size : 1, CSF_TAG);     /* zeroed */
}

static void OsKfree(void *Ctx, void *P)
{
    UNREFERENCED_PARAMETER(Ctx);
    ExFreePoolWithTag(P, CSF_TAG);
}

/* Op: MW_HXO_*, who takes it. */
static void LockFor(MW_CSF *c, ULONG Op)
{
    ULONG64 t0 = Tick(), had;

    /* Who has it now, if anybody: read without it, for the record only. */
    had = c->LockOp | (ULONG64)c->LockPid << 32;
    KeEnterCriticalRegion();
    (void)ExAcquireResourceExclusiveLite(&c->Lock, TRUE);
    /* The core may take it again inside itself: the outer times count. */
    if (ExIsResourceAcquiredSharedLite(&c->Lock) > 1)
        return;
    c->LockAt = Tick();
    c->LockWaitUs = UsSince(t0);
    c->LockOp = Op;
    c->LockPid = MW_HX_PID();
    RtlZeroMemory(c->PartUs, sizeof(c->PartUs));
    if (c->LockWaitUs >= 500)
        MwHx(MW_HX_LOCK, MW_HX_PID(), c->LockWaitUs, had);
}

static void OsLock(void *Ctx)
{
    LockFor(C(Ctx), MW_HXO_OTHER);
}

static void OsUnlock(void *Ctx)
{
    MW_CSF *c = C(Ctx);
    BOOLEAN last = ExIsResourceAcquiredSharedLite(&c->Lock) <= 1;
    ULONG us = 0, op = 0, part = 0, partUs = 0;

    if (last) {
        us = UsSince(c->LockAt);
        op = c->LockOp;
        partUs = c->PartUs[MW_HXP_MEM] + c->PartUs[MW_HXP_ACK] + c->PartUs[MW_HXP_FLUSH];
        c->PartUs[MW_HXP_REST] = us > partUs ? us - partUs : 0;
        part = Largest(c->PartUs, MW_HXP_COUNT);
        partUs = c->PartUs[part];
        if (us > c->HoldMaxUs) {
            c->HoldMaxUs = us;
            c->HoldMaxOp = op;
            c->HoldMaxPid = c->LockPid;
            c->HoldMaxPart = part;
            c->HoldMaxPartUs = partUs;
        }
    }
    ExReleaseResourceLite(&c->Lock);
    if (last && us >= 2000)
        MwHx(MW_HX_HELD, MW_HX_PID(), us, MwHxHeldB(op, part, partUs));
    KeLeaveCriticalRegion();
}

static void OsWait(void *Ctx, u32 Us)
{
    MW_CSF *c = C(Ctx);
    LARGE_INTEGER to;

    to.QuadPart = -(LONGLONG)Us * 10;
    (void)KeWaitForSingleObject(&c->ProgressEvent, Executive, KernelMode, FALSE, &to);
    KeClearEvent(&c->ProgressEvent);
}

static void OsWake(void *Ctx)
{
    KeSetEvent(&C(Ctx)->ProgressEvent, IO_NO_INCREMENT, FALSE);
}

/* The fault registers of each faulting AS, as the ISR or this poll read
 * them before clearing. */
static void TakeMmuFault(MW_CSF *c, u32 St)
{
    u32 as;

    for (as = 0; as < CSF_AS_COUNT; as++)
        if (St & MMU_IRQ_AS(as)) {
            c->MmuFaultStatus[as] = (LONG)Rd(c, AS_BASE(as) + AS_FAULTSTATUS);
            c->MmuFaultAddr[as] = (LONG64)(Rd(c, AS_BASE(as) + AS_FAULTADDRESS) |
                                           ((u64)Rd(c, AS_BASE(as) + AS_FAULTADDRESS + 4) << 32));
        }
}

static u32 OsTakeMmuIrq(void *Ctx, u32 *Status, u64 *Addr)
{
    MW_CSF *c = C(Ctx);
    u32 raw = Rd(c, MMU_INT_RAWSTAT) & 0xffffu;     /* faults only; 16 to 31 are REQ_COMPLETE */
    u32 bits;

    if (raw) {
        TakeMmuFault(c, raw);
        Wr(c, MMU_INT_CLEAR, raw);
        InterlockedOr(&c->MmuBits, (LONG)raw);
    }
    bits = (u32)InterlockedExchange(&c->MmuBits, 0);
    for (u32 as = 0; as < CSF_AS_COUNT; as++) {
        Status[as] = (u32)c->MmuFaultStatus[as];
        Addr[as] = (u64)c->MmuFaultAddr[as];
    }
    return bits;
}

static void OsInit(MW_CSF *c)
{
    struct csf_os *o = &c->Os;

    RtlZeroMemory(o, sizeof(*o));
    o->p.ctx = c;
    o->p.rd = PlatRd;
    o->p.wr = PlatWr;
    o->p.udelay = PlatUdelay;
    o->p.alloc = PlatAlloc;
    o->p.free = PlatFree;
    o->p.barrier = PlatBarrier;
    o->p.wait_job_irq = PlatWaitJob;
    o->p.wait_gpu_irq = PlatWaitGpu;
    o->p.now_us = PlatNowUs;
    o->p.timer_hz = TimerHz();
    o->p.log = PlatLog;
    o->p.msg = PlatMsg;
    o->mem_alloc = OsMemAlloc;
    o->mem_free = OsMemFree;
    o->mem_map_user = OsMemMapUser;
    o->mem_unmap_user = OsMemUnmapUser;
    o->mem_sync = OsMemSync;
    o->mmio_map_user = OsMmioMapUser;
    o->mmio_unmap_user = OsMmioUnmapUser;
    o->zalloc = OsZalloc;
    o->kfree = OsKfree;
    o->lock = OsLock;
    o->unlock = OsUnlock;
    o->wait = OsWait;
    o->wake = OsWake;
    o->take_mmu_irq = OsTakeMmuIrq;
}

/* ---------------------------------------------------------------- */
/* Interrupts                                                        */
/* ---------------------------------------------------------------- */

BOOLEAN MwCsfIsr(MW_CSF *c)
{
    u32 job, mmu, gpu;

    if (c == NULL || c->Regs == NULL)
        return FALSE;
    job = Rd(c, JOB_INT_STAT);
    mmu = Rd(c, MMU_INT_STAT);
    gpu = Rd(c, GPU_INT_STAT);
    if (!job && !mmu && !gpu)
        return FALSE;
    if (job) {
        Wr(c, JOB_INT_CLEAR, job);
        InterlockedOr(&c->JobBits, (LONG)job);
    }
    if (mmu) {
        TakeMmuFault(c, mmu & 0xffffu);
        Wr(c, MMU_INT_CLEAR, mmu);
        InterlockedOr(&c->MmuBits, (LONG)mmu);
    }
    if (gpu) {
        Wr(c, GPU_INT_CLEAR, gpu);
        InterlockedOr(&c->GpuBits, (LONG)gpu);
    }
    InterlockedIncrement(&c->Irqs);
    MwHx(MW_HX_IRQ, 0, job, (ULONG64)mmu << 32 | gpu);
    return TRUE;
}

/* At most DISPATCH_LEVEL. */
static void CallWorker(MW_CSF *c)
{
    (void)InterlockedCompareExchange64(&c->WakeTick, (LONG64)Tick(), 0);
    KeSetEvent(&c->WorkEvent, IO_NO_INCREMENT, FALSE);
}

void MwCsfDpc(MW_CSF *c)
{
    if (c == NULL)
        return;
    KeSetEvent(&c->JobEvent, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&c->GpuEvent, IO_NO_INCREMENT, FALSE);
    CallWorker(c);
}

/* ---------------------------------------------------------------- */
/* The worker                                                        */
/* ---------------------------------------------------------------- */

/* Now, in the clock the busy time is counted in (100 ns). The precise one:
 * KeQueryInterruptTime moves on only at the clock interrupt, up to 15.6 ms
 * apart, so a job shorter than that could count as no time at all, and the
 * clock governor saw a burst begin only at the next one. Any IRQL. */
ULONG64 MwCsfBusyNow(void)
{
    ULONG64 qpc;

    return KeQueryInterruptTimePrecise(&qpc);
}

/* Under InLock: the busy interval, if one is open, ends now. */
static void BusyClose(MW_CSF *c)
{
    if (c->BusyOn) {
        c->BusyTotal += MwCsfBusyNow() - c->BusySince;
        c->BusyOn = FALSE;
    }
}

ULONG64 MwCsfBusyTime(MW_CSF *c)
{
    KIRQL irql;
    ULONG64 t;

    if (c == NULL)
        return 0;
    KeAcquireSpinLock(&c->InLock, &irql);
    t = c->BusyTotal;
    if (c->BusyOn)
        t += MwCsfBusyNow() - c->BusySince;
    KeReleaseSpinLock(&c->InLock, irql);
    return t;
}

/* The oldest DMA buffer SubmitCommand queued, copied out; none past the
 * Limit'th ever queued (a preemption's cut). */
static BOOLEAN TakeIn(MW_CSF *c, MW_CSF_IN *Out, ULONG64 Limit)
{
    KIRQL irql;
    BOOLEAN got = FALSE;

    KeAcquireSpinLock(&c->InLock, &irql);
    if (c->InCount != 0 && c->InTaken < Limit) {
        *Out = c->In[c->InHead];
        c->InHead = (c->InHead + 1) % IN_DEPTH;
        c->InCount--;
        c->InTaken++;
        got = TRUE;
    }
    KeReleaseSpinLock(&c->InLock, irql);
    return got;
}

/* The worker goes on to Next (MW_HXS_*); the time since the last call was
 * the step's before it. */
static void Step(MW_CSF *c, ULONG Next)
{
    c->StepUs[c->Step] += UsSince(c->StepAt);
    c->StepAt = Tick();
    c->Step = Next;
}

static void Work(MW_CSF *c)
{
    MW_CSF_IN *in = &c->WorkIn;
    struct csf_wddm_cmd cmds[CSF_WDDM_MAX_CMDS];
    u32 fence = 0, before, popped, before_node[CSF_WDDM_NODES], popped_node[CSF_WDDM_NODES], mask, k;
    int done;
    BOOLEAN idle, recovered = FALSE, preempt;
    ULONG serial;
    ULONG64 limit = ~0ull;
    KIRQL irql;

    /* A preemption request: everything queued before it goes on the
     * groups' queues, then it is handed back; what came after waits for the
     * next round. */
    KeAcquireSpinLock(&c->InLock, &irql);
    serial = c->PreemptSerial;
    preempt = serial != c->PreemptServed;
    if (preempt)
        limit = c->PreemptAt;
    KeReleaseSpinLock(&c->InLock, irql);

    MwAt(MW_ST_WORKER, MW_AT_SUBMIT);
    LockFor(c, MW_HXO_WORKER);
    c->RoundWaitUs = c->LockWaitUs;
    Step(c, MW_HXS_SUBMIT);
    while (TakeIn(c, in, limit)) {
        u32 n = in->Count <= CSF_WDDM_MAX_CMDS ? in->Count : 0;
        int r;

        for (u32 i = 0; i < n; i++) {
            cmds[i].stream_addr = in->Cmds[i].StreamAddr;
            cmds[i].stream_size = in->Cmds[i].StreamSize;
            cmds[i].queue = in->Cmds[i].Queue & MW_CSF_QUEUE_MASK;
            cmds[i].gen = in->Cmds[i].Gen;
            cmds[i].client = in->Cmds[i].Group;
            cmds[i].after_all = (in->Cmds[i].Queue & MW_CSF_QUEUE_AFTER_ALL) != 0;
        }
        if ((c->Hooks.FlushMode & 2) && n)
            (void)csf_gpu_flush(&c->Dev);
        r = csf_wddm_submit_node(&c->W, in->Fence, in->Node, in->Prio, in->Owner, in->Ctx, cmds, n);
        if (r == -MK_EINVAL) {
            /* Render checked them; still, the fence must come in order. */
            c->BadCommands++;
            r = csf_wddm_submit_node(&c->W, in->Fence, in->Node, in->Prio, in->Owner, in->Ctx, NULL, 0);
        }
        if (r) {
            /* Should not happen: Busy keeps what is not done under the
             * depth, and done ones leave the ring at once (pop_done). A
             * buffer refused here never completes, and dxgkrnl will time
             * its node out: counted, by node. */
            c->InRefused++;
            if (in->Node)
                c->InRefusedDesktop++;
        }
        MwHx(MW_HX_START, 0, in->Node ? in->Fence | MW_HX_DESKTOP_FENCE : in->Fence, n);
    }
    MwAt(MW_ST_WORKER, MW_AT_POLL);
    Step(c, MW_HXS_POLL);
    before = csf_wddm_busy(&c->W);
    for (k = 0; k < CSF_WDDM_NODES; k++)
        before_node[k] = csf_wddm_busy_node(&c->W, k);
    done = csf_wddm_poll(&c->W, &fence);
    if (c->W.fault_n != c->FlSeen)
        FaultTake(c);
    mask = c->W.done_mask;
    /* The group ended by itself (CS fatal, MMU fault): until 2026-12-16 its
     * fences waited for dxgkrnl's TDR, 2 s with the 3D node stalled and a
     * preemption request that could not be answered (it waits for the
     * queue to drain), then a TDR; on the board, a TDR every 3 s. The group
     * is replaced now and the queued fences complete. */
    if (c->Hooks.Recover && (c->W.state & CSF_WDDM_HUNG)) {
        u32 f = 0;

        MwAt(MW_ST_WORKER, MW_AT_RECOVER);
        Step(c, MW_HXS_RECOVER);
        if (csf_wddm_recover(&c->W, &f)) {
            fence = f;
            done = 1;
        }
        mask |= c->W.done_mask;
        recovered = TRUE;
    }
    if (preempt) {
        MwAt(MW_ST_WORKER, MW_AT_PREEMPT);
        Step(c, MW_HXS_PREEMPT);
        int r = csf_wddm_preempt(&c->W);   /* counts what it handed back */

        if (r == -MK_EBUSY && ++c->PreemptRetries < PREEMPT_RETRIES) {
            preempt = FALSE;            /* again next round, 1 ms on */
        } else {
            c->PreemptRetries = 0;
            c->PreemptServed = serial;
            /* Nothing handed back, the buffers still queued: the request
             * is answered once they are done (CsfIdle), as with G610Csg 0. */
            if (r < 0) {
                c->PreemptAtIdle++;
                preempt = FALSE;
            }
        }
    }
    if (c->Dev.oom_grown != c->OomSeen) {
        c->OomSeen = c->Dev.oom_grown;
        MwHx(MW_HX_HEAP, 0, c->OomSeen, c->PartUs[MW_HXP_MEM]);
    }
    if (c->Dev.doorbell_retries != c->BellsSeen) {
        c->BellsSeen = c->Dev.doorbell_retries;
        MwHx(MW_HX_BELL, 0, c->BellsSeen, 0);
    }
    popped = before - csf_wddm_busy(&c->W);
    /* Under the lock: a reset (which zeroes Busy) is either before or after. */
    if (popped)
        InterlockedAdd(&c->Busy, -(LONG)popped);
    for (k = 0; k < CSF_WDDM_NODES; k++)
        popped_node[k] = before_node[k] - csf_wddm_busy_node(&c->W, k);
    if (c->BusyOn && c->Busy == 0) {
        KeAcquireSpinLock(&c->InLock, &irql);   /* Work's own irql */
        if (c->Busy == 0)
            BusyClose(c);
        KeReleaseSpinLock(&c->InLock, irql);
    }
    /* The clock governor's round (r88dvfs.c): under the core's lock, so
     * never across a reset, a recovery or the MCU's boot, nor while a CSG
     * SUSPEND or RESUME waits for its ack (csf_wddm_preempt above and the
     * resumes in csf_wddm_submit_full and _poll are made under this lock
     * and done before it is let go). Busy, and so the busy time, counts
     * the DMA buffers of every lane; buffers a preemption handed back
     * count again once they are submitted again. */
    MwAt(MW_ST_WORKER, MW_AT_CLOCK);
    Step(c, MW_HXS_CLOCK);
    if (c->Hooks.Tick != NULL)
        c->Hooks.Tick(c->Hooks.Owner, MwCsfBusyTime(c));
    /* Said under the lock too: a reset takes it before it reads the last
     * completed fence for dxgkrnl. A fence popped here and said only after
     * that reset would be one dxgkrnl has already submitted again under
     * another number. The hook only goes to interrupt level and back. */
    (void)done;
    (void)fence;
    /* Each node's newest done fence (a node's own order). */
    MwAt(MW_ST_WORKER, MW_AT_NOTIFY);
    Step(c, MW_HXS_NOTIFY);
    for (k = 0; k < CSF_WDDM_NODES; k++)
        if (mask & (1u << k)) {
            c->Completions++;
            if (k == 0)
                c->LastCompleted = c->W.node_completed[0];
            c->Hooks.Completed(c->Hooks.Owner, k ? MW_CSF_DESKTOP_NODE : 0, c->W.node_completed[k]);
        }
    /* A node is idle (MwCsfBusyNode) once dxgkrnl knows of its last fence,
     * not before: PreemptCommand answers for an idle node at once, with the
     * last fence it was told of. Until 2026-12-24 the count went down above,
     * and a request that came in between was told "preempted" of a buffer that
     * was done: dxgkrnl took it back to run it again, and then its old fence
     * completed. Still under the lock, for the resets. */
    for (k = 0; k < CSF_WDDM_NODES; k++)
        if (popped_node[k])
            InterlockedAdd(&c->BusyNode[k], -(LONG)popped_node[k]);
    OsUnlock(c);
    Step(c, MW_HXS_REST);
    /* After the completions: DMA_PREEMPTED names the last one. */
    if (preempt && c->Hooks.Preempted != NULL)
        c->Hooks.Preempted(c->Hooks.Owner, serial);
    /* By the trace writer; at most once a second, as a program that faults
     * all the time gets as many recoveries. */
    if (recovered && KeQueryInterruptTime() - c->RecoverPublishedAt > 10000000) {
        c->RecoverPublishedAt = KeQueryInterruptTime();
        MwCsfPublish(c);
    }
    idle = c->BusyNode[0] == 0 || c->BusyNode[1] == 0;
    if (idle && c->Hooks.Idle != NULL)
        c->Hooks.Idle(c->Hooks.Owner);
    /* A few values every 5 s while jobs run, for a look from outside
     * (every registry write is flushed: not more often). */
    if (c->W.jobs != c->PublishedJobs && KeQueryInterruptTime() - c->PublishedAt > 5ull * 10000000) {
        c->PublishedAt = KeQueryInterruptTime();
        c->PublishedJobs = c->W.jobs;
        /* All the counters, by the trace writer (MwCsfPublish). Until
         * 2026-12-16 only these six went out between resets, so a run with
         * no TDR had no CsfCsFatals, CsfSubmits, ... at all (the trace of
         * the previous start is deleted at StartDevice). The first time
         * and every 30 s: each value is a flush of the SYSTEM hive. */
        if (c->PublishRounds++ % 6 == 0)
            MwCsfPublish(c);
        else
            Log(c, L"CsfJobs", c->W.jobs);
    }
    /* The owner's trace (the present trace), every 5 s whether jobs ran or
     * not: a black screen with no GPU work is a case too. */
    if (c->Hooks.Publish != NULL && KeQueryInterruptTime() - c->OwnerPublishedAt > 5ull * 10000000) {
        c->OwnerPublishedAt = KeQueryInterruptTime();
        if (WriteNow(c)) {
            c->Hooks.Publish(c->Hooks.Owner);
        } else {
            InterlockedExchange(&c->WantOwnerPublish, 1);
            KeSetEvent(&c->TraceEvent, IO_NO_INCREMENT, FALSE);
        }
    }
}

void MwCsfProbe(MW_CSF *c, ULONG64 Va, ULONG Value, MW_CSF_PROBE_OUT *Out)
{
    struct csf_wddm_probe p;
    LARGE_INTEGER ms;

    RtlZeroMemory(Out, sizeof(*Out));
    /* G610ProcessAs: the group may have to come from another process first,
     * once its work is done (-MK_EBUSY). */
    for (ULONG i = 0;; i++) {
        OsLock(c);
        Out->Result = csf_wddm_probe(&c->W, Va, Value, &p);
        OsUnlock(c);
        if (!c->W.process_as || Out->Result != -MK_EBUSY || i == 500)
            break;
        ms.QuadPart = -10LL * 1000;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &ms);
    }
    Out->Pte = p.pte;
    Out->RecPa = p.rec_pa;
    Log(c, L"CsfProbeResult", (ULONG)Out->Result);
    if (Out->Result != 0)
        return;
    KeSetEvent(&c->WorkEvent, IO_NO_INCREMENT, FALSE);
    ms.QuadPart = -10LL * 1000;
    for (ULONG i = 0; i < 500; i++) {
        BOOLEAN done;

        OsLock(c);
        csf_service(&c->Dev);     /* the queue only: the worker pops the fences */
        done = (BOOLEAN)(csf_wddm_probe_done(&c->W, &p) != 0);
        if (done)
            (void)csf_gpu_flush(&c->Dev);
        OsUnlock(c);
        if (done)
            break;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &ms);
    }
    Out->Control = p.control;
    Out->Done = (ULONG)p.done;
}

NTSTATUS MwCsfFlushCaches(MW_CSF *c)
{
    int r;

    if (c == NULL || !c->LockReady)
        return STATUS_DEVICE_NOT_READY;
    LockFor(c, MW_HXO_FLUSH);
    r = csf_gpu_flush(&c->Dev);
    OsUnlock(c);
    return r == 0 ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

static VOID Worker(PVOID Ctx)
{
    MW_CSF *c = C(Ctx);

    /* Every fence of every process goes through this thread, dwm's among
     * them. PsCreateSystemThread starts it at 8, the priority of an ordinary
     * program's threads: with the processors taken by those, or by a
     * foreground program's boosted ones, a finished frame waited for its
     * turn, and WorkMaxMs, which times the rounds, did not see it. The
     * copy thread (command.c) has had 15 from the start. */
    (void)KeSetPriorityThread(KeGetCurrentThread(), (KPRIORITY)c->Hooks.WorkerPrio);
    while (!c->StopWorker) {
        LARGE_INTEGER to;

        /* 1 ms while work is in flight (a lost interrupt costs that much),
         * 20 ms when idle: the core's timeouts and the MMU's faults. */
        to.QuadPart = -10LL * 1000 * (c->Busy != 0 ? 1 : 20);
        MwAt(MW_ST_WORKER, MW_AT_WAIT);
        (void)KeWaitForSingleObject(&c->WorkEvent, Executive, KernelMode, FALSE, &to);
        if (c->StopWorker)
            break;
        {
            ULONG64 t0 = KeQueryInterruptTime(), r0 = Tick();
            LONG64 called = InterlockedExchange64(&c->WakeTick, 0);
            ULONG ms, us, step;

            /* Called while it was in its last round: that round's time, not
             * a wait for a processor. Until 2026-12-23 it counted here too,
             * and a round of 143 ms showed as a CsfWakeMaxUs of 143 ms. */
            if (called != 0 && (ULONG64)called < c->RoundEnd)
                called = (LONG64)c->RoundEnd;
            if (called != 0 && r0 > (ULONG64)called) {
                us = UsSince((ULONG64)called);
                if (us > c->WakeMaxUs)
                    c->WakeMaxUs = us;
                if (us >= 2000)
                    MwHx(MW_HX_WAKE, 0, us, 0);
            }
            RtlZeroMemory(c->StepUs, sizeof(c->StepUs));
            c->Step = MW_HXS_LOCK;
            c->StepAt = r0;
            Work(c);
            Step(c, MW_HXS_REST);
            c->RoundEnd = c->StepAt;
            us = UsSince(r0);
            if (us >= 2000 || us > c->RoundMaxUs) {
                step = Largest(c->StepUs, MW_HXS_COUNT);
                if (us > c->RoundMaxUs) {
                    c->RoundMaxUs = us;
                    c->RoundMaxStep = step;
                    c->RoundMaxStepUs = c->StepUs[step];
                    c->RoundMaxWaitUs = c->RoundWaitUs;
                }
                if (us >= 2000)
                    MwHx(MW_HX_ROUND, 0, us, MwHxRoundB(c->RoundWaitUs, step, c->StepUs[step]));
            }
            /* A round should take well under a millisecond: what it was
             * kept from by (a lock, a registry flush) shows here. */
            ms = (ULONG)((KeQueryInterruptTime() - t0) / 10000);
            if (ms > c->WorkMaxMs) {
                c->WorkMaxMs = ms;
                if (ms >= 100)
                    Log(c, L"CsfWorkMaxMs", ms);
            }
        }
    }
    MwAt(MW_ST_WORKER, MW_AT_ENDED);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static void PublishNow(MW_CSF *c);

static VOID Tracer(PVOID Ctx)
{
    MW_CSF *c = C(Ctx);

    for (;;) {
        LARGE_INTEGER to;
        BOOLEAN stop = c->StopTracer != 0;
        MwAt(MW_ST_TRACER, MW_AT_RUN);
        LONG batch = c->Hooks.LogBegin != NULL ? c->Hooks.LogBegin() : -1;

        for (;;) {
            MW_TRACE_ENT e = {0};
            KIRQL irql;
            BOOLEAN got = FALSE;

            KeAcquireSpinLock(&c->TraceLock, &irql);
            if (c->TraceCount != 0) {
                e = c->Trace[0];
                c->TraceCount--;
                if (c->TraceCount != 0)
                    RtlMoveMemory(&c->Trace[0], &c->Trace[1], c->TraceCount * sizeof(c->Trace[0]));
                got = TRUE;
            }
            KeReleaseSpinLock(&c->TraceLock, irql);
            if (!got)
                break;
            if (c->Hooks.Log != NULL)
                c->Hooks.Log(c->Hooks.Owner, e.Name, e.Value);
        }
        if (InterlockedExchange(&c->WantPublish, 0))
            PublishNow(c);
        if (InterlockedExchange(&c->WantOwnerPublish, 0) && c->Hooks.Publish != NULL)
            c->Hooks.Publish(c->Hooks.Owner);
        if (c->Hooks.LogEnd != NULL)
            c->Hooks.LogEnd(c->Hooks.Owner, batch);
        if (stop)
            break;
        MwAt(MW_ST_TRACER, MW_AT_WAIT);
        to.QuadPart = -10LL * 1000 * 1000;      /* 1 s */
        (void)KeWaitForSingleObject(&c->TraceEvent, Executive, KernelMode, FALSE, &to);
    }
    MwAt(MW_ST_TRACER, MW_AT_ENDED);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* The trace writer, at a priority below the worker's. */
static NTSTATUS TracerStart(MW_CSF *c)
{
    OBJECT_ATTRIBUTES oa;
    HANDLE h;
    NTSTATUS st;

    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, Tracer, c);
    if (!NT_SUCCESS(st))
        return st;
    st = ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&c->Tracer, NULL);
    ZwClose(h);
    if (!NT_SUCCESS(st)) {
        /* Running, with nothing to wait for it with: told to stop (it holds
         * nothing between rounds) and given time to. */
        LARGE_INTEGER d;

        c->Tracer = NULL;
        InterlockedExchange(&c->StopTracer, 1);
        KeSetEvent(&c->TraceEvent, IO_NO_INCREMENT, FALSE);
        d.QuadPart = -10LL * 1000 * 200;
        KeDelayExecutionThread(KernelMode, FALSE, &d);
        return st;
    }
    (void)KeSetPriorityThread(c->Tracer, LOW_REALTIME_PRIORITY - 10);
    InterlockedExchange(&c->TraceRunning, 1);
    return STATUS_SUCCESS;
}

/* Everything still queued is written, then the writer ends; values after
 * this are written at once. */
static void TracerStop(MW_CSF *c)
{
    if (c->Tracer == NULL)
        return;
    InterlockedExchange(&c->StopTracer, 1);
    KeSetEvent(&c->TraceEvent, IO_NO_INCREMENT, FALSE);
    (void)KeWaitForSingleObject(c->Tracer, Executive, KernelMode, FALSE, NULL);
    InterlockedExchange(&c->TraceRunning, 0);
    ObDereferenceObject(c->Tracer);
    c->Tracer = NULL;
    if (c->TraceDropped != 0)
        Log(c, L"CsfTraceDropped", c->TraceDropped);
}

/* ---------------------------------------------------------------- */
/* Firmware                                                          */
/* ---------------------------------------------------------------- */

static NTSTATUS ReadFile(PCWSTR Path, PUCHAR *Out, SIZE_T *OutSize)
{
    UNICODE_STRING p;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    FILE_STANDARD_INFORMATION info;
    LARGE_INTEGER off;
    HANDLE h;
    PUCHAR buf;
    NTSTATUS st;
    ULONG size;

    RtlInitUnicodeString(&p, Path);
    InitializeObjectAttributes(&oa, &p, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                      NULL, 0);
    if (!NT_SUCCESS(st))
        return st;
    st = ZwQueryInformationFile(h, &iosb, &info, sizeof(info), FileStandardInformation);
    if (!NT_SUCCESS(st))
        goto out;
    if (info.EndOfFile.QuadPart <= 0 || info.EndOfFile.QuadPart > FW_MAX) {
        st = STATUS_FILE_TOO_LARGE;
        goto out;
    }
    size = (ULONG)info.EndOfFile.QuadPart;
    buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, size, CSF_TAG);
    if (!buf) {
        st = STATUS_INSUFFICIENT_RESOURCES;
        goto out;
    }
    off.QuadPart = 0;
    st = ZwReadFile(h, NULL, NULL, NULL, &iosb, buf, size, &off, NULL);
    if (NT_SUCCESS(st) && iosb.Information != size)
        st = STATUS_END_OF_FILE;
    if (!NT_SUCCESS(st)) {
        ExFreePoolWithTag(buf, CSF_TAG);
        goto out;
    }
    *Out = buf;
    *OutSize = size;
out:
    ZwClose(h);
    return st;
}

/* ---------------------------------------------------------------- */
/* Entry points                                                      */
/* ---------------------------------------------------------------- */

static void Free(MW_CSF *c)
{
    if (c->Fw != NULL)
        ExFreePoolWithTag(c->Fw, CSF_TAG);
    if (c->LockReady)
        (void)ExDeleteResourceLite(&c->Lock);
    ExFreePoolWithTag(c, CSF_TAG);
}

NTSTATUS MwCsfCreate(volatile ULONG *Regs, SIZE_T RegsLength, const MW_CSF_HOOKS *Hooks, MW_CSF **Out)
{
    MW_CSF *c;
    NTSTATUS st;

    *Out = NULL;
    if (Regs == NULL || RegsLength < MMIO_MIN || Hooks == NULL || Hooks->Completed == NULL)
        return STATUS_INVALID_PARAMETER;
    c = (MW_CSF *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), CSF_TAG);
    if (c == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    c->Hooks = *Hooks;
    c->Regs = (volatile UCHAR *)Regs;
    c->RegsLength = RegsLength;
    KeInitializeEvent(&c->JobEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&c->GpuEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&c->WorkEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&c->ProgressEvent, NotificationEvent, FALSE);
    KeInitializeSpinLock(&c->InLock);
    KeInitializeSpinLock(&c->TraceLock);
    KeInitializeEvent(&c->TraceEvent, SynchronizationEvent, FALSE);
    st = ExInitializeResourceLite(&c->Lock);
    if (!NT_SUCCESS(st)) {
        ExFreePoolWithTag(c, CSF_TAG);
        return st;
    }
    c->LockReady = TRUE;
    OsInit(c);
    *Out = c;
    return STATUS_SUCCESS;
}

/* The core: a DMA buffer's work is done, whether or not the ones before it
 * are (the fences are reported in order). */
static void Finished(u32 fence, u32 lane, u32 node)
{
    MwHx(MW_HX_FINISH, 0, node ? fence | MW_HX_DESKTOP_FENCE : fence, lane);
}

NTSTATUS MwCsfBoot(MW_CSF *c)
{
    OBJECT_ATTRIBUTES oa;
    HANDLE h;
    NTSTATUS st;
    int r, pr = 0;

    st = ReadFile(L"\\SystemRoot\\System32\\drivers\\mali_csffw.bin", &c->Fw, &c->FwSize);
    Log(c, L"CsfFirmwareOpen", (ULONG)st);
    if (!NT_SUCCESS(st)) {
        PlatMsg(c, "mali_csffw.bin (arch10.8) not found: copy it to C:\\Windows\\System32\\drivers");
        return st;
    }
    Log(c, L"CsfFirmwareSize", (ULONG)c->FwSize);

    OsLock(c);
    r = csf_wddm_init(&c->W, &c->Dev, &c->Os, c->Fw, c->FwSize);
    c->W.flush_mode = (c->Hooks.FlushMode & 1) ? CSF_WDDM_FLUSH_NO_SKIP : 0;
    c->W.isolate = c->Hooks.Isolate ? 1 : 0;
    c->W.fault_log = c->Hooks.FaultLog ? 1 : 0;
    /* G610Csg: the high-priority lane's group. Without it (no slot, no
     * memory) everything stays on the one group. */
    if (!r && c->Hooks.Csg >= 1)
        c->LanesResult = csf_wddm_set_lanes(&c->W, 2);
    c->W.preempt = c->Hooks.Csg == 2;
    c->W.finished = Finished;
    /* G610Csg 3: dxgkrnl has a node for the high group; its fences come
     * apart from node 0's. */
    if (!r && c->Hooks.Csg == 3 && c->Hooks.DesktopNode)
        c->NodesResult = csf_wddm_set_nodes(&c->W, 2);
    /* G610Vulkan. Not with G610Csg 2: its preemption hands back what is
     * not done, and a Vulkan group's work cannot be taken up again. */
    c->W.client_max = c->Hooks.ClientGroups && !c->W.preempt ? CSF_WDDM_CLIENTS : 0;
    /* G610ProcessAs: refused with G610Csg 2. Before the first device. */
    if (!r && c->Hooks.ProcessAs)
        pr = csf_wddm_set_process_as(&c->W);
    OsUnlock(c);
    c->HoldMaxUs = 0;           /* bringing the firmware up is no hitch */
    Log(c, L"CsfFlushMode", c->Hooks.FlushMode);
    Log(c, L"CsfIsolate", c->W.isolate);
    Log(c, L"CsfFaultLog", c->W.fault_log);
    Log(c, L"G610Csg", c->Hooks.Csg);
    Log(c, L"G610Vulkan", c->W.client_max != 0 ? 1 : 0);        /* in effect */
    if (c->Hooks.ProcessAs) {
        Log(c, L"G610ProcessAs", c->W.process_as);      /* in effect */
        Log(c, L"CsfProcessAsResult", (ULONG)pr);
    }
    if (c->Hooks.Csg >= 1)
        Log(c, L"CsfLanesResult", (ULONG)c->LanesResult);
    if (c->Hooks.Csg == 3) {
        Log(c, L"CsfNodesResult", (ULONG)c->NodesResult);
        Log(c, L"CsfNodes", c->W.nodes);
    }
    Log(c, L"CsfInitResult", (ULONG)r);
    if (r) {
        MwCsfQuiesce(c);
        return STATUS_DEVICE_HARDWARE_ERROR;
    }

    /* No registry writes on the worker from here on (Defer). Without the
     * writer they are written where they come from, as before. */
    Log(c, L"CsfTracerStart", (ULONG)TracerStart(c));

    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, Worker, c);
    if (!NT_SUCCESS(st)) {
        MwCsfQuiesce(c);
        return st;
    }
    st = ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&c->Worker, NULL);
    ZwClose(h);
    if (!NT_SUCCESS(st)) {
        /* It runs, and there is no handle to wait for it with: it is told to
         * stop and given time to (it holds nothing between rounds). */
        LARGE_INTEGER d;

        c->Worker = NULL;
        InterlockedExchange(&c->StopWorker, 1);
        KeSetEvent(&c->WorkEvent, IO_NO_INCREMENT, FALSE);
        d.QuadPart = -10LL * 1000 * 200;
        KeDelayExecutionThread(KernelMode, FALSE, &d);
        MwCsfQuiesce(c);
        return st;
    }
    Log(c, L"CsfUp", 1);
    return STATUS_SUCCESS;
}

/* No more interrupts from the GPU: before the ISR stops claiming them. */
void MwCsfQuiesce(MW_CSF *c)
{
    if (c == NULL)
        return;
    Wr(c, GPU_INT_MASK, 0);
    Wr(c, JOB_INT_MASK, 0);
    Wr(c, MMU_INT_MASK, 0);
    Wr(c, GPU_INT_CLEAR, 0xffffffffu);
    Wr(c, JOB_INT_CLEAR, 0xffffffffu);
    Wr(c, MMU_INT_CLEAR, 0xffffffffu);
}

void MwCsfHalt(MW_CSF *c)
{
    if (c == NULL)
        return;
    if (c->Worker != NULL) {
        InterlockedExchange(&c->StopWorker, 1);
        KeSetEvent(&c->WorkEvent, IO_NO_INCREMENT, FALSE);
        (void)KeWaitForSingleObject(c->Worker, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(c->Worker);
        c->Worker = NULL;
    }
    TracerStop(c);
    if (c->W.d != NULL) {
        MwCsfPublish(c);
        OsLock(c);
        csf_wddm_fini(&c->W);
        OsUnlock(c);
    }
    MwCsfQuiesce(c);
    Log(c, L"CsfUp", 0);
}

void MwCsfFree(MW_CSF *c)
{
    if (c != NULL)
        Free(c);
}

ULONG MwCsfGpuId(const MW_CSF *c)
{
    return c != NULL ? c->Dev.info.gpu_id : 0;
}

ULONG64 MwCsfShaderPresent(const MW_CSF *c)
{
    return c != NULL ? c->Dev.info.shader_present : 0;
}

NTSTATUS MwCsfSubmit(MW_CSF *c, ULONG Fence, const void *Owner, ULONG Prio, const void *Ctx, const void *Cmds,
                     ULONG Count)
{
    return MwCsfSubmitNode(c, 0, Fence, Owner, Prio, Ctx, Cmds, Count);
}

NTSTATUS MwCsfSubmitNode(MW_CSF *c, ULONG Node, ULONG Fence, const void *Owner, ULONG Prio, const void *Ctx,
                         const void *Cmds, ULONG Count)
{
    KIRQL irql;
    MW_CSF_IN *e;
    ULONG node = Node == MW_CSF_DESKTOP_NODE ? 1u : 0u;

    if (Count > MW_MAX_CSF_COMMANDS || (node && c->W.nodes < 2))
        return STATUS_INVALID_PARAMETER;
    if (InterlockedIncrement(&c->Busy) > IN_DEPTH) {
        InterlockedDecrement(&c->Busy);
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    }
    KeAcquireSpinLock(&c->InLock, &irql);
    if (!c->BusyOn) {
        c->BusyOn = TRUE;
        c->BusySince = MwCsfBusyNow();
    }
    e = &c->In[(c->InHead + c->InCount) % IN_DEPTH];
    e->Fence = Fence;
    e->Count = Count;
    e->Owner = Owner;
    e->Prio = Prio != 0 ? 1u : 0u;
    e->Node = node;
    e->Ctx = Ctx;
    InterlockedIncrement(&c->BusyNode[node]);
    if (Prio != 0)
        c->HighSubmits++;
    c->InTotal++;
    if (Count != 0)
        RtlCopyMemory(e->Cmds, Cmds, Count * sizeof(MW_CSF_COMMAND));
    c->InCount++;
    KeReleaseSpinLock(&c->InLock, irql);
    CallWorker(c);
    return STATUS_SUCCESS;
}

ULONG MwCsfPreempt(MW_CSF *c)
{
    KIRQL irql;
    ULONG serial;

    KeAcquireSpinLock(&c->InLock, &irql);
    c->PreemptAt = c->InTotal;
    serial = ++c->PreemptSerial;
    KeReleaseSpinLock(&c->InLock, irql);
    KeSetEvent(&c->WorkEvent, IO_NO_INCREMENT, FALSE);
    return serial;
}

void MwCsfContextGone(MW_CSF *c, const void *Ctx)
{
    if (c == NULL || !c->LockReady)
        return;
    LockFor(c, MW_HXO_GONE);
    csf_wddm_context_gone(&c->W, Ctx);
    OsUnlock(c);
}

ULONG MwCsfBusy(MW_CSF *c)
{
    return c != NULL && c->Busy > 0 ? (ULONG)c->Busy : 0;
}

ULONG MwCsfBusyNode(MW_CSF *c, ULONG Node)
{
    LONG b;

    if (c == NULL)
        return 0;
    b = c->BusyNode[Node == MW_CSF_DESKTOP_NODE ? 1 : 0];
    return b > 0 ? (ULONG)b : 0;
}

void MwCsfGroupRendered(MW_CSF *c, const void *Owner, ULONG Handle, ULONG Streams)
{
    if (c != NULL)
        csf_wddm_client_rendered(&c->W, Owner, Handle, Streams);
}

ULONG MwCsfGroupQueues(const MW_CSF *c, const void *Owner, ULONG Handle)
{
    return c != NULL ? csf_wddm_client_queues(&c->W, Owner, Handle) : 0;
}

NTSTATUS MwCsfMap(MW_CSF *c, ULONG64 Va, const PFN_NUMBER *Pfn, ULONG Pages, BOOLEAN Uncached)
{
    u64 *pa;
    int r;

    if (Pages == 0)
        return STATUS_INVALID_PARAMETER;
    pa = (u64 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)Pages * sizeof(u64), CSF_TAG);
    if (pa == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    for (ULONG i = 0; i < Pages; i++)
        pa[i] = (u64)Pfn[i] << PAGE_SHIFT;
    LockFor(c, MW_HXO_MAP);
    /* read, write, execute, and GPU-cached unless asked not to */
    r = csf_wddm_map(&c->W, Va, pa, Pages, Uncached ? CSF_BIND_MAP_UNCACHED : 0);
    if (c->Hooks.FlushMode & 4)
        (void)csf_gpu_flush(&c->Dev);
    OsUnlock(c);
    ExFreePoolWithTag(pa, CSF_TAG);
    if (r == -MK_ENOMEM)
        return STATUS_INSUFFICIENT_RESOURCES;
    return r ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
}

void MwCsfUnmap(MW_CSF *c, ULONG64 Va)
{
    LockFor(c, MW_HXO_UNMAP);
    csf_wddm_unmap(&c->W, Va);
    if (c->Hooks.FlushMode & 4)
        (void)csf_gpu_flush(&c->Dev);
    OsUnlock(c);
}

static NTSTATUS SpaceStatus(int r)
{
    if (r == 0)
        return STATUS_SUCCESS;
    return r == -MK_ENOMEM ? STATUS_NO_MEMORY : STATUS_INVALID_PARAMETER;
}

BOOLEAN MwCsfProcessAs(const MW_CSF *c)
{
    return (BOOLEAN)(c != NULL && c->W.process_as);
}

NTSTATUS MwCsfJoin(MW_CSF *c, const void *Owner, ULONG Pid)
{
    int r;

    if (c == NULL || !c->W.process_as)
        return STATUS_SUCCESS;
    LockFor(c, MW_HXO_SPACE);
    r = csf_wddm_join(&c->W, Owner, (const void *)(ULONG_PTR)Pid);
    OsUnlock(c);
    return SpaceStatus(r);
}

NTSTATUS MwCsfOpen(MW_CSF *c, const void *Owner, ULONG64 Va)
{
    int r;

    if (c == NULL || !c->W.process_as)
        return STATUS_SUCCESS;
    LockFor(c, MW_HXO_SPACE);
    r = csf_wddm_open(&c->W, Owner, Va);
    OsUnlock(c);
    return SpaceStatus(r);
}

void MwCsfClose(MW_CSF *c, const void *Owner, ULONG64 Va)
{
    if (c == NULL || !c->W.process_as)
        return;
    LockFor(c, MW_HXO_SPACE);
    csf_wddm_close(&c->W, Owner, Va);
    OsUnlock(c);
}

void MwCsfForget(MW_CSF *c, ULONG64 Va)
{
    if (c == NULL || !c->W.process_as)
        return;
    LockFor(c, MW_HXO_SPACE);
    csf_wddm_forget(&c->W, Va);
    OsUnlock(c);
}

ULONG MwCsfReset(MW_CSF *c)
{
    KIRQL irql;
    ULONG gen;
    int r;

    LockFor(c, MW_HXO_RESET);
    KeAcquireSpinLock(&c->InLock, &irql);
    c->InCount = 0;
    c->InHead = 0;
    c->InTaken = c->InTotal;
    InterlockedExchange(&c->Busy, 0);
    InterlockedExchange(&c->BusyNode[0], 0);
    InterlockedExchange(&c->BusyNode[1], 0);
    BusyClose(c);
    KeReleaseSpinLock(&c->InLock, irql);
    r = csf_wddm_reset(&c->W);
    gen = c->W.reset_gen;
    OsUnlock(c);
    Log(c, L"CsfResetResult", (ULONG)r);
    MwCsfPublish(c);
    return gen;
}

NTSTATUS MwCsfResetEngine(MW_CSF *c, ULONG *AbortedFence)
{
    KIRQL irql;
    u32 aborted = 0;
    int r;

    LockFor(c, MW_HXO_RESET);
    KeAcquireSpinLock(&c->InLock, &irql);
    c->InCount = 0;
    c->InHead = 0;
    c->InTaken = c->InTotal;
    InterlockedExchange(&c->Busy, 0);
    InterlockedExchange(&c->BusyNode[0], 0);
    InterlockedExchange(&c->BusyNode[1], 0);
    BusyClose(c);
    KeReleaseSpinLock(&c->InLock, irql);
    r = csf_wddm_reset_engine(&c->W, &aborted);
    OsUnlock(c);
    *AbortedFence = aborted;
    Log(c, L"CsfEngineResetResult", (ULONG)r);
    Log(c, L"CsfEngineResetAborted", aborted);
    MwCsfPublish(c);
    return r == 0 ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

NTSTATUS MwCsfResetEngineNode(MW_CSF *c, ULONG Node, ULONG *AbortedFence)
{
    ULONG node = Node == MW_CSF_DESKTOP_NODE ? 1u : 0u, i, n = 0, dropped = 0, head;
    KIRQL irql;
    u32 aborted = 0, before;
    int r;

    if (c->W.nodes < 2)
        return MwCsfResetEngine(c, AbortedFence);
    LockFor(c, MW_HXO_RESET);
    /* That node's buffers the worker has not taken go; the other node's
     * stay, in their order. */
    KeAcquireSpinLock(&c->InLock, &irql);
    head = c->InHead;
    for (i = 0; i < c->InCount; i++) {
        MW_CSF_IN *e = &c->In[(head + i) % IN_DEPTH];

        if (e->Node == node) {
            dropped++;
            continue;
        }
        if (n != i)
            c->In[(head + n) % IN_DEPTH] = *e;
        n++;
    }
    c->InCount = n;
    c->InTaken += dropped;
    KeReleaseSpinLock(&c->InLock, irql);
    before = csf_wddm_busy_node(&c->W, node);
    /* Where that node's unfinished buffers were (G610Csg 3, the board's
     * resets of the desktop node with nothing of it on the GPU): not yet
     * taken by the worker, on the groups' queues, or refused. */
    Log(c, node ? L"CsfResetInQueuedDesktop" : L"CsfResetInQueued", dropped);
    Log(c, node ? L"CsfResetQueuedDesktop" : L"CsfResetQueued", before);
    Log(c, L"CsfInRefusedDesktop", c->InRefusedDesktop);
    r = csf_wddm_reset_engine_node(&c->W, node, &aborted);
    if (r == 0) {
        dropped += before - csf_wddm_busy_node(&c->W, node);
        InterlockedExchange(&c->BusyNode[node], 0);
        InterlockedAdd(&c->Busy, -(LONG)dropped);
        if (c->Busy < 0)
            InterlockedExchange(&c->Busy, 0);
    }
    OsUnlock(c);
    *AbortedFence = aborted;
    Log(c, node ? L"CsfEngineResetResultDesktop" : L"CsfEngineResetResult", (ULONG)r);
    Log(c, node ? L"CsfEngineResetAbortedDesktop" : L"CsfEngineResetAborted", aborted);
    MwCsfPublish(c);
    return r == 0 ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

BOOLEAN MwCsfIsolate(const MW_CSF *c)
{
    return c != NULL && c->W.isolate != 0;
}

NTSTATUS MwCsfEscape(MW_CSF *c, const void *Owner, void *Data, ULONG Size)
{
    MW_ESCAPE_CSF_DATA *d = (MW_ESCAPE_CSF_DATA *)Data;

    if (Size < sizeof(*d))
        return STATUS_INVALID_PARAMETER;
    d->GpuId = c->Dev.info.gpu_id;
    /* The device's own generation: with CsfIsolate a reset another device
     * caused leaves it where it was. */
    d->ResetGen = csf_wddm_gen(&c->W, Owner);
    d->State = ((c->W.state & CSF_WDDM_UP) ? MW_CSF_STATE_UP : 0) |
               ((c->W.state & CSF_WDDM_HUNG) ? MW_CSF_STATE_HUNG : 0) |
               (c->W.client_max != 0 ? MW_CSF_STATE_GROUPS : 0) |
               (csf_wddm_client_lost(&c->W, Owner) ? MW_CSF_STATE_LOST : 0);
    switch (d->Op) {
    case MW_CSF_OP_INFO:
        d->Result = 0;
        return STATUS_SUCCESS;
    case MW_CSF_OP_DRM:
        if (d->Size > Size - sizeof(*d))
            return STATUS_INVALID_PARAMETER;
        LockFor(c, MW_HXO_DRM | (d->Nr & 0x7F));
        d->Result = csf_wddm_drm(&c->W, Owner, d->Nr, (u8 *)(d + 1), d->Size);
        OsUnlock(c);
        return STATUS_SUCCESS;
    case MW_CSF_OP_GROUP: {
        MW_CSF_GROUP_DATA *g = (MW_CSF_GROUP_DATA *)(d + 1);
        struct csf_wddm_client cl;

        if (d->Size < sizeof(*g) || d->Size > Size - sizeof(*d))
            return STATUS_INVALID_PARAMETER;
        RtlZeroMemory(g, sizeof(*g));
        OsLock(c);
        d->Result = csf_wddm_client_count(&c->W, Owner, d->Nr, &cl);
        OsUnlock(c);
        if (d->Result == 0) {
            g->Ran = cl.ran;
            g->Dropped = cl.dropped;
            g->Ended = cl.ended;
            g->Rendered = cl.rendered;
        }
        return STATUS_SUCCESS;
    }
    case MW_CSF_OP_HANG:
        /* maliwddm checked CsfHangTest. */
        OsLock(c);
        d->Result = csf_wddm_hang(&c->W);
        if (d->Result == 0)
            c->W.hang_owner = Owner;    /* the device the reset blames */
        OsUnlock(c);
        Log(c, L"CsfHangTestResult", (ULONG)d->Result);
        return STATUS_SUCCESS;
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

void MwCsfOwnerGone(MW_CSF *c, const void *Owner)
{
    KIRQL irql;

    if (c == NULL)
        return;
    LockFor(c, MW_HXO_GONE);
    /* Its buffers the worker has not taken run nothing: the memory they
     * name goes, and the next device may get this one's address and be
     * another process's. Their fences still complete. */
    KeAcquireSpinLock(&c->InLock, &irql);
    for (ULONG i = 0; i < c->InCount; i++) {
        MW_CSF_IN *e = &c->In[(c->InHead + i) % IN_DEPTH];

        if (e->Owner == Owner) {
            e->Owner = NULL;
            e->Count = 0;
        }
    }
    KeReleaseSpinLock(&c->InLock, irql);
    csf_wddm_owner_gone(&c->W, Owner);
    OsUnlock(c);
}

void MwCsfPublish(MW_CSF *c)
{
    if (WriteNow(c)) {
        PublishNow(c);
        return;
    }
    InterlockedExchange(&c->WantPublish, 1);
    KeSetEvent(&c->TraceEvent, IO_NO_INCREMENT, FALSE);
}

static ULONG Sat32(u64 v)
{
    return v > 0xffffffffull ? 0xffffffffu : (ULONG)v;
}

static void FlLog(MW_CSF *c, ULONG Index, PCWSTR Field, ULONG Value)
{
    WCHAR name[TRACE_NAME] = L"CsfFl00_";
    ULONG n = 8;

    name[5] = (WCHAR)(L'0' + Index / 10 % 10);
    name[6] = (WCHAR)(L'0' + Index % 10);
    while (*Field != 0 && n < TRACE_NAME - 1)
        name[n++] = *Field++;
    name[n] = 0;
    Log(c, name, Value);
}

static void FlLogRec(MW_CSF *c, ULONG i, const MW_CSF_FL *r)
{
    FlLog(c, i, L"Addr", (ULONG)r->F.addr);
    FlLog(c, i, L"AddrHi", (ULONG)(r->F.addr >> 32));
    FlLog(c, i, L"Status", r->F.status);
    FlLog(c, i, L"Kind", r->Kind);
    FlLog(c, i, L"Va", (ULONG)(r->A.Va != 0 ? r->A.Va : r->F.va));
    FlLog(c, i, L"Pages", r->A.Va != 0 ? r->A.Pages : Sat32(r->F.pages));
    FlLog(c, i, L"Flags", r->A.Flags);
    FlLog(c, i, L"WH", r->A.Width << 16 | (r->A.Height & 0xffff));
    FlLog(c, i, L"Maps", r->A.Maps);
    FlLog(c, i, L"Pid", r->A.Pid);
    FlLog(c, i, L"RunPid", r->RunPid);
    FlLog(c, i, L"Lanes", r->F.lanes << 8 | r->F.lane);
    FlLog(c, i, L"AgeUs", Sat32(r->F.age_us));
    FlLog(c, i, L"Pte", (ULONG)r->F.pte);
    FlLog(c, i, L"PteHi", (ULONG)(r->F.pte >> 32));
    FlLog(c, i, L"Past", r->A.Past != 0 ? r->A.Past : Sat32(r->F.past));
    FlLog(c, i, L"Stream", (ULONG)r->F.stream);
    FlLog(c, i, L"InStream", r->F.in_stream);
    FlLog(c, i, L"AtMs", Sat32(r->F.at_us / 1000));
}

/* The fault log's part of the live trace: the counts every time, each kept
 * fault once (four a round: each value is a registry write), the last one
 * as index 99. */
static void FlPublish(MW_CSF *c)
{
    static const PCWSTR kinds[FL_KINDS] = {
        L"CsfFl_Kind0", L"CsfFl_Mapped", L"CsfFl_Evicted", L"CsfFl_Destroyed", L"CsfFl_Never",
        L"CsfFl_EvictedOld", L"CsfFl_PastEnd", L"CsfFl_Free", L"CsfFl_Outside",
    };
    const struct csf_wddm *w = &c->W;
    ULONG i, kept = (ULONG)c->FlKept;

    Log(c, L"CsfFl_N", w->fault_n);
    if (w->fault_n == 0)
        return;
    for (i = 1; i < FL_KINDS; i++)
        Log(c, kinds[i], c->FlKind[i]);
    Log(c, L"CsfFl_Atomic", w->fault_access[0]);
    Log(c, L"CsfFl_Exec", w->fault_access[1]);
    Log(c, L"CsfFl_Read", w->fault_access[2]);
    Log(c, L"CsfFl_Write", w->fault_access[3]);
    Log(c, L"CsfFl_Tmu", c->FlTmu);
    Log(c, L"CsfFl_ListMax", c->FlListMax);
    for (i = 0; i < FL_PIDS; i++) {
        if (c->FlPid[i].N == 0)
            continue;
        FlLog(c, i, L"ByPid", c->FlPid[i].Pid);
        FlLog(c, i, L"ByPidN", c->FlPid[i].N);
    }
    for (i = 0; i < 4 && c->FlLogged < kept; i++, c->FlLogged++)
        FlLogRec(c, c->FlLogged, &c->Fl[c->FlLogged]);
    if (w->fault_n > FL_RECS) {
        MW_CSF_FL last = c->FlLast;     /* the worker may be writing it: a trace, not a proof */

        FlLogRec(c, 99, &last);
    }
}

static void PublishNow(MW_CSF *c)
{
    const struct csf_wddm *w = &c->W;
    const struct csf_dev *d = &c->Dev;

    if (c->Hooks.FaultLog)
        FlPublish(c);

    Log(c, L"CsfState", w->state);
    Log(c, L"CsfResetGen", w->reset_gen);
    Log(c, L"CsfResetsGroup", w->resets_group);
    Log(c, L"CsfResetsFull", w->resets_full);
    Log(c, L"CsfResetFailures", w->reset_failures);
    Log(c, L"CsfSubmits", w->submits);
    Log(c, L"CsfJobs", w->jobs);
    Log(c, L"CsfCompletions", w->completions);
    Log(c, L"CsfRefused", w->refused);
    Log(c, L"CsfHungSeen", w->hung_seen);
    Log(c, L"CsfMaps", w->nmaps);
    Log(c, L"CsfLastSubmitted", w->last_submitted);
    Log(c, L"CsfLastCompleted", w->last_completed);
    Log(c, L"CsfJobsDone", d->jobs_done);
    Log(c, L"CsfJobsFailed", d->jobs_failed);
    Log(c, L"CsfJobsTimedOut", d->jobs_timed_out);
    Log(c, L"CsfCsFaults", d->cs_faults);
    Log(c, L"CsfCsFatals", d->cs_fatals);
    Log(c, L"CsfMmuFaults", d->mmu_faults);
    if (d->mmu_faults != 0) {
        /* the last one: whose (0 without G610ProcessAs) and where */
        Log(c, L"CsfMmuFaultPid", (ULONG)d->last_mmu_tag);
        Log(c, L"CsfMmuFaultStatus", d->last_mmu_status);
        Log(c, L"CsfMmuFaultAddress", (ULONG)d->last_mmu_addr);
        Log(c, L"CsfMmuFaultAddressHi", (ULONG)(d->last_mmu_addr >> 32));
    }
    Log(c, L"CsfMmuCmdFailures", d->mmu_failures);
    Log(c, L"CsfOomEvents", d->oom_events);
    Log(c, L"CsfIrqs", (ULONG)c->Irqs);
    Log(c, L"CsfBadCommands", c->BadCommands);
    Log(c, L"CsfInRefused", c->InRefused);
    if (w->nodes > 1)
        Log(c, L"CsfInRefusedDesktop", c->InRefusedDesktop);
    Log(c, L"CsfStale", w->stale);
    Log(c, L"CsfRecoveries", w->recoveries);
    Log(c, L"CsfResetsEngine", w->resets_engine);
    Log(c, L"CsfIsolated", w->isolated);
    Log(c, L"CsfReplayed", w->replayed);
    Log(c, L"CsfSuspendOomWaits", d->suspend_oom_waits);
    if (w->client_max != 0) {
        Log(c, L"CsfClientGroups", w->clients_made);
        Log(c, L"CsfClientRefused", w->clients_refused);
        Log(c, L"CsfClientJobs", w->client_jobs);
        Log(c, L"CsfClientDropped", w->client_dropped);
        Log(c, L"CsfClientsLost", w->clients_lost);
    }
    if (w->process_as) {
        Log(c, L"CsfSpaces", w->nspaces);
        Log(c, L"CsfSpaceSwitches", w->space_switches);
        Log(c, L"CsfSpaceEvicts", w->space_evicts);
        Log(c, L"CsfSpaceNoOwner", w->space_no_owner);
        Log(c, L"CsfSpaceRefused", w->space_refused);
        Log(c, L"CsfSpaceReboots", w->space_reboots);
    }
    Log(c, L"CsfOomGrown", d->oom_grown);
    Log(c, L"CsfOomRefused", d->oom_refused);
    Log(c, L"CsfWorkMaxMs", c->WorkMaxMs);
    Log(c, L"CsfWakeMaxUs", c->WakeMaxUs);
    /* docs/PERF.md, "The longest since the start". */
    Log(c, L"CsfRoundMaxUs", c->RoundMaxUs);
    Log(c, L"CsfRoundMaxStep", c->RoundMaxStep);
    Log(c, L"CsfRoundMaxStepUs", c->RoundMaxStepUs);
    Log(c, L"CsfRoundMaxWaitUs", c->RoundMaxWaitUs);
    Log(c, L"CsfHoldMaxUs", c->HoldMaxUs);
    Log(c, L"CsfHoldMaxOp", c->HoldMaxOp);
    Log(c, L"CsfHoldMaxPid", c->HoldMaxPid);
    Log(c, L"CsfHoldMaxPart", c->HoldMaxPart);
    Log(c, L"CsfHoldMaxPartUs", c->HoldMaxPartUs);
    Log(c, L"CsfDoorbellRetries", d->doorbell_retries);
    Log(c, L"CsfTraceDropped", c->TraceDropped);
    Log(c, L"CsfLanes", w->lanes);
    Log(c, L"CsfPrioRotations", d->prio_rotations);
    if (w->nodes > 1) {
        Log(c, L"CsfNodes", w->nodes);
        Log(c, L"CsfDesktopSubmitted", w->node_submitted[1]);
        Log(c, L"CsfDesktopCompleted", w->node_completed[1]);
        Log(c, L"CsfDesktopBusy", (ULONG)c->BusyNode[1]);
    }
    Log(c, L"CsfHighSubmits", c->HighSubmits);
    Log(c, L"CsfLaneJobsHigh", w->lane_jobs[CSF_WDDM_LANE_HIGH]);
    if (w->preempt) {
        Log(c, L"CsfPreempts", w->preempts);
        Log(c, L"CsfPreemptHandedBack", w->preempt_handed_back);
        Log(c, L"CsfPreemptResubmits", w->preempt_resubmits);
        Log(c, L"CsfPreemptOrphans", w->preempt_orphans);
        Log(c, L"CsfPreemptSuspends", w->preempt_suspends);
        Log(c, L"CsfPreemptSuspendFails", w->preempt_suspend_fails);
        Log(c, L"CsfPreemptResumes", w->preempt_resumes);
        Log(c, L"CsfPreemptMaxUs", w->preempt_max_us);
        Log(c, L"CsfPreemptAtIdle", c->PreemptAtIdle);
        Log(c, L"CsfPreemptGiveUpTimeout", w->preempt_giveup[CSF_WDDM_GIVEUP_TIMEOUT]);
        Log(c, L"CsfPreemptGiveUpMismatch", w->preempt_giveup[CSF_WDDM_GIVEUP_MISMATCH]);
        Log(c, L"CsfPreemptGiveUpGone", w->preempt_giveup[CSF_WDDM_GIVEUP_GONE]);
        Log(c, L"CsfPreemptGiveUpOverflow", w->preempt_giveup[CSF_WDDM_GIVEUP_OVERFLOW]);
        Log(c, L"CsfPreemptExpiredDone", w->preempt_expired_done);
        Log(c, L"CsfPreemptDropped", w->preempt_dropped);
        Log(c, L"CsfPreemptLaneEnds", w->preempt_lane_ends);
        Log(c, L"CsfPreemptJobless", w->preempt_jobless);
        Log(c, L"CsfPreemptResubmitMaxUs", w->preempt_resubmit_max_us);
        Log(c, L"CsfPreemptParked", w->npre);
    }
}

/* The groups with work, for the same text: g slot:priority:state, then for
 * each queue done/submitted, what the stream waits for (CS_STATUS_WAIT),
 * its scoreboards, why it is blocked and where it stands. That status is
 * the firmware's of when it was last asked: after CSF_SLOW_JOB_US, so
 * before dxgkrnl's two seconds. Not if somebody has the lock: this may be
 * the way to a bugcheck. */
void MwCsfDescribeGroups(MW_CSF *c, PCHAR Buf, SIZE_T Size)
{
    size_t used = 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !c->LockReady)
        return;
    KeEnterCriticalRegion();
    if (ExAcquireResourceExclusiveLite(&c->Lock, FALSE)) {
        for (u32 i = 0; i < c->Dev.csg_count; i++) {
            const struct csf_slot *s = &c->Dev.slots[i];
            const struct csf_group *g = s->g;

            if (g == NULL || (g->state == 0 && !csf_group_busy(g)))
                continue;
            if (!NT_SUCCESS(RtlStringCbLengthA(Buf, Size, &used)) || used + 1 >= Size)
                break;
            (void)RtlStringCbPrintfA(Buf + used, Size - used, " | g%u:%u:%x", i, s->prio, g->state);
            for (u32 q = 0; q < g->nqueues; q++) {
                const struct csf_queue *qu = g->queues[q];
                volatile const u32 *out = s->cs_out[q];

                if (!NT_SUCCESS(RtlStringCbLengthA(Buf, Size, &used)) || used + 1 >= Size)
                    break;
                (void)RtlStringCbPrintfA(Buf + used, Size - used, " q%u %llu/%llu w%x sb%x b%x @%x%08x", q,
                                         (ULONG64)qu->completed, (ULONG64)qu->submitted,
                                         out[CS_OUT_STATUS_WAIT], out[CS_OUT_STATUS_SCOREBOARDS],
                                         out[CS_OUT_STATUS_BLOCKED_REASON], out[CS_OUT_STATUS_CMD_PTR + 1],
                                         out[CS_OUT_STATUS_CMD_PTR]);
            }
        }
        ExReleaseResourceLite(&c->Lock);
    }
    KeLeaveCriticalRegion();
}

void MwCsfDescribe(MW_CSF *c, PCHAR Buf, SIZE_T Size)
{
    (void)RtlStringCbPrintfA(Buf, Size,
                             "maliwddm csf: state 0x%x submitted %u completed %u busy %ld jobs %u done %u "
                             "failed %u timedout %u csfault %u mmufault %u resets %u/%u irqs %ld "
                             "hung %u fault 0x%x@0x%llx fatal %u 0x%x@0x%llx "
                             "nodes %u desktop %u/%u busy %ld/%ld "
                             "mmu pid %u 0x%x@0x%llx",
                             c->W.state, c->W.last_submitted, c->W.last_completed, c->Busy, c->W.jobs,
                             c->Dev.jobs_done, c->Dev.jobs_failed, c->Dev.jobs_timed_out, c->Dev.cs_faults,
                             c->Dev.mmu_faults, c->W.resets_group, c->W.resets_full, c->Irqs, c->W.hung_seen,
                             c->Dev.last_cs_fault, (ULONG64)c->Dev.last_cs_fault_info, c->Dev.cs_fatals,
                             c->Dev.last_cs_fatal, (ULONG64)c->Dev.last_cs_fatal_info,
                             c->W.nodes, c->W.node_submitted[1], c->W.node_completed[1], c->BusyNode[0],
                             c->BusyNode[1], (ULONG)c->Dev.last_mmu_tag, c->Dev.last_mmu_status,
                             (ULONG64)c->Dev.last_mmu_addr);
}
