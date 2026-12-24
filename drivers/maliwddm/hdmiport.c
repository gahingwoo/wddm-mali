/*
 * hdmiport.c - Displays4 on the RK3588: the two HDMI ports as two outputs,
 * each with its own monitor. Hot plug, EDID and mode list, the check of a
 * scrambled link; the hardware is hdmi.c's ("both HDMI outputs at once").
 *
 * Two ports are never compared with each other: two monitors of the same
 * model may have the same EDID, down to the serial number. What changed is
 * always asked of one port, against what that port had before.
 *
 * Trace, for port n: Hn_Hpd (the port's five status bits), Hn_Hpd_Changes,
 * Hn_Hpd_Edges, Hn_Edid_*, Hn_Edid_Id, Hn_Edid_Modes, Hn_Swaps (another
 * monitor within the debounce), Hn_Scr_*.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "maliwddm.h"

static void Lock(PKMUTEX M)
{
    KeWaitForSingleObject(M, Executive, KernelMode, FALSE, NULL);
}

/* FALSE: a mode set has it. The poll thread does not wait for one, or the
 * other port's unplug would. */
static BOOLEAN TryLock(PKMUTEX M)
{
    LARGE_INTEGER zero;

    zero.QuadPart = 0;
    return KeWaitForSingleObject(M, Executive, KernelMode, FALSE, &zero) == STATUS_SUCCESS;
}

static void Unlock(PKMUTEX M)
{
    KeReleaseMutex(M, FALSE);
}

/* A new EDID, or none. Under the port's Lock, so that a mode set works
 * with one sink from its start to its end. */
static void Update(MW_ADAPTER *A, MW_HDMI_PORT *P, const UCHAR *E, ULONG Len)
{
    MW_HDMI *H = &A->Hdmi;
    MW_HDMI_LINK *L = &P->L;

    Lock(&H->StateLock);
    P->EdidGen++;
    P->EdidSize = Len >= 128 ? min(Len, (ULONG)sizeof(P->Edid)) : 0;
    RtlZeroMemory(P->Edid, sizeof(P->Edid));
    RtlZeroMemory(&L->Sink, sizeof(L->Sink));
    if (P->EdidSize != 0) {
        RtlCopyMemory(P->Edid, E, P->EdidSize);
        MwEdidSink(P->Edid, P->EdidSize, &L->Sink);
    } else {
        L->Sink.IsHdmi = 1;                     /* as hpd.c UpdateEdid */
    }
    L->DeepMaxKhz = MwDeepMaxKhz(P->Edid, P->EdidSize, H->Deep, H->ScrambleSetting);
    P->ModeCount = MwHdmiModesHf(P->Edid, P->EdidSize, H->ResMaxPixels, P->Modes, MW_HDMI_MODES, H->ScrambleSetting);
    if (H->Default60)
        MwHdmiDefaultFirst(P->Modes, P->ModeCount);
    Unlock(&H->StateLock);
    MwLinkLog(L, L"Edid_Bytes", P->EdidSize);
    MwLinkLog(L, L"Edid_Id", P->EdidSize ? (ULONG)P->Edid[8] << 24 | (ULONG)P->Edid[9] << 16 |
                                           (ULONG)P->Edid[10] << 8 | P->Edid[11] : 0);
    MwLinkLog(L, L"Edid_Modes", P->ModeCount);
}

static BOOLEAN SameEdid(const MW_HDMI_PORT *P, const UCHAR *E, ULONG Len)
{
    return P->EdidSize == Len && (Len == 0 || RtlCompareMemory(P->Edid, E, Len) == Len);
}

/* A monitor is there: MW_PLUG_IN, or MW_PLUG_CHECK. Not dealt with (a mode
 * set has the port, or the monitor left during the read): the next poll
 * asks again. */
static void Arrived(MW_ADAPTER *A, MW_HDMI_PORT *P, ULONG Event, MW_PORT_TELL *Tell)
{
    ULONG port = P->L.R88Port, len = 0, raw;
    BOOLEAN same, swap = FALSE, there;
    NTSTATUS st;
    UCHAR *buf;

    buf = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, MW_EDID_MAX, MW_TAG);
    if (buf == NULL)
        return;
    if (!TryLock(&P->Lock)) {
        ExFreePoolWithTag(buf, MW_TAG);
        return;
    }
    st = MwLinkReadEdid(&P->L, buf, MW_EDID_MAX, &len);
    if (!NT_SUCCESS(st))
        len = 0;
    there = MwHdmiPortHpd(A, port, &raw);
    if (there) {
        same = SameEdid(P, buf, len);
        /* Told connected already: only another EDID is another monitor, no
         * answer is not. */
        swap = Event == MW_PLUG_CHECK && !same && len != 0;
        if (Event == MW_PLUG_IN || swap) {
            if (!same)
                InterlockedExchange(&P->Stale, 1);
            Update(A, P, buf, len);
        }
        /* The sink may have forgotten the scrambling: look at once. */
        P->L.NextScrCheck = 0;
    }
    Unlock(&P->Lock);
    ExFreePoolWithTag(buf, MW_TAG);
    if (!there)
        return;
    if (Event == MW_PLUG_CHECK && !swap) {
        MwPlugDone(&P->Plug, TRUE);
        return;
    }
    if (swap) {
        MwPlugDone(&P->Plug, FALSE);
        MwLinkLog(&P->L, L"Swaps", P->Plug.Changes);
        Tell(A, port, FALSE);
    }
    MwPlugDone(&P->Plug, TRUE);
    MwLinkLog(&P->L, L"Hpd_Changes", P->Plug.Changes);
    MwLinkLog(&P->L, L"Hpd_Edges", P->Plug.Edges);
    Tell(A, port, TRUE);
}

/* As hpd.c ScrambleCheck, for one port. */
static void ScrambleLook(MW_ADAPTER *A, MW_HDMI_PORT *P)
{
    ULONG64 now = KeQueryInterruptTime();
    ULONG r = 0;

    UNREFERENCED_PARAMETER(A);
    if (!P->Live || !P->L.Scrambling || !P->Plug.Told || !P->Plug.Level || now < P->L.NextScrCheck ||
        !TryLock(&P->Lock))
        return;
    P->L.NextScrCheck = now + 2000ull * 10000;
    if (P->Live && P->L.Scrambling)
        r = MwLinkScrambleCheck(&P->L);
    Unlock(&P->Lock);
    P->ScrChecks++;
    if (r == 1)
        MwLinkLog(&P->L, L"Scr_Lost", ++P->ScrLost);
    else if (r == 2)
        MwLinkLog(&P->L, L"Scr_Rewrites", ++P->ScrRewrites);
}

/* Did the level go away and come back since the last look: the latched
 * interrupt, taken by the ISR or found here, cleared and armed again. One
 * that cannot be cleared says nothing. */
static BOOLEAN Pulse(MW_ADAPTER *A, ULONG Port)
{
    MW_HDMI_PORT *P = &A->Hdmi.Port[Port];
    BOOLEAN seen = InterlockedExchange(&P->HpdSeen, 0) != 0 || MwHdmiHpdLatched(A, Port);

    if (!seen)
        return FALSE;
    MwHdmiHpdArm(A, Port, FALSE);
    MwHdmiHpdArm(A, Port, TRUE);
    return !MwHdmiHpdLatched(A, Port);
}

/* The poll thread, every poll, no lock held. Unplugs of both ports first,
 * whatever the other port needs: an EDID can take 2 s, and a monitor moved
 * from one port to the other is gone before it is there. */
void MwHdmiPortsPoll(MW_ADAPTER *A, MW_PORT_TELL *Tell)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG ev[2] = { MW_PLUG_NONE, MW_PLUG_NONE }, raw;

    if (!H->Four)
        return;
    for (ULONG p = 0; p < 2; p++) {
        MW_HDMI_PORT *P = &H->Port[p];
        BOOLEAN level, pulse;

        if (!P->Started)
            continue;
        pulse = Pulse(A, p);
        level = MwHdmiPortHpd(A, p, &raw);
        if (raw != P->LastRaw) {
            P->LastRaw = raw;
            MwLinkLog(&P->L, L"Hpd", raw);
        }
        ev[p] = MwPlugStep(&P->Plug, level, pulse, KeQueryInterruptTime(), H->DebounceMs);
        if (ev[p] == MW_PLUG_OUT) {
            MwPlugDone(&P->Plug, FALSE);
            MwLinkLog(&P->L, L"Hpd_Changes", P->Plug.Changes);
            Tell(A, p, FALSE);
        }
    }
    for (ULONG p = 0; p < 2; p++)
        if (ev[p] == MW_PLUG_IN || ev[p] == MW_PLUG_CHECK)
            Arrived(A, &H->Port[p], ev[p], Tell);
    for (ULONG p = 0; p < 2; p++)
        if (H->Port[p].Started)
            ScrambleLook(A, &H->Port[p]);
}

/* ---- the hot plug lines when nobody listens ----
 *
 * Firmware may list GSIV 392 and 393 in GPU0's _CRS; dxgkrnl then connects
 * them whatever Displays4 is. The latch behind them is set by any plug
 * since the firmware started, the lines are level triggered, and with
 * Displays4 0 nobody claimed or masked them: one plug, and the core that
 * takes the interrupt never does anything else. So the latch is cleared and
 * masked at a start before anything else, and again whenever the ISR was
 * called MW_IRQ_IDLE times in a row for nothing. Without the lines nothing
 * is mapped or written. */

void MwHpdLinesQuiet(MW_ADAPTER *A)
{
    PUCHAR grf = A->HpdGrf;

    if (grf == NULL)
        return;
    for (ULONG p = 0; p < 2; p++)
        WRITE_REGISTER_ULONG((volatile ULONG *)(grf + R88H_GRF_SOC_CON2), MW_HPD_QUIET(p));
}

/* From StartDevice, before the display and the GPU, with IrqLines counted.
 * PASSIVE_LEVEL. The mapping stays until RemoveDevice: the ISR uses it. */
void MwHpdLinesStart(MW_ADAPTER *A)
{
    PHYSICAL_ADDRESS pa;

    A->IrqIdle = 0;
    A->HpdLinesOff = FALSE;
    MwLog(A, L"IrqLines", A->IrqLines);
    if (A->Gpu.Soc == NULL || A->Gpu.Soc->Id != MK_SOC_RK3588 || A->IrqLines <= 3)
        return;
    if (A->HpdGrf == NULL) {
        pa.QuadPart = R88H_PA_SYS_GRF;
        A->HpdGrf = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    }
    MwHpdLinesQuiet(A);
}

/* From the ISR, for each interrupt: was it anybody's. */
void MwIrqSeen(MW_ADAPTER *A, BOOLEAN Mine)
{
    if (Mine) {
        A->IrqIdle = 0;
    } else if (InterlockedIncrement(&A->IrqIdle) >= MW_IRQ_IDLE) {
        /* Hot plug goes on by polling; the lines stay masked until the
         * next start (hdmi.c MwHdmiHpdArm). */
        A->IrqIdle = 0;
        InterlockedIncrement(&A->IrqStorms);
        if (A->HpdGrf != NULL) {
            A->HpdLinesOff = TRUE;
            A->Hdmi.HpdIrqOn = FALSE;
            MwHpdLinesQuiet(A);
        }
    }
}

/* ---- the hot plug interrupts (GSIV 392 and 393) ----
 *
 * Only when the firmware lists both behind the GPU's three in GPU0's _CRS;
 * dxgkrnl brings all of them to the one ISR. It wakes the poll thread,
 * which still polls: without the lines nothing is lost but time. */

static KDEFERRED_ROUTINE HpdDpc;

static VOID HpdDpc(_In_ struct _KDPC *Dpc, _In_opt_ PVOID Context, _In_opt_ PVOID A1, _In_opt_ PVOID A2)
{
    MW_ADAPTER *A = (MW_ADAPTER *)Context;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(A1);
    UNREFERENCED_PARAMETER(A2);
    if (A != NULL)
        KeSetEvent(&A->Hdmi.Wake, IO_NO_INCREMENT, FALSE);
}

/* From the ISR. The port's interrupt is masked until the poll thread has
 * looked, so a bouncing connector costs one interrupt a poll. */
BOOLEAN MwHdmiHpdIsr(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    BOOLEAN mine = FALSE;

    if (!H->HpdIrqOn)
        return FALSE;
    InterlockedIncrement(&H->HpdIsrs);
    for (ULONG p = 0; H->HpdIrqOn && p < 2; p++)
        if (H->Port[p].HpdSeen == 0 && MwHdmiHpdLatched(A, p)) {
            MwHdmiHpdArm(A, p, FALSE);
            InterlockedExchange(&H->Port[p].HpdSeen, 1);
            InterlockedIncrement(&H->Port[p].HpdIrqs);
            mine = TRUE;
        }
    if (mine)
        KeInsertQueueDpc(&H->HpdDpc, NULL, NULL);
    InterlockedDecrement(&H->HpdIsrs);
    return mine;
}

/* ---- start and stop ---- */

/* With Four set and the registers mapped, before the poll thread. The
 * monitors that are there now are connected from the start, with their EDID
 * read; nothing is told. */
void MwHdmiPortsStart(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    LARGE_INTEGER t;
    ULONG raw;

    if (!H->Four)
        return;
    for (ULONG p = 0; p < 2; p++) {
        MW_HDMI_PORT *P = &H->Port[p];

        RtlZeroMemory(P, sizeof(*P));
        KeInitializeMutex(&P->Lock, 0);
        MwHdmiPortBlocks(A, p);
        MwHdmiPortAdopt(A, p);
        P->L.Bpc = P->L.BpcWant = 8;
        P->LastRaw = 0xFFFFFFFFu;
        P->SinkEdidGen = 0xFFFFFFFFu;
        P->Child = 0xFFFFFFFFu;
        P->Started = TRUE;
        MwHdmiHpdArm(A, p, FALSE);
        MwHdmiHpdArm(A, p, TRUE);
        P->Plug.Level = MwHdmiPortHpd(A, p, &raw) ? 1 : 0;
    }
    t.QuadPart = -100000;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
    for (ULONG p = 0; p < 2; p++) {
        MW_HDMI_PORT *P = &H->Port[p];
        UCHAR *buf = NULL;
        ULONG len = 0;

        P->Plug.LastEdge = KeQueryInterruptTime();
        /* Not the same twice: the debounce decides. */
        if (P->Plug.Level && MwHdmiPortHpd(A, p, &raw))
            buf = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, MW_EDID_MAX, MW_TAG);
        Lock(&P->Lock);
        if (buf != NULL && !NT_SUCCESS(MwLinkReadEdid(&P->L, buf, MW_EDID_MAX, &len)))
            len = 0;
        Update(A, P, buf, len);
        Unlock(&P->Lock);
        if (buf != NULL) {
            MwPlugDone(&P->Plug, TRUE);
            ExFreePoolWithTag(buf, MW_TAG);
        }
        MwLinkLog(&P->L, L"Hpd_Start", P->Plug.Told);
    }
    KeInitializeDpc(&H->HpdDpc, HpdDpc, A);
    H->HpdIrqOn = A->IrqLines >= 5;
    MwLog(A, L"Hpd_IrqOn", H->HpdIrqOn);
}

/* After the poll thread ended, before the registers are unmapped. What is
 * on the outputs stays there. */
void MwHdmiPortsStop(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;

    if (!H->Four)
        return;
    H->HpdIrqOn = FALSE;
    KeMemoryBarrier();
    while (H->HpdIsrs != 0)
        YieldProcessor();
    KeFlushQueuedDpcs();
    for (ULONG p = 0; p < 2; p++) {
        MW_HDMI_PORT *P = &H->Port[p];

        if (!P->Started)
            continue;
        MwHdmiHpdArm(A, p, FALSE);
        Lock(&P->Lock);
        P->Started = FALSE;
        Unlock(&P->Lock);
        MwLinkLog(&P->L, L"ModeSets", P->ModeSets);
        MwLinkLog(&P->L, L"ModeSetFails", P->ModeSetFails);
        MwLinkLog(&P->L, L"Hpd_Irqs", (ULONG)P->HpdIrqs);
    }
}

/* ---- what the DDIs ask ---- */

ULONG MwHdmiPortModes(MW_ADAPTER *A, ULONG Port, MW_TIMING *Out)
{
    MW_HDMI *H = &A->Hdmi;
    MW_HDMI_PORT *P;
    ULONG n;

    if (!H->Four || Port > 1)
        return 0;
    P = &H->Port[Port];
    Lock(&H->StateLock);
    n = P->ModeCount;
    RtlCopyMemory(Out, P->Modes, n * sizeof(MW_TIMING));
    Unlock(&H->StateLock);
    return n != 0 ? n : MwHdmiModes(NULL, 0, H->ResMaxPixels, Out, MW_HDMI_MODES);
}

ULONG MwHdmiPortEdid(MW_ADAPTER *A, ULONG Port, UCHAR *Buf, ULONG Max)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG n;

    if (!H->Four || Port > 1)
        return 0;
    Lock(&H->StateLock);
    n = min(H->Port[Port].EdidSize, Max);
    RtlCopyMemory(Buf, H->Port[Port].Edid, n);
    Unlock(&H->StateLock);
    return n;
}

/* T is on the wire, as this monitor would get it now. From the commit,
 * which is also the one that sets modes. */
BOOLEAN MwHdmiPortSame(MW_ADAPTER *A, ULONG Port, const MW_TIMING *T)
{
    const MW_HDMI_PORT *P = &A->Hdmi.Port[Port & 1];

    return A->Hdmi.Four && P->Live && !P->Stale && MwTimingEqual(&P->Wire, T) &&
           MwDeepBpc(T, P->L.DeepMaxKhz) == P->L.BpcWant;
}
