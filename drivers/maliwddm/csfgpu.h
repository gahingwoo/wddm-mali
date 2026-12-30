/* SPDX-License-Identifier: GPL-2.0 */
/*
 * maliwddm on the Mali-G610 (CSF, the RK3588's; milestone M4,
 * docs/G610-M4.md): the WDK side of the CSF backend. csfgpu.c includes the
 * malicsf core (whose register names clash with ../common/maligpu.h), so
 * the rest of maliwddm sees only this header: plain WDK types and an
 * opaque MW_CSF.
 *
 * IRQLs: MwCsfIsr at the device's DIRQL; MwCsfDpc and MwCsfSubmit at
 * DISPATCH_LEVEL (DxgkDdiSubmitCommand's); everything else at PASSIVE_LEVEL
 * (MwCsfMap/Unmap also under a fast mutex, APC_LEVEL). A worker thread runs
 * the core: submissions, interrupts, completions; it calls the hooks at
 * PASSIVE_LEVEL.
 */
#pragma once
#include <ntddk.h>

typedef struct _MW_CSF MW_CSF;

/* adapter.c: the setting KdPrint, for the core's DbgPrints too. */
extern volatile LONG MwKdPrintOn;

/* G610Csg 3's node ordinal (wddm2.h MW_DESKTOP_NODE; 1 is the copy node). */
#define MW_CSF_DESKTOP_NODE     2u

/* CsfFaultLog: what the adapter knows of an MMU fault's address
 * (MW_CSF_HOOKS.FaultAlloc, docs/dev/G610-FAULTS.md). */
typedef struct _MW_CSF_FAULT_ALLOC {
    ULONG64 Va;         /* the live allocation that holds the address; 0: none does */
    ULONG Pages, Flags; /* its size and MW_ALLOC_* */
    ULONG Maps;         /* how often VidMm has made it resident */
    ULONG Mapped;       /* 1: resident now, by the adapter's books */
    ULONG Pid;          /* the process that created it, 0 not known */
    ULONG Width, Height;
    ULONG Past;         /* in none: 1 + bytes past the end of the nearest live one below, if
                         * within 16 pages; else 0 */
    ULONG ListMax;      /* the most allocation-list entries of any render so far */
    ULONG ListSize;     /* and how many a list holds */
} MW_CSF_FAULT_ALLOC;

typedef struct _MW_CSF_HOOKS {
    void *Owner;
    /* A value for the device's registry trace. */
    void (*Log)(void *Owner, PCWSTR Name, ULONG Value);
    /* Around many Log calls of one thread: one hive flush for all. */
    LONG (*LogBegin)(void);
    void (*LogEnd)(void *Owner, LONG Token);
    /* Every submission of node Node (0, or MW_CSF_DESKTOP_NODE with G610Csg 3)
     * up to Fence is done (in order). */
    void (*Completed)(void *Owner, ULONG Node, ULONG Fence);
    /* A node has nothing left on the GPU (MwCsfBusyNode): a preemption
     * request on it may be answered. */
    void (*Idle)(void *Owner);
    /* Every 5 s from the worker: the owner's own live trace (may be NULL). */
    void (*Publish)(void *Owner);
    /* G610Csg 2: the preemption request MwCsfPreempt returned Serial for
     * is done. What was not complete has been handed back (Completed came
     * first for the rest); DMA_PREEMPTED may go out. */
    void (*Preempted)(void *Owner, ULONG Serial);
    /* 1 (the setting CsfRecover): a group the GPU ended by itself (a CS
     * fatal error, an MMU fault) is replaced by the worker at once and every
     * fence queued completes, instead of waiting for dxgkrnl's TDR. 0: the
     * fences wait for the TDR, as before. */
    ULONG Recover;
    /* The setting CsfFlushMode (A/B of the GPU's cache maintenance):
     * bit 0 every job's start flush is made (never skipped by flush ID);
     * bit 1 a full L2 and LSC clean and invalidate before every DMA buffer;
     * bit 2 the same after every aperture map and unmap. */
    ULONG FlushMode;
    /* The setting G610Vulkan, in effect: 1 lets a process make groups of its own with
     * several queues (MW_CSF_STATE_GROUPS, docs/VULKAN.md). Not in effect
     * with Csg 2. */
    ULONG ClientGroups;
    /* The setting G610ProcessAs (docs/GPU-PROCESS-AS.md): 1, an address
     * space per process, holding only the allocations it opened (MwCsfJoin,
     * MwCsfOpen). Implies Isolate; not in effect with Csg 2. */
    ULONG ProcessAs;
    /* The setting CsfIsolate (docs/SETTINGS.md): 1, a fault or a hang ends
     * the group, and only the device whose job was running starts its
     * contexts again (its own ResetGen); ResetEngine keeps the firmware
     * (MwCsfResetEngine). 0: every reset is everyone's, as before. */
    ULONG Isolate;
    /* The setting G610Csg: 0 one CSG for every context (M4); 1 a second
     * one at a higher CSG priority for the high-priority contexts (dwm);
     * 2 that, and preemption by CSG SUSPEND (failed on the board,
     * 2026-12-22: docs/G610-M4.md; not for use). */
    ULONG Csg;
    /* G610Csg 3 and dxgkrnl was told of the desktop node (MwNodeCount 3):
     * node 2's submissions complete on their own, the high group's. */
    ULONG DesktopNode;
    /* The setting CsfWorkerPrio: the worker thread's priority. */
    ULONG WorkerPrio;
    /* Every round of the worker, under the core's lock (never during a
     * reset, the MCU's boot, or a CSG suspend or resume: those are made
     * under the same lock and wait for their ack inside it), PASSIVE_LEVEL;
     * may be NULL. The RK3588's clock governor (r88dvfs.c) rate-limits
     * itself. */
    void (*Tick)(void *Owner, ULONG64 BusyTime);
    /* The setting CsfFaultLog (default 0): 1, every MMU fault's address is
     * looked up in what is and was mapped and in the adapter's allocations
     * (FaultAlloc; under the core's lock, PASSIVE_LEVEL, may be NULL), and
     * the trace gets CsfFl_* (docs/dev/G610-FAULTS.md). */
    ULONG FaultLog;
    void (*FaultAlloc)(void *Owner, ULONG64 Addr, MW_CSF_FAULT_ALLOC *Out);
} MW_CSF_HOOKS;

/* The object, touching no hardware. Regs is the GPU's register block,
 * mapped by the caller (2 MiB: doorbells and the LATEST_FLUSH_ID page
 * included). The caller publishes it for its ISR before MwCsfBoot: the MCU
 * raises interrupts while it boots, and a level interrupt nobody claims
 * would never stop. */
NTSTATUS MwCsfCreate(volatile ULONG *Regs, SIZE_T RegsLength, const MW_CSF_HOOKS *Hooks, MW_CSF **Out);
/* The firmware file, the bring-up (MCU boot, the group) and the worker. On
 * failure the GPU's interrupts are masked and nothing runs; MwCsfHalt and
 * MwCsfFree still end the object. */
NTSTATUS MwCsfBoot(MW_CSF *C);
/* Mask and clear the GPU's interrupts: before the ISR stops claiming them. */
void MwCsfQuiesce(MW_CSF *C);
/* The worker and the trace writer end and the MCU stops. The object stays:
 * whoever is in one of the calls below, or waits for its lock, finds
 * nothing to do. */
void MwCsfHalt(MW_CSF *C);
/* The memory: once nobody can be in here any more (adapter.c CsfDetach). */
void MwCsfFree(MW_CSF *C);

ULONG MwCsfGpuId(const MW_CSF *C);
ULONG64 MwCsfShaderPresent(const MW_CSF *C);

/* All three interrupt lines: TRUE if any was the GPU's. */
BOOLEAN MwCsfIsr(MW_CSF *C);
void MwCsfDpc(MW_CSF *C);

/* One DMA buffer: Cmds are MW_CSF_COMMANDs (maliwddm_abi.h), Count of them,
 * 0 for a buffer with no GPU work. Queued for the worker, in order. Owner is
 * the WDDM device it came from (NULL for paging): the escape's Owner. Prio
 * 1: from a high-priority context (dwm), for the high CSG with G610Csg; Ctx
 * the WDDM context (NULL for paging), for a resubmission after a
 * preemption. */
NTSTATUS MwCsfSubmit(MW_CSF *C, ULONG Fence, const void *Owner, ULONG Prio, const void *Ctx, const void *Cmds,
                     ULONG Count);
/* The same on a node: 0, or MW_CSF_DESKTOP_NODE (G610Csg 3, DesktopNode). */
NTSTATUS MwCsfSubmitNode(MW_CSF *C, ULONG Node, ULONG Fence, const void *Owner, ULONG Prio, const void *Ctx,
                         const void *Cmds, ULONG Count);
/* G610Csg 2: dxgkrnl's preemption request (DxgkDdiPreemptCommand, at most
 * DISPATCH_LEVEL), at the end of what was submitted so far. The worker
 * suspends the busy groups, hands back every submission not done, and
 * calls Hooks.Preempted with the serial returned here. A buffer handed
 * back that comes again from the same context (Ctx) with the same commands
 * goes on where it stopped. */
ULONG MwCsfPreempt(MW_CSF *C);
/* The WDDM context is gone (DestroyContext, PASSIVE_LEVEL). */
void MwCsfContextGone(MW_CSF *C, const void *Ctx);
ULONG MwCsfBusy(MW_CSF *C);
/* Submissions of one node (0 or MW_CSF_DESKTOP_NODE) not done; any IRQL. */
ULONG MwCsfBusyNode(MW_CSF *C, ULONG Node);
/* The time work was queued or running since the start, in 100 ns units
 * (interrupt time); any IRQL up to DISPATCH_LEVEL. */
ULONG64 MwCsfBusyTime(MW_CSF *C);
/* The time now in the same clock and unit (KeQueryInterruptTimePrecise). */
ULONG64 MwCsfBusyNow(void);

/* The write probe (MW_CSF_OP_PROBE): Pte, RecPa and the job that stores
 * Value at Va; returns when it ran (Done) or after 500 ms, the GPU's caches
 * cleaned. PASSIVE_LEVEL. */
typedef struct _MW_CSF_PROBE_OUT {
    ULONG64 Pte, RecPa;
    ULONG Control, Done;
    LONG Result;
} MW_CSF_PROBE_OUT;
void MwCsfProbe(MW_CSF *C, ULONG64 Va, ULONG Value, MW_CSF_PROBE_OUT *Out);

/* Clean and invalidate the GPU's L2 and LSC (panthor_gpu_flush_caches):
 * what the GPU wrote is in memory afterwards. PASSIVE or APC level. */
NTSTATUS MwCsfFlushCaches(MW_CSF *C);

/* The queues of the group Handle if the WDDM device Owner made it, else 0:
 * what a render may name. Any IRQL. */
ULONG MwCsfGroupQueues(const MW_CSF *C, const void *Owner, ULONG Handle);
/* Render took this many streams for that group (MW_CSF_OP_GROUP). */
void MwCsfGroupRendered(MW_CSF *C, const void *Owner, ULONG Handle, ULONG Streams);

/* An allocation's pages at its VA, and away again. Uncached: for the GPU
 * (MW_ALLOC_GPU_UNCACHED). */
NTSTATUS MwCsfMap(MW_CSF *C, ULONG64 Va, const PFN_NUMBER *Pfn, ULONG Pages, BOOLEAN Uncached);
void MwCsfUnmap(MW_CSF *C, ULONG64 Va);

/* CsfFaultLog (without it this does nothing; C may be NULL): the WDDM
 * device Owner is of the process Pid, for the fault log's "whose job was
 * running". Any IRQL. */
void MwCsfOwnerPid(MW_CSF *C, const void *Owner, ULONG Pid);

/* G610ProcessAs (without it these do nothing and succeed; C may be NULL).
 * The WDDM device Owner belongs to the process Pid, until MwCsfOwnerGone;
 * the allocation at Va, resident or not, is open in that device's process
 * from MwCsfOpen to MwCsfClose; it is gone for everyone (MwCsfForget,
 * before its address is given out again). PASSIVE_LEVEL; MwCsfForget also
 * at APC_LEVEL. */
BOOLEAN MwCsfProcessAs(const MW_CSF *C);     /* in effect */
NTSTATUS MwCsfJoin(MW_CSF *C, const void *Owner, ULONG Pid);
NTSTATUS MwCsfOpen(MW_CSF *C, const void *Owner, ULONG64 Va);
void MwCsfClose(MW_CSF *C, const void *Owner, ULONG64 Va);
void MwCsfForget(MW_CSF *C, ULONG64 Va);

/* A TDR: what is queued and running is dropped, the GPU brought back
 * (group, or MCU). Returns the reset generation. */
ULONG MwCsfReset(MW_CSF *C);

/* CsfIsolate's DxgkDdiResetEngine: the group is ended and made again, the
 * firmware kept, everything queued dropped (dxgkrnl resubmits). Success and
 * *AbortedFence (0: none known) or a failure status when the firmware did
 * not let the group go: the caller fails the DDI, and dxgkrnl resets the
 * adapter (DxgkDdiResetFromTimeout, MwCsfReset). PASSIVE_LEVEL. */
NTSTATUS MwCsfResetEngine(MW_CSF *C, ULONG *AbortedFence);
/* The same for one node of two (G610Csg 3): only that node's group is
 * made again and only its submissions dropped; the other node goes on.
 * Node 0 or MW_CSF_DESKTOP_NODE. */
NTSTATUS MwCsfResetEngineNode(MW_CSF *C, ULONG Node, ULONG *AbortedFence);
BOOLEAN MwCsfIsolate(const MW_CSF *C);

/* MW_ESCAPE_CSF (maliwddm_abi.h): Data is the escape's private data, Size
 * its length; Owner the WDDM device it came from. */
NTSTATUS MwCsfEscape(MW_CSF *C, const void *Owner, void *Data, ULONG Size);
void MwCsfOwnerGone(MW_CSF *C, const void *Owner);

/* The counters, into the registry trace (PASSIVE_LEVEL). */
void MwCsfPublish(MW_CSF *C);
/* For DxgkDdiCollectDbgInfo. */
void MwCsfDescribe(MW_CSF *C, PCHAR Buf, SIZE_T Size);
void MwCsfDescribeGroups(MW_CSF *C, PCHAR Buf, SIZE_T Size);     /* appends */
