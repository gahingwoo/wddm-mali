#define MW_DMA_MAGIC            0x4D57444Du /* 'MWDM' in the private data */
#define MW_DMA_BUFFER_SIZE      (16 * 1024)
#define MW_LIST_SIZE            256     /* Panfrost submits reference many BOs */
#define MW_JOB_TIMEOUT_MS       2000
#define MW_POLL_MS              1       /* the default of the setting PollMs */
#define MW_POLL_MAX_MS          50
#define MW_STOP_SLOW_MS         100     /* a soft-stop not taken by then is counted */
#define MW_SLICE_MAX_MS         1000
#define MW_LOST_TRIES           5       /* GpuGone: tries with the queue held... */
#define MW_LOST_RETRY_MS        100     /* ... this far apart, below TdrDelay's 2 s */
#define MW_LOST_LATE_MS         1000    /* and from then on, with it let through */
#define PT_SAMPLES 64
#define MW_VSYNC_ALL 15u
#line 1604 "../../drivers/maliwddm/command.c"
typedef struct {
    MW_ADAPTER *A;
    const MW_SUBMISSION *New;
    NTSTATUS Status;
} MW_SYNC;
#line 2734 "../../drivers/maliwddm/command.c"
typedef struct {
    MW_ADAPTER *A;
    ULONG Fence;
    ULONG Serial;               /* G610Csg 2: MwCsfPreempt's */
} MW_PREEMPT;
#line 106 "../../drivers/maliwddm/command.c"
static ULONG Bucket(const MW_ADAPTER *A, ULONG64 Ticks)
{
    ULONG64 us = A->PerfHz != 0 ? Ticks * 1000000ULL / A->PerfHz : 0;
    ULONG b = 0;

    while (us > 1 && b < MW_PERF_BUCKETS - 1) {
        us >>= 1;
        b++;
    }
    return b;
}
#line 118 "../../drivers/maliwddm/command.c"
static void Sample(const MW_ADAPTER *A, ULONG64 D, ULONG64 *Count, ULONG64 *Sum, ULONG64 *Max, ULONG *Hist)
{
    (*Count)++;
    *Sum += D;
    if (D > *Max)
        *Max = D;
    Hist[Bucket(A, D)]++;
}
#line 129 "../../drivers/maliwddm/command.c"
static void JobEnded(MW_ADAPTER *A, ULONG Flags, BOOLEAN ByPoll)
{
    ULONG64 now = MwTick(), d = now - A->JobStartTick;
    const MW_SUBMISSION *s = &A->Queue[A->QHead];

    A->LastChainEndTick = now;
    ULONG slot = A->RunningSlot & 1;
    MW_PERF_JOB *r = &A->Ring[A->RingNext % MW_PERF_RING];

    A->SlotJobs[slot]++;
    A->SlotTicks[slot] += d;
    if (d > A->SlotMaxTicks[slot])
        A->SlotMaxTicks[slot] = d;
    A->SlotHist[slot][Bucket(A, d)]++;
    r->Fence = s->FenceId;
    r->SlotFlags = (slot << 16) | Flags | (ByPoll ? MW_PERF_JOB_BY_POLL : 0) |
                   (s->Next > 1 ? MW_PERF_JOB_SECOND : 0);
    r->SubmitTick = s->SubmitTick;
    r->StartTick = A->JobStartTick;
    r->EndTick = now;
    A->RingNext++;
    A->LastJobEndTick = now;
    if (ByPoll)
        A->ReapPoll++;
    else
        A->ReapIsr++;
}
#line 1273 "../../drivers/maliwddm/command.c"
static void NotifyCompleted(MW_ADAPTER *A, ULONG Fence)
{
    DXGKARGCB_NOTIFY_INTERRUPT_DATA n = {0};

    n.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
    n.DmaCompleted.SubmissionFenceId = Fence;
    n.DmaCompleted.NodeOrdinal = 0;
    n.DmaCompleted.EngineOrdinal = 0;
    MwRing(MW_RING_DMA_DONE, 0, Fence);
    /* G610Csg 3: dwm's buffers are on the desktop node, whose DONEs end
     * their waits; node 0's is only an event. */
    if (A->DeskNode)
        MwHx(MW_HX_DONE, 0, Fence, 0);
    else
        MwHitchDone(Fence);
    A->Dxgk.DxgkCbNotifyInterrupt(A->Dxgk.DeviceHandle, &n);
    A->LastNotifiedFence = Fence;
    A->LastNotifiedNode = 0;
    A->LastCompletedFence = Fence;
    A->LastDoneTick = MwTick();
    A->Node0Notifies++;
    for (ULONG i = 0; i < MW_SUB_LOG; i++)
        if (A->SubLog[i].Fence == Fence && A->SubLog[i].DoneTick == 0)
            A->SubLog[i].DoneTick = A->LastDoneTick;
    A->NeedDpc = TRUE;
    (void)InterlockedCompareExchange64(&A->NotifyTick, (LONG64)MwTick(), 0);
}
#line 1302 "../../drivers/maliwddm/command.c"
static BOOLEAN FenceBefore(ULONG A, ULONG B)
{
    return (LONG)(A - B) < 0;
}
#line 1311 "../../drivers/maliwddm/command.c"
static void FinishPreempt(MW_ADAPTER *A)
{
    DXGKARGCB_NOTIFY_INTERRUPT_DATA n = {0};

    while (A->QCount != 0) {
        MW_SUBMISSION *s = &A->Queue[A->QHead];

        if (!FenceBefore(s->FenceId, A->PreemptFence))
            break;
        if (s->Next < s->Count && (s->Next != 0 || s->ResumeTail != 0)) {
            MW_CONTEXT *c = s->Ctx;
            if (c != NULL) {
                c->ResumeValid = TRUE;
                c->ResumeGen = A->ResetGen;
                c->ResumeCount = s->Count;
                c->ResumeNext = s->Next;
                c->ResumeTail = s->ResumeTail;
                RtlCopyMemory(c->ResumeCommands, s->Commands, s->Count * sizeof(MW_COMMAND));
            } else {
                A->ResumeLost++;
            }
        }
        A->QHead = (A->QHead + 1) % MW_QUEUE_DEPTH;
        A->QCount--;
        A->PreemptDropped++;
    }
    n.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
    n.DmaPreempted.PreemptionFenceId = A->PreemptFence;
    n.DmaPreempted.LastCompletedFenceId = A->LastCompletedFence;
    n.DmaPreempted.NodeOrdinal = 0;
    n.DmaPreempted.EngineOrdinal = 0;
    MwRing(MW_RING_PREEMPTED, 0, A->PreemptFence);
    A->Dxgk.DxgkCbNotifyInterrupt(A->Dxgk.DeviceHandle, &n);
    MwHx(MW_HX_PREEMPTED, 0, A->PreemptFence, A->LastCompletedFence);
    MwHitchForget();
    A->PreemptAnswered++;
    A->PreemptPending = FALSE;
    MwTickAdd(&A->PreemptTicks, &A->PreemptMaxTicks, A->PreemptTick);
    A->NeedDpc = TRUE;
}
#line 1364 "../../drivers/maliwddm/command.c"
static void GpuGone(MW_ADAPTER *A)
{
    MkGpuStop(&A->Gpu);
    A->GpuLost = TRUE;
    A->GpuLosses++;
    A->GpuLostTries = 0;
    A->GpuLostTryAt = KeQueryInterruptTime();
}
#line 1375 "../../drivers/maliwddm/command.c"
static BOOLEAN GpuThere(MW_ADAPTER *A, BOOLEAN *Hold)
{
    ULONG64 now;
    BOOLEAN late;

    *Hold = FALSE;
    if (!A->GpuLost)
        return TRUE;
    now = KeQueryInterruptTime();
    late = A->GpuLostTries >= MW_LOST_TRIES;
    if ((now - A->GpuLostTryAt) / 10000 >= (late ? MW_LOST_LATE_MS : MW_LOST_RETRY_MS)) {
        if (!late)
            A->GpuLostTries++;
        A->Gpu.Resets++;
        if (MkGpuBringup(&A->Gpu)) {
            A->Gpu.Ready = TRUE;
            A->GpuLost = FALSE;
            A->GpuRevived++;
            return TRUE;
        }
        A->GpuLostTryAt = KeQueryInterruptTime();
    }
    *Hold = A->GpuLostTries < MW_LOST_TRIES;
    return FALSE;
}
#line 1404 "../../drivers/maliwddm/command.c"
static void Kick(MW_ADAPTER *A)
{
    while (!A->Running && A->QCount != 0) {
        MW_SUBMISSION *s = &A->Queue[A->QHead];
        BOOLEAN hold = FALSE;

        if (!A->GpuUp || s->Next >= s->Count || (!GpuThere(A, &hold) && !hold)) {
            if (s->Count != 0 && s->SubmitTick != 0)
                Sample(A, MwTick() - s->SubmitTick, &A->FenceCount, &A->FenceTicks, &A->FenceMaxTicks,
                       A->FenceHist);
            NotifyCompleted(A, s->FenceId);
            A->QHead = (A->QHead + 1) % MW_QUEUE_DEPTH;
            A->QCount--;
            continue;
        }
        if (hold)
            return;             /* the poll timer comes back (SyncPoll) */
        if (A->PreemptPending && A->Slice != 0) {
            /* Nothing is running: answer before anything else starts. */
            if (FenceBefore(s->FenceId, A->PreemptFence) && s->Next != 0 && s->ResumeTail == 0)
                A->StopsAtBoundary++;
            FinishPreempt(A);
            continue;
        }
        /* G52ProcessAs: in its process's address space, or not at all. */
        ULONG as = 0;
        if (A->Spaces.On) {
            if (s->Space == NULL) {
                A->SpaceNoOwner++;
                s->Next = s->Count;
                s->ResumeTail = 0;
                continue;
            }
            as = MkSpaceBind(&A->Spaces, s->Space);
        }
        /* No chain runs: a clock change asked for is written here, before
         * the next one starts (gpuclk_calc.h). */
        MwGpuClkBetweenChains(A);
        const MW_COMMAND *c = &s->Commands[s->Next++];
        ULONG64 jc = s->ResumeTail != 0 ? s->ResumeTail : c->Jc;
        s->ResumeTail = 0;
        if (!s->Started) {
            s->Started = TRUE;
            if (s->SubmitTick != 0) {
                A->WaitCount++;
                MwTickAdd(&A->WaitTicks, &A->WaitMaxTicks, s->SubmitTick);
                if (s->BehindOther) {
                    ULONG64 ignored = 0;
                    A->WaitOtherCount++;
                    MwTickAdd(&ignored, &A->WaitOtherMaxTicks, s->SubmitTick);
                }
            }
        }
        A->RunningSlot = c->Slot;
        A->RunningCtx = s->Ctx;
        A->RunningFlag = (A->ChainFlag++ & 1) != 0;
        A->StopAsked = FALSE;
        A->Running = TRUE;
        A->JobStart = KeQueryInterruptTime();
        A->JobStartTick = MwTick();
        MwHx(MW_HX_START, 0, s->FenceId, 0);
        /* A bubble: this chain could have started when the last one ended. */
        if (A->LastJobEndTick != 0 && s->SubmitTick != 0 && s->SubmitTick <= A->LastJobEndTick)
            Sample(A, A->JobStartTick - A->LastJobEndTick, &A->GapCount, &A->GapTicks, &A->GapMaxTicks,
                   A->GapHist);
        A->LastJobEndTick = 0;
        (void)MkJobTakeStatus(&A->Gpu, c->Slot);
        InterlockedExchange(&A->Gpu.MmuIrqStatus, 0);
        MkJobStartAs(&A->Gpu, c->Slot, jc, A->RunningFlag, as);
    }
    /* TimeSlice 0 answers here only: the queue has drained, every DMA
     * buffer ran to its end and was notified complete, so the answer hands
     * nothing back and nothing is resubmitted (dxgkrnl submits nothing on
     * the node while its preemption packet waits). */
    if (!A->Running && A->PreemptPending)
        FinishPreempt(A);
    if (!A->Running)
        MwGpuClkBetweenChains(A);
}
#line 1488 "../../drivers/maliwddm/command.c"
static void MaybeStop(MW_ADAPTER *A)
{
    ULONG64 now;

    if (!A->PreemptPending || !A->Running || A->Slice == 0)
        return;
    now = KeQueryInterruptTime();
    if (A->StopAsked) {
        if (!A->StopSlowSeen && (now - A->StopAskedAt) / 10000 > MW_STOP_SLOW_MS) {
            A->StopSlowSeen = TRUE;
            A->StopSlow++;
        }
        return;
    }
    if (A->RunningSlot != 0 || (now - A->JobStart) / 10000 < A->Slice)
        return;
    if (A->QCount == 0 || !FenceBefore(A->Queue[A->QHead].FenceId, A->PreemptFence))
        return;
    MkJobSoftStop(&A->Gpu, A->RunningSlot, A->RunningFlag);
    A->StopAsked = TRUE;
    A->StopSlowSeen = FALSE;
    A->StopAskedAt = now;
    A->SoftStops++;
}
#line 1515 "../../drivers/maliwddm/command.c"
static BOOLEAN Reap(MW_ADAPTER *A, BOOLEAN CheckTimeout)
{
    MK_GPU *gpu = &A->Gpu;
    ULONG slot = A->RunningSlot;
    ULONG bits;
    BOOLEAN failed;

    if (!A->Running)
        return FALSE;
    bits = MkJobTakeStatus(gpu, slot);
    if (bits & (1u << (16 + slot)) || gpu->MmuIrqStatus != 0) {
        A->LastJsStatus = MkJobSlotStatus(gpu, slot);
        failed = TRUE;
        if (A->LastJsStatus == JS_STATUS_STOPPED && gpu->MmuIrqStatus == 0) {
            if (!A->StopAsked) {
                A->StopUnasked++;
            } else {
                /* kbase (kbase_job_done): a soft-stopped chain has JS_HEAD
                 * equal to JS_TAIL; if not, it was wrongly marked stopped
                 * and is not to be resumed. */
                ULONG64 tail = MkJobTail(gpu, slot), head = MkJobHead(gpu, slot);
                if (tail == 0 || tail != head) {
                    A->StopBadTail++;
                } else {
                    MW_SUBMISSION *s = &A->Queue[A->QHead];
                    JobEnded(A, MW_PERF_JOB_STOPPED | JS_STATUS_STOPPED, CheckTimeout);
                    A->Running = FALSE;
                    A->StopAsked = FALSE;
                    MwTickAdd(&A->JobTicks, &A->JobMaxTicks, A->JobStartTick);
                    A->StopsTaken++;
                    s->Next--;              /* this chain again, from its tail */
                    s->ResumeTail = tail;
                    return TRUE;
                }
            }
        }
    } else if (bits & (1u << slot)) {
        if (A->StopAsked)
            A->StopsRacedDone++;
        failed = FALSE;
    } else if (CheckTimeout && (KeQueryInterruptTime() - A->JobStart) / 10000 > MW_JOB_TIMEOUT_MS) {
        A->LastJsStatus = MkJobSlotStatus(gpu, slot);
        MkJobHardStop(gpu, slot);
        A->JobsTimedOut++;
        failed = TRUE;
    } else {
        return FALSE;
    }

    JobEnded(A, failed ? MW_PERF_JOB_FAILED | (A->LastJsStatus & 0xFF) : JS_STATUS_DONE, CheckTimeout);
    A->Running = FALSE;
    A->StopAsked = FALSE;
    MwTickAdd(&A->JobTicks, &A->JobMaxTicks, A->JobStartTick);
    if (!failed) {
        A->JobsDone++;
        return TRUE;
    }
    /* A fault leaves the address space stopped: start the GPU over, and
     * drop the rest of this submission (its later chains depend on it). */
    A->JobsFailed++;
    /* Above 600 MHz a fault may be the clock: back to 594 MHz first. */
    MwGpuClkFallback(A);
    A->LastFaultStatus = gpu->LastMmuFault;
    A->LastFaultAddress = gpu->LastFaultAddress;
    if (A->Spaces.On && gpu->MmuIrqStatus != 0) {
        const MW_CONTEXT *ctx = A->Queue[A->QHead].Ctx;
        A->SpaceFaults++;
        A->SpaceFaultPid = ctx != NULL ? ctx->Device->Pid : 0;
    }
    A->Queue[A->QHead].Next = A->Queue[A->QHead].Count;
    A->Queue[A->QHead].ResumeTail = 0;
    gpu->Resets++;
    if (!MkGpuBringup(gpu))
        GpuGone(A);
    return TRUE;
}
#line 1621 "../../drivers/maliwddm/command.c"
static BOOLEAN SyncSubmit(PVOID Context)
{
    MW_SYNC *s = (MW_SYNC *)Context;
    MW_ADAPTER *a = s->A;

    if (a->QCount == MW_QUEUE_DEPTH) {
        s->Status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        return FALSE;
    }
    MW_SUBMISSION *q = &a->Queue[(a->QHead + a->QCount) % MW_QUEUE_DEPTH];
    MW_CONTEXT *c = s->New->Ctx;

    a->Submissions++;
    a->LastSubmitTick = MwTick();
    a->QueueDepthSum += a->QCount;
    if (a->QCount > a->QueueDepthMax)
        a->QueueDepthMax = a->QCount;

    *q = *s->New;
    q->Space = c != NULL ? MwDeviceSpace(c->Device) : NULL;
    q->BehindOther = a->Running && a->RunningCtx != c;
    /* The resubmission of a submission preempted part way: the context's
     * next one, with the same commands. Anything else and the saved point
     * is dropped. */
    if (c != NULL && c->ResumeValid) {
        BOOLEAN same = c->ResumeGen == a->ResetGen && c->ResumeCount == q->Count &&
                       c->ResumeNext < q->Count;
        for (ULONG i = 0; same && i < q->Count; i++)
            same = c->ResumeCommands[i].Slot == q->Commands[i].Slot &&
                   c->ResumeCommands[i].Jc == q->Commands[i].Jc;
        c->ResumeValid = FALSE;
        if (same) {
            q->Next = c->ResumeNext;
            q->ResumeTail = c->ResumeTail;
            a->Resumes++;
        } else {
            a->ResumeMismatch++;
        }
    }
    a->QCount++;
    a->LastSubmittedFence = s->New->FenceId;
    {
        MW_SUB_REC *r = &a->SubLog[a->SubLogNext++ % MW_SUB_LOG];
        r->Fence = s->New->FenceId;
        r->Info = s->New->Info;
        r->SubmitTick = a->LastSubmitTick;
        r->DoneTick = 0;
    }
    HitchSubmitted(s->New, FALSE);
    Kick(a);
    if (a->NeedDpc) {
        a->NeedDpc = FALSE;
        a->Dxgk.DxgkCbQueueDpc(a->Dxgk.DeviceHandle);
    }
    s->Status = STATUS_SUCCESS;
    return TRUE;
}
#line 1679 "../../drivers/maliwddm/command.c"
static BOOLEAN SyncPoll(PVOID Context)
{
    MW_ADAPTER *a = (MW_ADAPTER *)Context;

    a->PollRuns++;
    a->LastPollTick = MwTick();
    if (Reap(a, TRUE) || (a->GpuLost && !a->Running))
        Kick(a);
    MaybeStop(a);
    if (a->NeedDpc) {
        a->NeedDpc = FALSE;
        a->Dxgk.DxgkCbQueueDpc(a->Dxgk.DeviceHandle);
    }
    return a->QCount != 0 || a->PreemptPending;
}
#line 2740 "../../drivers/maliwddm/command.c"
static BOOLEAN SyncPreempt(PVOID Context)
{
    MW_PREEMPT *p = (MW_PREEMPT *)Context;
    MW_ADAPTER *a = p->A;

    a->PreemptRequests++;
    MwHx(MW_HX_PREEMPT, 0, p->Fence, 0);
    if (a->PreemptPending)
        a->PreemptOverlap++;            /* answered once, with the newer fence */
    else
        a->PreemptTick = MwTick();
    if (!a->Running && a->QCount == 0)
        a->PreemptIdle++;
    a->PreemptPending = TRUE;
    a->PreemptFence = p->Fence;
    if (Reap(a, FALSE) || !a->Running)
        Kick(a);
    MaybeStop(a);
    if (a->NeedDpc) {
        a->NeedDpc = FALSE;
        a->Dxgk.DxgkCbQueueDpc(a->Dxgk.DeviceHandle);
    }
    return TRUE;
}
#line 2967 "../../drivers/maliwddm/command.c"
static BOOLEAN SyncReset(PVOID Context)
{
    MW_ADAPTER *a = (MW_ADAPTER *)Context;

    TdrSnap(a);
    if (a->Running)
        MkJobHardStop(&a->Gpu, a->RunningSlot);
    a->Running = FALSE;
    /* A TDR above 600 MHz: 594 MHz now, counted for the fault policy. */
    MwGpuClkResetFault(a);
    a->QHead = a->QCount = 0;
    a->NeedDpc = FALSE;
    /* A request waiting is part of what the reset recovers from, and a
     * point saved in a context refers to GPU state the reset discards. */
    a->PreemptPending = FALSE;
    a->StopAsked = FALSE;
    MwHitchForget();
    a->ResetGen++;
    /* A CSF Mali, or a GPU that did not start or StopDevice has stopped
     * (StopGpu; no page tables): no job manager there. */
    if (a->Gpu.Regs != NULL && a->GpuUp && !MwSocHas(a, MK_SOC_CAP_CSF)) {
        a->Gpu.Resets++;
        if (MkGpuBringup(&a->Gpu)) {
            a->Gpu.Ready = TRUE;
            a->GpuLost = FALSE;
        } else {
            GpuGone(a);
        }
    }
    return TRUE;
}
#line 1717 "../../drivers/maliwddm/adapter.c"
static void GpuStopNow(MW_ADAPTER *A)
{
    A->GpuUp = FALSE;
    A->GpuLost = FALSE;                 /* command.c GpuThere */
    MkGpuStop(&A->Gpu);
    /* A chain that ran is over: a TDR that still comes (command.c SyncReset)
     * must not stop it, the registers are gone by then. */
    A->Running = FALSE;
    A->QHead = A->QCount = 0;
}
#line 1732 "../../drivers/maliwddm/adapter.c"
static BOOLEAN SyncGpuStop(_In_opt_ PVOID Context)
{
    if (Context == NULL)
        return FALSE;
    GpuStopNow((MW_ADAPTER *)Context);
    return TRUE;
}
