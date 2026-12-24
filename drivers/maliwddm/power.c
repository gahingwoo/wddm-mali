// SPDX-License-Identifier: GPL-2.0
/*
 * power.c - DxgkDdiSetPowerState: display off, shutdown, and with the
 * setting PowerResume a hibernation and back (docs/dev/POWER.md).
 *
 * The contract (Microsoft Learn):
 *
 *   DxgkDdiSetPowerState
 *     https://learn.microsoft.com/windows-hardware/drivers/ddi/dispmprt/nc-dispmprt-dxgkddi_set_power_state
 *     D1 to D3: save what D0 needs, then the device goes to that state. D0:
 *     restore it. It should never fail. A child that is no longer connected
 *     may still be named. At D0 ActionType is not to be relied on: the D3's
 *     action is remembered here (PwAction), and what the hardware lost is
 *     asked of the hardware. An adapter that is the POST device is not
 *     powered down for a hibernation: the context is saved and the bus
 *     driver powers it down, so that the hibernation's progress can still
 *     be drawn. That is why D3 leaves the outputs lit, on the firmware's
 *     framebuffer without translation, as it always did.
 *     At D0 (WDDM 1.2 and later) DxgkCbAcquirePostDisplayOwnership says
 *     what the firmware and the loader set; on failure no mode is assumed.
 *   DxgkCbAcquirePostDisplayOwnership
 *     https://learn.microsoft.com/windows-hardware/drivers/ddi/dispmprt/nc-dispmprt-dxgkcb_acquire_post_display_ownership
 *     May be called from SetPowerState at D0 after a hibernation, in that
 *     call's context. Width 0: no POST display information.
 *   Providing seamless state transitions in WDDM 1.2 and later
 *     https://learn.microsoft.com/windows-hardware/drivers/display/seamless-state-transitions-in-wddm-1-2-and-later
 *     After a hibernation Windows starts the adapter with SetPowerState
 *     (DISPLAY_ADAPTER_HW_ID), not StartDevice: nothing StartDevice reads
 *     from the hardware is read again unless it is done here.
 *   Threading and synchronization level three
 *     https://learn.microsoft.com/windows-hardware/drivers/display/threading-and-synchronization-third-level
 *     SetPowerState is called with one thread in the driver, the hardware
 *     idle, no DMA buffer in the driver or the scheduler, and video memory
 *     evicted to system memory; only QueryAdapterInfo may run beside it.
 *     So nothing is submitted while the GPU is down, and dxgkrnl pages its
 *     allocations in again afterwards through the ordinary paging path
 *     (memory.c), into page tables that are memory and came back with it.
 *
 * Without the setting (0, the default) every register write is what it was
 * before this file: the children and the adapter below are the old
 * MwSetPowerState, moved. No capability is announced for the setting: WDDM
 * has none for hibernation (DXGK_DRIVERCAPS has SupportRuntimePowerManage-
 * ment for D3 while the system runs, which this is not, and it stays 0).
 *
 * Trace: PowerResume (the setting), Pw_Action (the D3's POWER_ACTION),
 * Pw_Step (the last step, power_calc.h), Pw_GpuDowns, Pw_GpuUps, Pw_GpuUp,
 * Pw_GpuFails, Pw_GpuId, Pw_GpuCut (chains ended at D3), Pw_GpuClk, Pw_Fb
 * (0 the firmware's screen as at the start, 1 changed, 2 none), Pw_FbW,
 * Pw_FbH, Pw_Relit (outputs set again or reported gone to be set again),
 * Pw_RelitFails.
 */
#include "maliwddm.h"
#include "power_calc.h"

C_ASSERT(MW_PW_GPU == 0x1u && MW_PW_DISPLAY == 0x2u);

void MwPowerSettings(MW_ADAPTER *A)
{
    A->PwSetting = MwSetting(A, L"PowerResume", 0) & (MW_PW_GPU | MW_PW_DISPLAY);
    A->PwDown = A->PwDead = A->PwAdapterD3 = FALSE;
    A->PwAction = 0;
    A->PwClk = 0;
    A->PwDowns = A->PwUps = A->PwCut = A->PwGpuFails = 0;
    A->PwFbChanged = A->PwNoFb = A->PwRelit = A->PwRelitFails = 0;
    A->PwSteps = 0;
    A->PwPlugHold = 0;
    /* How long after D0 a monitor reported gone stays gone (hpd.c). */
    A->PwReplugMs = MwSetting(A, L"PowerResumeReplugMs", 2000);
    if (A->PwReplugMs > 30000)
        A->PwReplugMs = 30000;
    RtlZeroMemory(&A->PwFb, sizeof(A->PwFb));
    MwLog(A, L"PowerResume", A->PwSetting);
}

/* The adapter itself leaving D0 for a shutdown, a restart or sleep:
 * scan-out off and the IOMMU no longer translating, so the firmware, the
 * bugcheck screen or the next driver finds the VOP2 reading the framebuffer
 * at its physical address (scanout.c). As before PowerResume. */
static void DisplayDown(MW_ADAPTER *a)
{
    MwR68IrqStop(a);            /* RK3566: the VOP2's interrupt (rk356x.c) */
    MwVxStop(a);                /* cursor windows and LUTs off first */
    /* No clock switch while the adapter is out of D0 (r88dvfs.c). */
    MwR88DvfsPower(a, FALSE);
    MwScanPower(a, FALSE);
}

static void DisplayUp(MW_ADAPTER *a)
{
    MwR88DvfsPower(a, TRUE);
    MwScanPower(a, TRUE);
    MwR68IrqStart(a);
    MwVxCommitted(a);
}

static void Step(MW_ADAPTER *A, ULONG S)
{
    MwLog(A, L"Pw_Step", S);
}

static void AdapterDown(MW_ADAPTER *A, POWER_ACTION Action)
{
    if (A->PwAdapterD3)
        return;                 /* D1, then D3: once */
    A->PwAction = (UCHAR)Action;
    MwLog(A, L"Pw_Action", (ULONG)Action);
    Step(A, MW_PW_S_IRQ_OFF);
    DisplayDown(A);
    Step(A, MW_PW_S_FW_WINDOW);
    if (A->PwSetting & MW_PW_GPU) {
        MwGpuPowerDown(A);
        Step(A, MW_PW_S_GPU_DOWN);
    }
    A->PwAdapterD3 = TRUE;
    Step(A, MW_PW_S_D3);
}

#if !MW_RENDER_ONLY
/* What the firmware left, and the display on it again. */
static void DisplayBack(MW_ADAPTER *A)
{
    DXGK_DISPLAY_INFORMATION d;
    /* The firmware's framebuffer as the start found it: A->Fb follows the
     * mode once the driver sets one (hpd.c UseFb). */
    const DXGK_DISPLAY_INFORMATION *f = A->Hdmi.FwFb.Width != 0 ? &A->Hdmi.FwFb : &A->Fb;
    MW_PW_FB now, start;
    NTSTATUS st = STATUS_NOT_SUPPORTED;
    ULONG fb;

    RtlZeroMemory(&d, sizeof(d));
    if (A->Dxgk.DxgkCbAcquirePostDisplayOwnership != NULL)
        st = A->Dxgk.DxgkCbAcquirePostDisplayOwnership(A->Dxgk.DeviceHandle, &d);
    now.Width = d.Width;
    now.Height = d.Height;
    now.Pitch = d.Pitch;
    now.Pa = (ULONG64)d.PhysicAddress.QuadPart;
    start.Width = f->Width;
    start.Height = f->Height;
    start.Pitch = f->Pitch;
    start.Pa = (ULONG64)f->PhysicAddress.QuadPart;
    fb = MwPwFbState(NT_SUCCESS(st), &now, &start);
    A->PwFb = d;
    if (fb == MW_PW_FB_CHANGED)
        A->PwFbChanged++;
    if (fb == MW_PW_FB_NONE)
        A->PwNoFb++;
    Step(A, MW_PW_S_FB);
    MwLog(A, L"Pw_Fb", fb);
    MwLog(A, L"Pw_FbW", d.Width);
    MwLog(A, L"Pw_FbH", d.Height);
    MwScanPowerLost(A);
    Step(A, MW_PW_S_MMU);
    MwR88DvfsPower(A, TRUE);
    MwScanPower(A, TRUE);
    Step(A, MW_PW_S_WINDOW);
    MwR68IrqStart(A);
    Step(A, MW_PW_S_IRQ_ON);
    /* Before the cursor and the gamma tables, which are applied to the
     * ports as they are (hpd.c: HDMI goes and comes back, DP is set). */
    A->PwRelit += MwHpdPowerBack(A, fb != MW_PW_FB_SAME);
    Step(A, MW_PW_S_OUTPUTS);
    MwVxCommitted(A);
    Step(A, MW_PW_S_EXTRAS_ON);
    MwBacklightRestore(A);
    Step(A, MW_PW_S_BACKLIGHT);
    MwLog(A, L"Pw_Relit", A->PwRelit);
    MwLog(A, L"Pw_RelitFails", A->PwRelitFails);
}
#endif

static void AdapterUp(MW_ADAPTER *A)
{
    if (!A->PwAdapterD3) {
        DisplayUp(A);           /* a D0 with no D3 before it: as before */
        return;
    }
    A->PwAdapterD3 = FALSE;
    /* The GPU first: when dxgkrnl's scheduler runs again the queue does. */
    if (A->PwSetting & MW_PW_GPU) {
        MwGpuPowerUp(A);
        Step(A, MW_PW_S_GPU_UP);
    }
#if !MW_RENDER_ONLY
    if (A->PwSetting & MW_PW_DISPLAY)
        DisplayBack(A);
    else
#endif
        DisplayUp(A);
    Step(A, MW_PW_S_D0);
}

/* The child's power is the panel's: its backlight goes off with it
 * (backlight.c; nothing happens on HDMI). The adapter: above. */
NTSTATUS MwPowerState(MW_ADAPTER *a, ULONG Uid, DEVICE_POWER_STATE State, POWER_ACTION Action)
{
    /* DisplayOffSignal: the output's own signal (hpd.c). */
    if (Uid != DISPLAY_ADAPTER_HW_ID && a != NULL && MwHpdOutputPower(a, Uid, State == PowerDeviceD0))
        return STATUS_SUCCESS;
    if (Uid != DISPLAY_ADAPTER_HW_ID && a != NULL && a->Hdmi.R88 && MwDualOn(a))
        MwHpdChildPower(a, Uid, State == PowerDeviceD0);    /* RK3588 HdmiExtend: the panel's child only */
    else if (Uid != DISPLAY_ADAPTER_HW_ID)
        MwBacklightPower(a, State == PowerDeviceD0);
    else if (a != NULL && a->PwSetting != 0) {
        if (State != PowerDeviceD0)
            AdapterDown(a, Action);
        else
            AdapterUp(a);
        MwLog(a, L"AdapterPowerState", (ULONG)State);
    } else if (a != NULL) {
        if (State != PowerDeviceD0) {
            MwR68IrqStop(a);            /* RK3566: the VOP2's interrupt (rk356x.c) */
            MwVxStop(a);                /* cursor windows and LUTs off first */
        }
        /* No clock switch while the adapter is out of D0 (r88dvfs.c). */
        MwR88DvfsPower(a, State == PowerDeviceD0);
        MwScanPower(a, State == PowerDeviceD0);
        if (State == PowerDeviceD0) {
            MwR68IrqStart(a);
            MwVxCommitted(a);
        }
        MwLog(a, L"AdapterPowerState", (ULONG)State);
    }
    return STATUS_SUCCESS;
}
