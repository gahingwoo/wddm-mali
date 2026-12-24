// SPDX-License-Identifier: GPL-2.0
/*
 * The queue of command.c when a chain fails and the GPU does not come up
 * after the reset. A fence reported for a chain that never ran is a picture
 * that stays: dxgkrnl sees an idle GPU and sends no TDR.
 */
#include <stdio.h>
#include <stdlib.h>
#include "../../drivers/maliwddm/maliwddm.h"
#include "../../drivers/maliwddm/wddm2.h"

static MW_ADAPTER A;
static MW_CONTEXT ctx;
static MW_DEVICE dev;
static ULONG64 now = 1000000000;        /* interrupt time, 100 ns */
static int broken;                      /* resets that still fail; -1 all */
static int bringups, chains, on_wire;
static ULONG64 ran[256];                /* chains the GPU ran */
static ULONG done_fence, preempted;
static int fails;

#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); puts(""); fails++; } } while (0)

/* ---- the GPU ---- */
BOOLEAN MkGpuBringup(MK_GPU *g)
{
    bringups++;
    now += 400000;                      /* what a reset that fails takes */
    on_wire = 0;
    if (broken < 0 || (broken > 0 && broken--))
        return FALSE;
    return TRUE;
}
void MkGpuStop(MK_GPU *g) { g->Ready = FALSE; }
void MkJobStart(MK_GPU *g, ULONG slot, ULONG64 jc, BOOLEAN flag)
{
    CHECK(g->Ready, "a chain started on a GPU that is not there");
    ran[chains++ % 256] = jc;
    on_wire = 1;
    /* Chain 0xbad faults, the others are done at the next look. */
    InterlockedOr(&g->JobIrqStatus, (LONG)(jc == 0xbad ? 1u << (16 + slot) : 1u << slot));
}
/* G52ProcessAs off, everything in address space 0 (jm-host has it on). */
void MkJobStartAs(MK_GPU *g, ULONG slot, ULONG64 jc, BOOLEAN flag, ULONG as)
{
    CHECK(as == 0, "address space %u", as);
    MkJobStart(g, slot, jc, flag);
}
ULONG MkSpaceBind(MK_SPACES *s, MK_SPACE *sp) { CHECK(0, "a space without the setting"); return 0; }
MK_SPACE *MwDeviceSpace(const MW_DEVICE *d) { return NULL; }
ULONG MkJobTakeStatus(MK_GPU *g, ULONG slot)
{
    ULONG mine = 1u << slot | 1u << (16 + slot);
    ULONG b = on_wire ? (ULONG)g->JobIrqStatus & mine : 0;
    g->JobIrqStatus &= ~mine;
    return b;
}
ULONG MkJobSlotStatus(MK_GPU *g, ULONG s) { return 0x58; }
void MkJobHardStop(MK_GPU *g, ULONG s) { CHECK(g->Regs != NULL, "a chain stopped without registers"); }
void MkJobSoftStop(MK_GPU *g, ULONG s, BOOLEAN f) { }
ULONG64 MkJobHead(MK_GPU *g, ULONG s) { return 0; }
ULONG64 MkJobTail(MK_GPU *g, ULONG s) { return 0; }

/* ---- the kernel and the rest of the driver ---- */
ULONG64 KeQueryInterruptTime(void) { return now; }
LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER hz)
{
    LARGE_INTEGER t;
    if (hz)
        hz->QuadPart = 10000000;
    t.QuadPart = now;
    return t;
}
void MwRing(ULONG c, ULONG64 a, ULONG64 b) { }
void MwGpuClkBetweenChains(MW_ADAPTER *a) { }
void MwGpuClkFallback(MW_ADAPTER *a) { }
void MwGpuClkResetFault(MW_ADAPTER *a) { }
static void HitchSubmitted(const MW_SUBMISSION *s, BOOLEAN d) { }
static void TdrSnap(MW_ADAPTER *a) { }
#undef MwHx
#define MwHx(...) ((void)0)
#undef MwHitchDone
#define MwHitchDone(...) ((void)0)
#undef MwHitchForget
#define MwHitchForget() ((void)0)
#define STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER ((NTSTATUS)0xC01E0001)
#include "queue.inc"

static VOID Notify(HANDLE h, const DXGKARGCB_NOTIFY_INTERRUPT_DATA *n)
{
    if (n->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED)
        done_fence = n->DmaCompleted.SubmissionFenceId;
    else
        preempted = n->DmaPreempted.PreemptionFenceId;
}
static BOOLEAN QueueDpc(HANDLE h) { return TRUE; }

static const MK_SOC soc = { .Id = MK_SOC_RK3576, .Name = L"" };

static void fresh(void)
{
    memset(&A, 0, sizeof(A));
    A.Gpu.Soc = &soc;
    A.Gpu.Regs = (PVOID)&A;
    A.Gpu.Ready = A.GpuUp = TRUE;
    A.PerfHz = 10000000;
    A.Dxgk.DxgkCbNotifyInterrupt = (PVOID)Notify;
    A.Dxgk.DxgkCbQueueDpc = (PVOID)QueueDpc;
    dev.Adapter = &A;
    ctx.Device = &dev;
    broken = bringups = chains = on_wire = 0;
    done_fence = preempted = 0;
}

static void submit(ULONG fence, ULONG64 jc)
{
    MW_SUBMISSION s = {0};
    MW_SYNC y = { &A, &s, STATUS_UNSUCCESSFUL };

    s.FenceId = fence;
    s.Count = jc != 0;
    s.Commands[0].Jc = jc;
    s.Ctx = &ctx;
    s.SubmitTick = now;
    SyncSubmit(&y);
    CHECK(NT_SUCCESS(y.Status), "submission %u refused", fence);
}

/* The poll timer for Ms, as PollDpc runs it: while SyncPoll says so. */
static int armed(ULONG ms)
{
    ULONG64 end = now + ms * 10000ull;
    int more = 1;

    while (now < end && (more = SyncPoll(&A)))
        now += 10000;
    return more;
}

int main(void)
{
    /* As ever: a chain faults, the GPU comes up again, the next one runs. */
    fresh();
    submit(1, 0xbad);
    armed(5);
    submit(2, 0x20);
    armed(5);
    CHECK(done_fence == 2 && chains == 2 && ran[1] == 0x20 && bringups == 1, "a fault: fence %u, %d chains", done_fence, chains);
    CHECK(!armed(1), "the timer runs on with nothing to do");

    /* Two resets fail. The next frames wait for the GPU, and run. */
    fresh();
    submit(1, 0xbad);
    broken = 3;
    armed(3);
    CHECK(done_fence == 1, "the chain that failed is over");
    submit(2, 0x20);
    submit(3, 0x30);
    CHECK(done_fence == 1, "fence %u reported for a chain that never ran", done_fence);
    armed(1000);
    CHECK(done_fence == 3 && chains == 3 && ran[1] == 0x20 && ran[2] == 0x30, "fence %u, %d chains", done_fence, chains);
    CHECK(A.GpuUp && A.Gpu.Ready && bringups == 4, "%d resets", bringups);

    /* A preemption request meanwhile is answered when they are done, with
     * nothing handed back. */
    fresh();
    submit(1, 0xbad);
    broken = 2;
    armed(3);
    submit(2, 0x20);
    A.PreemptPending = TRUE;
    A.PreemptFence = 3;
    armed(1000);
    CHECK(done_fence == 2 && chains == 2 && preempted == 3 && A.PreemptDropped == 0, "preemption: fence %u, answered %u, %u handed back",
          done_fence, preempted, A.PreemptDropped);

    /* Gone for longer: nothing waits longer than TdrDelay (2 s), and the GPU
     * that comes back after a minute draws again. */
    fresh();
    submit(1, 0xbad);
    broken = -1;
    armed(3);
    for (ULONG f = 2; f < 600; f++) {
        ULONG64 t = now;
        submit(f, 0x20);
        armed(1900);
        CHECK(done_fence == f && now - t < 19000000, "fence %u at %llu ms", done_fence, (unsigned long long)(now - t) / 10000);
        now += 100 * 10000;
    }
    CHECK(chains == 1 && A.GpuUp, "%d chains", chains);
    CHECK(bringups < 100, "%d resets in a minute", bringups);
    broken = 0;
    now += 10000000;
    submit(600, 0x60);
    armed(5);
    CHECK(chains == 2 && ran[1] == 0x60 && done_fence == 600, "back after a minute: %d chains", chains);

    /* A TDR's reset that fails is no end either. */
    fresh();
    broken = 1;
    SyncReset(&A);
    submit(2, 0x20);
    armed(1000);
    CHECK(chains == 1 && done_fence == 2, "after a TDR: %d chains, fence %u", chains, done_fence);

    /* A GPU that never started, or has been stopped, is left alone. */
    fresh();
    A.GpuUp = A.Gpu.Ready = FALSE;
    submit(1, 0x10);
    SyncReset(&A);
    submit(2, 0x20);
    CHECK(done_fence == 2 && chains == 0 && bringups == 0 && !A.GpuUp, "without a GPU: %d chains, %d resets", chains, bringups);

    /* Stopped while it is being tried again: that is the end of the tries,
     * its registers and page tables go next. */
    fresh();
    submit(1, 0xbad);
    broken = -1;
    armed(3);
    submit(2, 0x20);
    CHECK(A.GpuLost && done_fence == 1, "lost, and the queue waits");
    SyncGpuStop(&A);
    broken = 0;
    bringups = 0;
    now += 10000000;
    armed(5);
    submit(3, 0x30);
    SyncReset(&A);
    CHECK(bringups == 0 && chains == 1 && !A.GpuUp, "after StopGpu: %d resets, %d chains", bringups, chains);

    /* StopGpu with a chain on the GPU, its registers unmapped, then a TDR. */
    fresh();
    submit(1, 0x10);
    submit(2, 0x20);
    CHECK(A.Running && A.QCount == 2, "a chain runs, one waits");
    SyncGpuStop(&A);
    A.Gpu.Regs = NULL;
    SyncReset(&A);
    CHECK(!A.Running && A.QCount == 0 && chains == 1 && bringups == 0, "a TDR after StopGpu");

    printf(fails ? "jobqueue-host: %d FAILED\n" : "jobqueue-host: all passed\n", fails);
    return fails != 0;
}
