// SPDX-License-Identifier: GPL-2.0
/* What command.c and memory.c do for the display, cut out of them
 * (tests/kmd-fuzz/cut.py): flips copied, the vsync, a primary described. */
#include "host.h"

#define MW_POLL_MS 2
static VOID VsyncExCallback(PEX_TIMER Timer, PVOID Context);
static LONGLONG VsyncWant(const MW_ADAPTER *A);
static void ShowPrimary(MW_ADAPTER *A, MW_ALLOCATION *P);
static VOID VsyncDpc(PKDPC Dpc, PVOID Context, PVOID Arg1, PVOID Arg2);
void MwRing(ULONG Code, ULONG64 A, ULONG64 B) { }
void MwVsyncLogQueue(MW_ADAPTER *A) { }
#include "vsync_calc.h"
#include "cmd.inc"

LONG64 ExTimerDue;
void ExSetTimer(PEX_TIMER t, LONG64 due, LONG64 period, EXT_SET_PARAMETERS *p) { ExTimerDue = (LONG64)Now - due; }

NTSTATUS MwCopyThreadStart(MW_ADAPTER *A)
{
    HANDLE h;
    A->CopyStop = FALSE;
    A->VsyncMode = 1;
    A->VsyncEx = (PEX_TIMER)16;
    KeInitializeEvent(&A->CopyEvent, SynchronizationEvent, FALSE);
    PsCreateSystemThread(&h, 0, NULL, NULL, NULL, CopyThread, A);
    A->CopyThread = h;
    return STATUS_SUCCESS;
}
void MwCopyThreadStop(MW_ADAPTER *A)
{
    (void)MwControlInterrupt(A, DXGK_INTERRUPT_CRTC_VSYNC, FALSE);
    A->CopyStop = TRUE;
    KeSetEvent(&A->CopyEvent, 0, FALSE);
    KeWaitForSingleObject(A->CopyThread, 0, 0, FALSE, NULL);
    A->CopyThread = NULL;
}
int SteadyClock;
/* Ms of vsync ticks with the copy thread running behind them. */
void RunVsync(ULONG Ms)
{
    ULONG64 end = Now + Ms * 10000ull;
    if (!Ad->VsyncOn)
        (void)MwControlInterrupt(Ad, DXGK_INTERRUPT_CRTC_VSYNC, TRUE);
    while (ExTimerDue != 0 && (ULONG64)ExTimerDue <= end) {
        Now = max(Now, (ULONG64)ExTimerDue);
        ExTimerDue = 0;
        VsyncExCallback(NULL, Ad);
        if (Ad->CopyEvent.Signalled) {
            SteadyClock *= 2;           /* the poll thread's 200 ms are not the copy thread's */
            Pump(1);
            SteadyClock /= 2;
        }
    }
    Now = end;
}
