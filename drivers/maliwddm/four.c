// SPDX-License-Identifier: GPL-2.0
/*
 * Displays4 (RK3588): up to four displays at once, each connector an output
 * of its own with a VidPN source for it: the DSI panel, HDMI1 and HDMI2
 * (ports 0 and 1 here) and USB-C DisplayPort. docs/dev/FOUR-DISPLAYS.md.
 *
 * Hdmi.Out[] says for each output which child it is, which port and window
 * it is on now, its own framebuffer and the timing on the wire; Hdmi.Set is
 * what the last commit asked for. A commit goes from one to the other
 * (Go): the sources that change let go of their windows, the ports that go
 * away are parked, the others are set one at a time, the sources are bound
 * again. An output whose mode stays is not touched, and while one port is
 * set the flips of the others go on (Hdmi.Busy is a mask of ports here).
 * When an output cannot be set the commit fails and everything goes back
 * to the arrangement there was.
 *
 * What does the work: hdmiport.c each HDMI port, dp.c DisplayPort, hpd.c
 * what Windows is told, scanout.c the flips. The arithmetic is in
 * four_calc.h. The panel is never moved nor retimed; only its window and
 * backlight go on and off.
 *
 * Trace: D4_*.
 */
#include "maliwddm.h"
#include "four.h"

#define VW(H, Off, V)   WRITE_REGISTER_ULONG((PULONG)((H)->Vop + (Off)), (V))
#define VR(H, Off)      READ_REGISTER_ULONG((PULONG)((H)->Vop + (Off)))

static void Lock(PKMUTEX M)
{
    KeWaitForSingleObject(M, Executive, KernelMode, FALSE, NULL);
}

static void Unlock(PKMUTEX M)
{
    KeReleaseMutex(M, FALSE);
}

/* Flips to port Vp's window held off, and let go again (scanout.c). */
static void Hold(MW_HDMI *H, ULONG Vp)
{
    InterlockedOr(&H->Busy, (LONG)(1u << Vp));
}

static void Free(MW_HDMI *H, ULONG Vp)
{
    InterlockedAnd(&H->Busy, ~(LONG)(1u << Vp));
}

static BOOLEAN IsHdmi(ULONG O)
{
    return O == MW_OUT_HDMI0 || O == MW_OUT_HDMI1;
}

/* Is the output driven now. DP can stop by itself (hpd.c DpPoll). */
static BOOLEAN Live(MW_HDMI *H, ULONG O)
{
    return H->Out[O].Live && (O != MW_OUT_DP || H->Dp.Live);
}

/* The overlay next to a panel on VP2: VP0 and VP1 as HdmiExtend and UsbcDp
 * have them. 0, or why not (D4_MixOff). */
static ULONG PanelMix(MW_HDMI *H, ULONG Win, mwh_u32 *PortSel, mwh_u32 *LayerSel)
{
    mwh_u32 ps = VR(H, R88H_OVL_PORT_SEL), ls = VR(H, R88H_OVL_LAYER_SEL), p1 = ps, l1 = ls, p2 = ps, l2 = ls;
    unsigned e = 4, why = MwR88DualMix(ps, ls, Win, &e, &p1, &l1);

    if (why == MW_R88_DUAL_OK && e == 0)
        why = MwR88DpMix(p1, l1, R88D_ESMART, &p2, &l2) ? 0x10u : 0;
    else
        why |= 0x20;
    if (PortSel != NULL)
        *PortSel = why == 0 ? p2 : ps;
    if (LayerSel != NULL)
        *LayerSel = why == 0 ? l2 : ls;
    return why;
}

/* ---- what the firmware, or the last start, left ----
 *
 * From MwR88Settings, with the blocks mapped and powered. Reads only. The
 * outputs that run, the port of each (DSP_IF_EN), the window dxgkrnl's
 * framebuffer is on, and the panel's port, window and framebuffer. After a
 * restart of the adapter dxgkrnl's framebuffer can be an external output's
 * while the panel is on, or off: the panel's is then what its window points
 * at, the firmware's memory as ever. FALSE: the start goes on as without
 * Displays4. Trace: D4_IfEn, D4_Lit (a byte an output, 0xFF off),
 * D4_PanelVp, D4_Off (3 nothing runs, 4 the framebuffer is on no window,
 * 5 the panel's window was not found, 6 two outputs on one port: the
 * firmware's Duplicate Output, or every output lit for want of a monitor,
 * 7 no port for others next to the panel on VP2; and from MwFourReserve
 * 8 no monitor at all, 9 no memory for a framebuffer). */
BOOLEAN MwFourFind(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG fb = A->Fb.PhysicAddress.LowPart, ps, win = 4, pwin = 4, why = 0, b, w;
    mwh_u8 vp[MW_FOUR_OUTS];
    unsigned mipi = 0;

    H->R88IfEn = VR(H, R88H_DSP_IF_EN);
    H->R88IfCtrl = VR(H, R88H_DSP_IF_CTRL);
    ps = VR(H, R88H_OVL_PORT_SEL);
    MwFourLit(H->R88IfEn, vp, &mipi);
    MwLog(A, L"D4_IfEn", H->R88IfEn);
    MwLog(A, L"D4_PortSel", ps);
    MwLog(A, L"D4_LayerSel", VR(H, R88H_OVL_LAYER_SEL));
    MwLog(A, L"D4_Lit", vp[0] | (ULONG)vp[1] << 8 | (ULONG)vp[2] << 16 | (ULONG)vp[3] << 24);
    RtlZeroMemory(H->Out, sizeof(H->Out));
    for (ULONG o = 0; o < MW_OUTS; o++) {
        H->Out[o].Vp = vp[o];
        H->Out[o].Win = MW_OUT_NONE;
    }
    H->R88Dsi = vp[MW_OUT_PANEL] != MW_FOUR_NONE;
    H->FourPanelVp = vp[MW_OUT_PANEL];
    MwLog(A, L"D4_PanelVp", H->FourPanelVp);
    for (ULONG n = 0; n < 4; n++) {
        ULONG port = (ps >> R88H_PORT_SEL_ESMART_SHIFT(n)) & 3;
        BOOLEAN on = (VR(H, R88H_ESMART(n) + R88H_WIN_REGION0_CTRL) & 1) != 0;
        if (on && VR(H, R88H_ESMART(n) + R88H_WIN_YRGB_MST) == fb && win == 4)
            win = n;
        for (ULONG o = 0; o < MW_OUTS; o++)
            if (on && H->Out[o].Vp == port && H->Out[o].Win == MW_OUT_NONE)
                H->Out[o].Win = n;
        if (H->R88Dsi && port == H->FourPanelVp && (on || pwin == 4) && (n >= 2 || on))
            pwin = n;
    }
    if (vp[0] == MW_FOUR_NONE && vp[1] == MW_FOUR_NONE && vp[2] == MW_FOUR_NONE && vp[3] == MW_FOUR_NONE)
        why = 3;
    else if (win == 4)
        why = 4;
    else if (H->R88Dsi && pwin == 4)
        why = 5;
    for (ULONG o = 1; why == 0 && o < MW_OUTS; o++)
        for (ULONG q = 0; q < o; q++)
            if (vp[o] != MW_FOUR_NONE && vp[o] == vp[q])
                why = 6;
    if (why == 0 && H->FourPanelVp == 2 && PanelMix(H, pwin, NULL, NULL) != 0)
        why = 7;
    MwLog(A, L"D4_Off", why);
    if (why != 0)
        return FALSE;
    H->R88Win = win;
    H->FourPanelWin = H->R88Dsi ? pwin : 2;
    H->R88FwVp = H->R88Dsi ? H->FourPanelVp : (ps >> R88H_PORT_SEL_ESMART_SHIFT(win)) & 3;
    H->R88FwKind = H->R88Dsi ? MW_R88_FW_DSI : H->Out[MW_OUT_HDMI1].Vp != MW_FOUR_NONE ? MW_R88_FW_HDMI1 : MW_R88_FW_HDMI0;
    H->R88FwPort = H->R88Dsi ? mipi : H->R88FwKind == MW_R88_FW_HDMI1;
    b = R88H_VP(H->R88FwVp);
    w = R88H_ESMART(H->R88Dsi ? pwin : win);
    RtlZeroMemory(&H->R88Snap, sizeof(H->R88Snap));
    H->R88Snap.IfEn = H->R88IfEn;
    H->R88Snap.IfCtrl = H->R88IfCtrl;
    H->R88Snap.DspCtrl = VR(H, b + R88H_VP_DSP_CTRL) & ~R88H_DSP_STANDBY;
    H->R88Snap.HTotalHsEnd = VR(H, b + R88H_VP_HTOTAL_HS_END);
    H->R88Snap.HActStEnd = VR(H, b + R88H_VP_HACT_ST_END);
    H->R88Snap.VTotalVsEnd = VR(H, b + R88H_VP_VTOTAL_VS_END);
    H->R88Snap.VActStEnd = VR(H, b + R88H_VP_VACT_ST_END);
    H->R88Snap.WinCtrl = VR(H, w + R88H_WIN_REGION0_CTRL);
    H->R88Snap.WinVir = VR(H, w + R88H_WIN_VIR);
    H->R88Snap.WinAct = VR(H, w + R88H_WIN_ACT_INFO);
    H->R88Snap.WinDsp = VR(H, w + R88H_WIN_DSP_INFO);
    H->R88HdmiVp = MW_OUT_NONE;         /* nothing of the one-output path (hdmi.c) */
    H->R88ExtWin = 4;
    H->R88DualWhy = 0xFF;
    H->R88PanelD3 = FALSE;
    /* The panel's framebuffer: dxgkrnl's, or where the window points. */
    if (H->R88Dsi) {
        MW_OUT *p = &H->Out[MW_OUT_PANEL];
        p->Win = pwin;
        H->FourPanelW = (H->R88Snap.WinAct & 0xFFFF) + 1;
        H->FourPanelH = (H->R88Snap.WinAct >> 16) + 1;
        H->FourPanelPitch = H->R88Snap.WinVir * 4;
        p->FbPa.QuadPart = VR(H, w + R88H_WIN_YRGB_MST);
        p->FbBytes = (SIZE_T)H->FourPanelPitch * H->FourPanelH;
        MwLog(A, L"D4_PanelFb", p->FbPa.LowPart);
        MwLog(A, L"D4_Panel", H->FourPanelW << 16 | (H->FourPanelH & 0xFFFF));
    }
    return TRUE;
}

/* ---- settings and framebuffers ---- */

/* From MwHpdSettings, before MwR88Settings: Displays4, by default 1 on the
 * TaishanPi 4M and 0 elsewhere. */
BOOLEAN MwFourWanted(MW_ADAPTER *A, ULONG Level)
{
    BOOLEAN on = Level >= 3 && MwSetting(A, L"Displays4", A->Tspi4m ? 1 : 0) == 1;

    MwLog(A, L"D4_Setting", on);
    return on;
}

/* From MwHpdSettings, after it: what the older settings mean here. */
void MwFourSettings(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG mhz = MwSetting(A, L"Displays4MaxMHz", MW_FOUR_BUDGET_KHZ / 1000), dp;

    H->ExtendSetting = TRUE;
    H->Exclusive = FALSE;
    /* USB-C as without Displays4 (needs rkusbcpd) unless Displays4 was asked
     * for. */
    dp = MwSetting(A, L"UsbcDp", A->UsbcPort || MwSetting(A, L"Displays4", 0) == 1 ? 2 : 0);
    H->Dp.Setting = dp != 0;
    H->Dp.HotPlug = dp == 2;
    H->FourBudget = (mhz < 100 ? 100 : mhz > 4000 ? 4000 : mhz) * 1000;
    MwLog(A, L"D4_BudgetMHz", H->FourBudget / 1000);
}

static ULONG RamMb(void)
{
    PPHYSICAL_MEMORY_RANGE r = MmGetPhysicalMemoryRanges();
    ULONG64 n = 0;

    if (r == NULL)
        return 0;
    for (ULONG i = 0; r[i].NumberOfBytes.QuadPart != 0; i++)
        n += (ULONG64)r[i].NumberOfBytes.QuadPart;
    ExFreePool(r);
    return (ULONG)(n >> 20);
}

/* Without the panel: is there a monitor to show anything on. With none
 * Windows would have no display at all, where the driver without Displays4
 * keeps one, on the picture the firmware has (hpd.c R88Assumed). DP counts
 * when the firmware lit it and the sink answers. HDMI on another port than
 * VP2 is what an earlier start of four.c left, or the four display firmware:
 * the other way does not take that, and here a monitor plugged in later
 * works. */
static BOOLEAN AnyMonitor(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG raw;

    if (H->R88Dsi || MwHdmiPortHpd(A, 0, &raw) || MwHdmiPortHpd(A, 1, &raw))
        return TRUE;
    for (ULONG o = MW_OUT_HDMI0; o <= MW_OUT_HDMI1; o++)
        if (H->Out[o].Vp != MW_OUT_NONE && H->Out[o].Vp != R88H_FW_VP)
            return TRUE;
    if (H->Dp.Setting && H->Out[MW_OUT_DP].Vp != MW_OUT_NONE && MwDpStart(A) && MwDpSinkThere(A))
        return TRUE;
    MwDpUnmap(A);
    return FALSE;
}

/* From MwHpdReserve: a framebuffer for each external output (MwFourFbPixels
 * for the sizes), those with a monitor first. An output without one takes
 * no mode and is never reported connected; the others work. The panel's is
 * the firmware's, mapped here when dxgkrnl's is another. A failure: nothing
 * is held, and the start goes on as without Displays4. Trace: D4_RamMb,
 * D4_Fb1 to D4_Fb3 (HDMI0, HDMI1, DP: KB, 0 none), D4_Off. */
NTSTATUS MwFourReserve(MW_ADAPTER *A)
{
    static const PCWSTR name[MW_OUTS] = { L"D4_Fb0", L"D4_Fb1", L"D4_Fb2", L"D4_Fb3" };
    MW_HDMI *H = &A->Hdmi;
    PHYSICAL_ADDRESS lo, hi;
    ULONG order[3], n = 0, ram = RamMb(), raw, got = 0;
    MW_OUT *p = &H->Out[MW_OUT_PANEL];

    if (!AnyMonitor(A)) {
        MwLog(A, L"D4_Off", 8);
        RtlZeroMemory(H->Out, sizeof(H->Out));
        return STATUS_NOT_FOUND;
    }
    lo.QuadPart = 0;
    hi.QuadPart = 0xFFFFFFFFll;
    MwLog(A, L"D4_RamMb", ram);
    MwFbKeepStart(A);
    if (H->R88Dsi) {
        if (p->FbPa.LowPart == A->Fb.PhysicAddress.LowPart)
            p->FbVa = A->FbVa;
        else
            p->FbVa = (PUCHAR)MmMapIoSpaceEx(p->FbPa, p->FbBytes, PAGE_READWRITE | PAGE_WRITECOMBINE);
        H->FourPanelMapped = p->FbVa != A->FbVa;
    }
    for (ULONG pass = 0; pass < 2; pass++)
        for (ULONG o = MW_OUT_HDMI0; o <= MW_OUT_DP; o++) {
            BOOLEAN there = o == MW_OUT_DP ? H->Out[o].Vp != MW_OUT_NONE : MwHdmiPortHpd(A, o - MW_OUT_HDMI0, &raw);
            if ((o != MW_OUT_DP || H->Dp.Setting) && there == (pass == 0))
                order[n++] = o;
        }
    for (ULONG i = 0; i < n; i++) {
        MW_OUT *o = &H->Out[order[i]];
        ULONG px;
        /* The buffers of the last start first: they are not given up for a
         * larger one, only when none of the sizes can be had. */
        for (ULONG give = 0; o->FbVa == NULL && give < 2; give++) {
            H->KeepTight = give == 0;
            for (ULONG t = 0; o->FbVa == NULL && (px = MwFourFbPixels(t, H->ResMaxPixels, i, ram)) != 0; t++) {
                SIZE_T bytes = ((SIZE_T)px * 4 + PAGE_SIZE - 1) & ~((SIZE_T)PAGE_SIZE - 1);
                o->FbVa = MwFbKeepAlloc(A, bytes, lo, hi, &o->FbPa);
                o->FbBytes = o->FbVa != NULL ? bytes : 0;
            }
        }
        H->KeepTight = FALSE;
        if (o->FbVa != NULL) {
            RtlZeroMemory(o->FbVa, o->FbBytes);
            got++;
        } else if (o->Win < 4) {
            /* A restart: the one it still shows. */
            o->FbVa = MwFbKeepShown(A, VR(H, R88H_ESMART(o->Win) + R88H_WIN_YRGB_MST), &o->FbPa, &o->FbBytes);
            got += o->FbVa != NULL;
        }
        MwLog(A, name[order[i]], (ULONG)(o->FbBytes >> 10));
    }
    H->Dp.ResBytes = H->Out[MW_OUT_DP].FbBytes;         /* dp.c's limit for its modes */
    if (got != 0) {
        MwFbKeepTrim(A);
        return STATUS_SUCCESS;
    }
    if (H->FourPanelMapped)
        MmUnmapIoSpace(p->FbVa, p->FbBytes);
    H->FourPanelMapped = FALSE;
    MwDpUnmap(A);
    RtlZeroMemory(H->Out, sizeof(H->Out));
    MwLog(A, L"D4_Off", 9);
    return STATUS_INSUFFICIENT_RESOURCES;
}

/* ---- start ---- */

/* ACLK_VOP_ROOT in MHz (CLKSEL_CON(110): mux 7:5, 0 GPLL, 1 CPLL; divider
 * 4:0), 0 when it is on another parent. */
static ULONG AclkMhz(MW_HDMI *H)
{
    ULONG v = READ_REGISTER_ULONG((PULONG)(H->Cru + R88H_CRU_CLKSEL(110)));
    ULONG mux = (v >> 5) & 7, khz = mux == 0 ? R88D_GPLL_KHZ : mux == 1 ? R88D_CPLL_KHZ : 0;

    return khz / ((v & 0x1F) + 1) / 1000;
}

/* From MwHpdStart, with the registers mapped: the children, the sources,
 * the panel's timing, what runs. Children in the order of Out[]: the panel
 * is child 0 as without Displays4. TRUE: Displays4 runs. */
void MwFourStart(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    MW_OUT *p = &H->Out[MW_OUT_PANEL];
    ULONG n = 0, ext = 0, aclk = AclkMhz(H);

    H->Dsi = H->R88Dsi;
    H->Busy = 0;
    H->FourMixOn = FALSE;
    H->PanelVp = H->Dsi && (VR(H, R88H_ESMART(H->FourPanelWin) + R88H_WIN_REGION0_CTRL) & 1) ? MW_PANEL_VP2 : MW_PANEL_OFF;
    /* The overlay for this board state: all four ports, or VP0 and VP1
     * next to a panel on VP2 as HdmiExtend and UsbcDp have them. */
    if (H->FourPanelVp == 2) {
        mwh_u32 ps, ls;
        ULONG why = PanelMix(H, H->FourPanelWin, &ps, &ls);
        MwLog(A, L"D4_MixOff", why);
        H->FourPorts = why == 0 ? 2 : 0;
        H->R88MixPortSel = ps;
        H->R88MixLayerSel = ls;
    } else {
        mwh_u32 ps, ls;
        MwFourOverlay(H->FourPanelWin, &ps, &ls);
        H->R88MixPortSel = ps;
        H->R88MixLayerSel = ls;
        H->FourPorts = 3;
    }
    H->FourMixOn = VR(H, R88H_OVL_PORT_SEL) == H->R88MixPortSel && VR(H, R88H_OVL_LAYER_SEL) == H->R88MixLayerSel;
    MwLog(A, L"D4_Ports", H->FourPorts);
    MwLog(A, L"D4_AclkMHz", aclk);

    if (H->Dsi) {
        /* The panel's mode as display.c makes it up for the firmware's
         * framebuffer (60 Hz exactly), whatever dxgkrnl's is now. */
        A->TimingTotalW = H->FourPanelW + 280;
        A->TimingTotalH = H->FourPanelH + 45;
        A->TimingPixelRate = A->TimingTotalW * A->TimingTotalH * 60;
        RtlZeroMemory(&H->FwTiming, sizeof(H->FwTiming));
        H->FwTiming.Clock = A->TimingPixelRate / 1000;
        H->FwTiming.HDisplay = (mwh_u16)H->FourPanelW;
        H->FwTiming.VDisplay = (mwh_u16)H->FourPanelH;
        H->FwTiming.HTotal = (mwh_u16)A->TimingTotalW;
        H->FwTiming.VTotal = (mwh_u16)A->TimingTotalH;
        H->FwTiming.Fw = 1;
        H->HavePanel = MwR88PanelTiming(A, &H->Panel);
        /* Its real pixel clock, for the budget: its totals at 60 Hz. */
        H->FourPanelKhz = (H->R88Snap.HTotalHsEnd >> 16) * (H->R88Snap.VTotalVsEnd >> 16) * 60 / 1000;
        MwLog(A, L"D4_PanelKhz", H->FourPanelKhz);
        p->Present = TRUE;
        p->Child = n++;
    }
    H->Switch = H->Expose = TRUE;
    H->ActiveTarget = 0;
    H->WireKind = 0;
    MwHdmiPortsStart(A);
    for (ULONG o = MW_OUT_HDMI0; o <= MW_OUT_HDMI1; o++) {
        H->Out[o].Present = TRUE;
        H->Out[o].Child = n;
        H->Port[o - MW_OUT_HDMI0].Child = n++;
        ext++;
    }
    H->Dp.On = FALSE;
    if (H->Dp.Setting && (MwDpStart(A) || H->Dp.HotPlug)) {
        H->Dp.On = TRUE;
        H->Dp.Connected = MwDpSinkThere(A);
        H->Out[MW_OUT_DP].Present = TRUE;
        H->Out[MW_OUT_DP].Child = n++;
        ext++;
    }
    H->Children = n;
    /* A source for every output that can be on at once. */
    H->Sources = (H->Dsi ? 1 : 0) + min(ext, H->FourPorts);
    if (aclk != 0 && aclk < 500 && H->Sources > 3)
        H->Sources = 3;                 /* too slow a VOP2 for a fourth */
    if (H->Sources == 0)
        H->Sources = 1;

    /* The commit there is: the panel on source 0 when dxgkrnl's framebuffer
     * is its own; anything else that runs is set anew by the first commit
     * that wants it, and parked by the first that does not. */
    RtlZeroMemory(&H->Set, sizeof(H->Set));
    RtlZeroMemory(H->Dup, sizeof(H->Dup));
    for (ULONG s = 0; s < MW_FOUR_OUTS; s++) {
        H->FourSrcOut[s] = MW_OUT_NONE;
        H->FourSrcMask[s] = 0;
    }
    H->FourSrcOut[0] = MW_FOUR_BOOT;
    if (H->PanelVp != MW_PANEL_OFF && p->FbPa.LowPart == A->Fb.PhysicAddress.LowPart) {
        p->Live = TRUE;
        p->Wire = H->FwTiming;
        H->FourSrcOut[0] = MW_OUT_PANEL;
        H->FourSrcMask[0] = 1u << MW_OUT_PANEL;
        H->Set.N = 1;
        H->Set.P[0].Src = 0;
        H->Set.P[0].Out = MW_OUT_PANEL;
        H->Set.P[0].W = H->FourPanelW;
        H->Set.P[0].H = H->FourPanelH;
        H->Set.P[0].Deg = 0;
        H->Set.P[0].T = H->FwTiming;
    } else if (H->PanelVp != MW_PANEL_OFF) {
        p->Live = TRUE;
        p->Wire = H->FwTiming;
    }
    if (H->Dp.On && H->Dp.HotPlug)
        MwUsbcPortOpen(A);
    MwLog(A, L"D4_Children", H->Children);
    MwLog(A, L"D4_Sources", H->Sources);
}

/* From MwHpdDisplayStop, after MwScanStop: every window is on its
 * framebuffer and stays there (fbkeep.c keeps what is read). */
void MwFourStop(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    MW_OUT *p = &H->Out[MW_OUT_PANEL];

    for (ULONG s = 0; s < MW_OUTS; s++)
        H->Dup[s].N = 0;
    MwHdmiPortsStop(A);
    if (H->FourPanelMapped && p->FbVa != NULL)
        MmUnmapIoSpace(p->FbVa, p->FbBytes);
    H->FourPanelMapped = FALSE;
    p->FbVa = NULL;
}

/* fbkeep.c: is a source of this start still on Out's framebuffer, or has a
 * mode set shown it. */
BOOLEAN MwFourFbUsed(MW_ADAPTER *A, ULONG Out)
{
    return Live(&A->Hdmi, Out) || A->Hdmi.Out[Out].Vp != MW_OUT_NONE;
}

/* ---- modes ---- */

/* Has a monitor, as Windows was told. */
BOOLEAN MwFourConnected(MW_ADAPTER *A, ULONG Out)
{
    MW_HDMI *H = &A->Hdmi;

    if (Out == MW_OUT_PANEL)
        return TRUE;
    if (Out >= MW_OUTS || H->Out[Out].FbVa == NULL)
        return FALSE;
    return Out == MW_OUT_DP ? H->Dp.Connected : H->Port[Out - MW_OUT_HDMI0].Plug.Told != 0;
}

/* What is left of output Out's timings, its default first again. */
static void DefaultFirst(MW_ADAPTER *A, ULONG Out, MW_TIMING *M, ULONG N)
{
    MW_HDMI *H = &A->Hdmi;
    MW_PREF p;

    Lock(&H->StateLock);
    p = Out == MW_OUT_DP ? H->Dp.Pref : H->Port[Out == MW_OUT_HDMI0 ? 0 : 1].Pref;
    Unlock(&H->StateLock);
    MwHdmiDefaultFirst(M, N, &p);
}

/* The timings of an output, for hpd.c's MwHpdTargetModes. At most
 * MW_HDMI_MODES. */
ULONG MwFourModes(MW_ADAPTER *A, ULONG Out, MW_TIMING *M)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG n = 0, k = 0;

    if (Out == MW_OUT_PANEL) {
        M[0] = H->FwTiming;
        return 1;
    }
    if (Out >= MW_OUTS || H->Out[Out].FbVa == NULL)
        return 0;
    if (Out == MW_OUT_DP) {
        Lock(&H->StateLock);
        n = H->Dp.ModeCount;
        RtlCopyMemory(M, H->Dp.Modes, n * sizeof(MW_TIMING));
        Unlock(&H->StateLock);
    } else {
        n = MwHdmiPortModes(A, Out - MW_OUT_HDMI0, M);
    }
    for (ULONG i = 0; i < n; i++)
        if (!M[i].Fw && MwFourTimingOk(&M[i], H->Out[Out].FbBytes))
            M[k++] = M[i];
    if (k != n && H->Default60)
        DefaultFirst(A, Out, M, k);
    return k;
}

/* What an output's path asks of the budget at T. */
static ULONG Cost(MW_HDMI *H, ULONG Out, ULONG Clock)
{
    return Out == MW_OUT_PANEL ? H->FourPanelKhz : Clock;
}

/* The paths of a VidPN. */
typedef struct {
    ULONG N, Src[MW_OUTS], Tgt[MW_OUTS], Out[MW_OUTS];
} PATHS;

static void Paths(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp, PATHS *P)
{
    D3DKMDT_HVIDPNTOPOLOGY topo;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
    const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL, *next;
    NTSTATUS st;

    P->N = 0;
    if (!NT_SUCCESS(V->pfnGetTopology(Vp, &topo, &ti)))
        return;
    st = ti->pfnAcquireFirstPathInfo(topo, &path);
    while (st == STATUS_SUCCESS && path != NULL) {
        ULONG o = MwOutOfChild(A, path->VidPnTargetId);
        if (o != MW_OUT_NONE && P->N < MW_OUTS) {
            P->Src[P->N] = path->VidPnSourceId;
            P->Tgt[P->N] = path->VidPnTargetId;
            P->Out[P->N++] = o;
        }
        st = ti->pfnAcquireNextPathInfo(topo, path, &next);
        ti->pfnReleasePathInfo(topo, path);
        path = next;
    }
}

/* The outputs Src is duplicated on, a bit each; 0 when there is one or
 * none, or Duplicate is off. */
static ULONG Group(MW_HDMI *H, const PATHS *P, ULONG Src)
{
    ULONG mask = 0;

    for (ULONG i = 0; i < P->N; i++)
        if (P->Src[i] == Src)
            mask |= 1u << P->Out[i];
    return H->DupSetting && (mask & (mask - 1)) != 0 ? mask : 0;
}

ULONG MwFourGroup(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp, ULONG Src)
{
    PATHS p;

    Paths(A, V, Vp, &p);
    return Group(&A->Hdmi, &p, Src);
}

/* What output Out of the group Mask costs at T with a W x H source; 0: it
 * cannot show that. */
static ULONG ShowKhz(MW_HDMI *H, ULONG Mask, ULONG Out, const MW_TIMING *T, UINT W, UINT H2)
{
    if (Mask & (1u << MW_OUT_PANEL)) {
        if (W != H->FourPanelW || H2 != H->FourPanelH)
            return 0;
        return Out == MW_OUT_PANEL ? H->FourPanelKhz : MwFourShowTurnedKhz(T, W, H2);
    }
    return MwFourShowKhz(T, W, H2);
}

/* The least path i of P asks for: at the timing pinned, else at the lowest
 * it can still take with the size pinned on its source (W not 0). M: room
 * for MW_HDMI_MODES. */
static ULONG LeastKhz(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp, const PATHS *P, ULONG i,
                      UINT W, UINT H2, MW_TIMING *M)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG n = MwHpdTargetModes(A, P->Tgt[i], M), mask = Group(H, P, P->Src[i]), least = 0;
    BOOLEAN any;
    LONG t = MwHpdPinnedTarget(A, V, Vp, P->Tgt[i], M, n, &any);

    if (mask == 0 || W == 0)
        return Cost(H, P->Out[i], t >= 0 ? M[t].Clock : MwFourLeast(M, n, W, H2));
    for (ULONG k = 0; k < n; k++) {
        ULONG khz = t >= 0 && k != (ULONG)t ? 0 : ShowKhz(H, mask, P->Out[i], &M[k], W, H2);
        if (khz != 0 && (least == 0 || khz < least))
            least = khz;
    }
    return least;
}

/* The paths of Vp but the one on target Skip, and those of source SkipSrc
 * (MW_DUAL_NONE: all): the outputs in *On, a bit each, and the least pixel
 * clock they need together. */
static ULONG OthersKhz(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp, ULONG Skip, ULONG SkipSrc,
                       ULONG *On)
{
    MW_TIMING *m = (MW_TIMING *)ExAllocatePool2(POOL_FLAG_NON_PAGED, MW_HDMI_MODES * sizeof(*m), MW_TAG);
    PATHS p;
    ULONG sum = 0;

    *On = 0;
    if (m == NULL)
        return 0;
    Paths(A, V, Vp, &p);
    for (ULONG i = 0; i < p.N; i++) {
        UINT w = 0, h = 0;
        if (p.Tgt[i] == Skip || p.Src[i] == SkipSrc)
            continue;
        if (!MwHpdPinnedSource(V, Vp, p.Src[i], &w, &h))
            w = 0;
        sum += LeastKhz(A, V, Vp, &p, i, w, h, m);
        *On |= 1u << p.Out[i];
    }
    ExFreePoolWithTag(m, MW_TAG);
    return sum;
}

/* EnumVidPnCofuncModality: of a target's N timings, those the VOP2 can run
 * next to the other paths of Vp, which are pinned or can still go down to
 * their lowest. Windows is then offered a lower mode for a fourth display
 * where the first choice does not fit. The preferred one of what is left
 * goes first again. */
ULONG MwFourFitModes(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp, ULONG Target, MW_TIMING *M, ULONG N)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG on, others, k = 0, o = MwOutOfChild(A, Target), src = MW_DUAL_NONE, mask;
    UINT w = 0, h = 0;
    PATHS p;

    if (o == MW_OUT_PANEL || N == 0)
        return N;
    others = OthersKhz(A, V, Vp, Target, MW_DUAL_NONE, &on);
    Paths(A, V, Vp, &p);
    for (ULONG i = 0; i < p.N; i++)
        if (p.Tgt[i] == Target)
            src = p.Src[i];
    mask = Group(H, &p, src);
    if (mask != 0 && MwHpdPinnedSource(V, Vp, src, &w, &h)) {
        for (ULONG i = 0; i < N; i++)
            if (others < H->FourBudget && ShowKhz(H, mask, o, &M[i], w, h) <= H->FourBudget - others)
                M[k++] = M[i];
    } else {
        k = MwFourFit(M, N, others, H->FourBudget);
    }
    if (k != N) {
        MwLog(A, L"D4_Fit", Target << 28 | (N & 0xFF) << 8 | (k & 0xFF));
        if (H->Default60)
            DefaultFirst(A, o, M, k);
    }
    return k;
}

/* IsSupportedVidPn: can the paths of Vp run together. MW_FOUR_OK,
 * MW_FOUR_NO_PORT or MW_FOUR_OVER. */
ULONG MwFourReason(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp)
{
    mwh_u8 vp[MW_FOUR_OUTS];
    ULONG on, sum = OthersKhz(A, V, Vp, MW_DUAL_NONE, MW_DUAL_NONE, &on);

    if (!MwFourPorts(A->Hdmi.FourPanelVp, on, vp))
        return MW_FOUR_NO_PORT;
    return sum > A->Hdmi.FourBudget ? MW_FOUR_OVER : MW_FOUR_OK;
}

/* ---- Duplicate: what a source and its outputs may be set to ----
 *
 * With the panel: the panel's size, and on the others every timing whose
 * window can show that both ways up. Without it: every size one of the
 * outputs has a timing of, if the others can show it scaled and one of the
 * framebuffers holds it; and on each output every timing that shows one of
 * those. */

typedef struct {
    ULONG N, Mask, Out[MW_OUTS], Cnt[MW_OUTS];
    MW_TIMING M[MW_OUTS][MW_HDMI_MODES];        /* the one pinned, or all */
    MW_TIMING S[MW_HDMI_MODES];
} DUPLIST;

static BOOLEAN Holds(MW_HDMI *H, ULONG Mask, UINT W, UINT H2)
{
    SIZE_T n = 0;

    for (ULONG o = MW_OUT_HDMI0; o < MW_OUTS; o++)
        if ((Mask & (1u << o)) && H->Out[o].FbBytes > n)
            n = H->Out[o].FbBytes;
    return MwFbBytes(W, H2) <= n;
}

/* The sizes Src may have, into D->S, a timing for each; the count. Every:
 * an output whose pinned timing is not looked at. */
static ULONG Sizes(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp, const PATHS *P, ULONG Src,
                   ULONG Every, DUPLIST *D)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG k = 0;

    D->N = 0;
    D->Mask = Group(H, P, Src);
    for (ULONG i = 0; i < P->N; i++) {
        MW_TIMING *m = D->M[D->N];
        BOOLEAN any;
        ULONG n;
        LONG t;
        if (P->Src[i] != Src)
            continue;
        n = MwHpdTargetModes(A, P->Tgt[i], m);
        t = MwHpdPinnedTarget(A, V, Vp, P->Tgt[i], m, n, &any);
        if (any && P->Out[i] != Every) {
            if (t > 0)
                m[0] = m[t];
            n = t >= 0;
        }
        D->Out[D->N] = P->Out[i];
        D->Cnt[D->N++] = n;
    }
    for (ULONG i = 0; i < D->N; i++) {
        if ((D->Mask & (1u << MW_OUT_PANEL)) && D->Out[i] != MW_OUT_PANEL)
            continue;
        for (ULONG j = 0; j < D->Cnt[i] && k < MW_HDMI_MODES; j++) {
            UINT w = D->M[i][j].HDisplay, h = D->M[i][j].VDisplay;
            BOOLEAN ok = Holds(H, D->Mask, w, h);
            for (ULONG x = 0; x < k && ok; x++)
                ok = D->S[x].HDisplay != w || D->S[x].VDisplay != h;
            for (ULONG q = 0; q < D->N && ok; q++) {
                BOOLEAN one = FALSE;
                for (ULONG x = 0; x < D->Cnt[q] && !one; x++)
                    one = ShowKhz(H, D->Mask, D->Out[q], &D->M[q][x], w, h) != 0;
                ok = one;
            }
            if (ok)
                D->S[k++] = D->M[i][j];
        }
    }
    return k;
}

/* Of a duplicated output's N timings, those left; in place. */
ULONG MwFourDupModes(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp, ULONG Target, MW_TIMING *M, ULONG N)
{
    MW_HDMI *H = &A->Hdmi;
    DUPLIST *d = (DUPLIST *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*d), MW_TAG);
    ULONG o = MwOutOfChild(A, Target), src = MW_DUAL_NONE, sizes, k = 0;
    UINT w, h;
    PATHS p;

    if (d == NULL)
        return 0;
    Paths(A, V, Vp, &p);
    for (ULONG i = 0; i < p.N; i++)
        if (p.Tgt[i] == Target)
            src = p.Src[i];
    if (MwHpdPinnedSource(V, Vp, src, &w, &h)) {
        d->Mask = Group(H, &p, src);
        d->S[0].HDisplay = (mwh_u16)w;
        d->S[0].VDisplay = (mwh_u16)h;
        sizes = Holds(H, d->Mask, w, h);
    } else {
        sizes = Sizes(A, V, Vp, &p, src, o, d);
    }
    for (ULONG i = 0; i < N; i++) {
        BOOLEAN one = FALSE;
        for (ULONG x = 0; x < sizes && !one; x++)
            one = ShowKhz(H, d->Mask, o, &M[i], d->S[x].HDisplay, d->S[x].VDisplay) != 0;
        if (one)
            M[k++] = M[i];
    }
    ExFreePoolWithTag(d, MW_TAG);
    if (k != N && H->Default60 && o != MW_OUT_PANEL)
        DefaultFirst(A, o, M, k);
    return k;
}

/* The sizes a duplicated source may have, next to the other paths; a timing
 * for each in S (MW_HDMI_MODES). */
ULONG MwFourDupSizes(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp, ULONG Src, MW_TIMING *S)
{
    MW_HDMI *H = &A->Hdmi;
    DUPLIST *d = (DUPLIST *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*d), MW_TAG);
    ULONG on, others = OthersKhz(A, V, Vp, MW_DUAL_NONE, Src, &on), n, k = 0;
    PATHS p;

    if (d == NULL)
        return 0;
    Paths(A, V, Vp, &p);
    n = Sizes(A, V, Vp, &p, Src, MW_OUT_NONE, d);
    for (ULONG i = 0; i < n; i++) {
        ULONG sum = others;
        for (ULONG q = 0; q < p.N; q++)
            if (p.Src[q] == Src)
                sum += LeastKhz(A, V, Vp, &p, q, d->S[i].HDisplay, d->S[i].VDisplay, d->M[0]);
        if (sum <= H->FourBudget)
            S[k++] = d->S[i];
    }
    ExFreePoolWithTag(d, MW_TAG);
    return k;
}

/* ---- the hardware ---- */

/* An external output's window on its port, unscaled at W x H2 on Fb, or
 * off. From MwHdmiPortModeSet with HwLock held and the port in standby, and
 * from Park. Writes the window, the port's place in the overlay and its
 * background; the config done is the caller's. It does not wait. */
void MwOutWindow(MW_ADAPTER *A, ULONG Out, ULONG W, ULONG H2, ULONG Pitch, ULONG FbAddr, BOOLEAN On)
{
    MW_HDMI *H = &A->Hdmi;
    MW_REGW l[MW_R88_WIN_WRITES];
    ULONG vp = H->Out[Out].Vp, w, n;

    if (vp > 3 || H->Out[Out].Win > 3)
        return;
    w = R88H_ESMART(H->Out[Out].Win);
    if (!On) {
        VW(H, w + R88H_WIN_REGION0_CTRL, H->R88Snap.WinCtrl & ~1u);
        return;
    }
    n = MwR88EsmartWrites(H->Out[Out].Win, W, H2, Pitch, FbAddr, VR(H, w + R88H_WIN_CTRL1),
                          VR(H, w + R88H_WIN_AXI_CTRL), l);
    for (ULONG i = 0; i < n; i++)
        VW(H, l[i].Off, l[i].Val);
    VW(H, w + R88H_WIN_REGION0_CTRL, H->R88Snap.WinCtrl | 1u);
    VW(H, R88H_BG_MIX_CTRL(vp), R88H_BG_DLY_VP(vp) << 24);
    VW(H, R88H_OVL_CTRL, (VR(H, R88H_OVL_CTRL) | R88H_OVL_REGDONE_IMD) & ~R88H_OVL_YUV_MODE(vp));
    if (vp == 0)
        VW(H, R88H_HDR0_SRC_COLOR_CTRL, 0);
}

/* OVL_PORT_SEL and OVL_LAYER_SEL for this board state, once: the four
 * display firmware has written them already. They act at once
 * (LAYERSEL_REGDONE_IMD), and a panel that is on may show one bad frame. */
static void Overlay(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG i;

    if (H->FourMixOn)
        return;
    Lock(&H->HwLock);
    VW(H, R88H_OVL_CTRL, VR(H, R88H_OVL_CTRL) | R88H_OVL_REGDONE_IMD);
    VW(H, R88H_OVL_PORT_SEL, H->R88MixPortSel);
    VW(H, R88H_OVL_LAYER_SEL, H->R88MixLayerSel);
    if (H->FourPanelVp < 4)
        VW(H, MW_VOP_CFG_DONE, MwCfgDone(H->FourPanelVp));
    for (i = 0; i < 500 && VR(H, R88H_OVL_PORT_SEL) != H->R88MixPortSel; i++)
        KeStallExecutionProcessor(100);
    Unlock(&H->HwLock);
    H->FourMixOn = TRUE;
    MwLog(A, L"D4_Mix", H->R88MixPortSel);
    MwLog(A, L"D4_MixWait", i);
}

/* The panel's window and backlight. Its port, clock and DSI host are never
 * written. */
static void PanelLight(MW_ADAPTER *A, BOOLEAN On)
{
    MW_HDMI *H = &A->Hdmi;

    if (!On)
        MwBacklightPower(A, FALSE);
    Lock(&H->HwLock);
    VW(H, R88H_ESMART(H->FourPanelWin) + R88H_WIN_REGION0_CTRL, On ? H->R88Snap.WinCtrl | 1u : H->R88Snap.WinCtrl & ~1u);
    VW(H, MW_VOP_CFG_DONE, MwCfgDone(H->FourPanelVp));
    Unlock(&H->HwLock);
    H->PanelVp = On ? MW_PANEL_VP2 : MW_PANEL_OFF;
    H->Out[MW_OUT_PANEL].Live = On;
    if (On && !H->R88PanelD3)
        MwBacklightPower(A, TRUE);
    MwLog(A, L"D4_PanelLit", On);
}

/* An external output off and its port let go of. */
static void Park(MW_ADAPTER *A, ULONG O)
{
    MW_HDMI *H = &A->Hdmi;
    MW_OUT *o = &H->Out[O];
    ULONG vp = o->Vp;

    if (vp > 3)
        return;
    MwLog(A, L"D4_Park", O << 8 | vp);
    Hold(H, vp);
    if (O == MW_OUT_DP) {
        Lock(&H->HwLock);
        MwDpPark(A);
        if (H->R88IfEn & R88D_IF_DP0) {
            /* dp.c touched nothing: the adapter is pulled and its PHY
             * away, or DP was not started here. The port is let go of all
             * the same: another output may get it. */
            H->R88IfEn = MwR88IfEnDpOff(H->R88IfEn);
            VW(H, R88H_DSP_IF_EN, H->R88IfEn);
            VW(H, R88H_VP(vp) + R88H_VP_DSP_CTRL, R88H_DSP_STANDBY);
            VW(H, MW_VOP_CFG_DONE, MwCfgDone(vp));
            H->Dp.Live = FALSE;
            H->Dp.Rate = 0;
            RtlZeroMemory(&H->Dp.Wire, sizeof(H->Dp.Wire));
            MwLog(A, L"D4_DpForced", vp);
        } else if (vp != R88D_VP) {
            /* dp.c stops VP1; the firmware had it on another port. */
            VW(H, R88H_VP(vp) + R88H_VP_DSP_CTRL, R88H_DSP_STANDBY);
            VW(H, MW_VOP_CFG_DONE, MwCfgDone(vp));
        }
        Unlock(&H->HwLock);
    } else {
        MwHdmiPortPark(A, O - MW_OUT_HDMI0);
    }
    Lock(&H->HwLock);
    MwOutWindow(A, O, 0, 0, 0, 0, FALSE);
    VW(H, MW_VOP_CFG_DONE, MwCfgDone(vp));
    Unlock(&H->HwLock);
    Free(H, vp);
    o->Live = FALSE;
    o->Vp = MW_OUT_NONE;
    o->Win = MW_OUT_NONE;
    RtlZeroMemory(&o->Wire, sizeof(o->Wire));
}

/* An external output at T on Vp, on its own framebuffer, cleared. */
static NTSTATUS SetOut(MW_ADAPTER *A, ULONG O, const MW_TIMING *T, ULONG Vp)
{
    MW_HDMI *H = &A->Hdmi;
    MW_OUT *o = &H->Out[O];
    NTSTATUS st;

    if (o->FbVa == NULL || T->Fw || !MwFourTimingOk(T, o->FbBytes))
        return STATUS_GRAPHICS_INVALID_VIDPN;
    RtlZeroMemory(o->FbVa, (SIZE_T)MwFbBytes(T->HDisplay, T->VDisplay));
    KeMemoryBarrier();
    o->Vp = Vp;
    o->Win = MwFourWin(H->FourPanelVp, H->FourPanelWin, Vp);
    o->ModeSets++;
    H->ModeSets++;
    Hold(H, Vp);
    if (O == MW_OUT_DP) {
        Lock(&H->HwLock);
        st = MwDpModeSet(A, T, o->FbPa.LowPart, MwFbPitch(T->HDisplay));
        Unlock(&H->HwLock);
        MwDpReadbackLog(A);
    } else {
        st = MwHdmiPortModeSet(A, O - MW_OUT_HDMI0, Vp, T, o->FbPa.LowPart, MwFbPitch(T->HDisplay));
    }
    Free(H, Vp);
    o->Live = NT_SUCCESS(st);
    o->ShowW = T->HDisplay;
    o->ShowH = T->VDisplay;
    o->ShowPitch = MwFbPitch(T->HDisplay);
    if (o->Live) {
        o->Wire = *T;
    } else {
        o->Fails++;
        H->ModeSetFails++;
        RtlZeroMemory(&o->Wire, sizeof(o->Wire));
        /* The port is in standby and the output off (or nothing was
         * written): the window off as well. */
        Lock(&H->HwLock);
        MwOutWindow(A, O, 0, 0, 0, 0, FALSE);
        VW(H, MW_VOP_CFG_DONE, MwCfgDone(Vp));
        Unlock(&H->HwLock);
        o->Vp = MW_OUT_NONE;
        o->Win = MW_OUT_NONE;
    }
    MwLog(A, L"D4_SetOut", O << 28 | Vp << 24 | ((ULONG)st & 0x00FFFFFF));
    MwLog(A, L"D4_SetMode", (ULONG)T->HDisplay << 16 | T->VDisplay);
    return st;
}

/* Is it on Vp at T already. An HDMI monitor changed for another on the same
 * timing is not (MwHdmiPortSame). */
static BOOLEAN Same(MW_ADAPTER *A, ULONG O, const MW_TIMING *T, ULONG Vp)
{
    MW_HDMI *H = &A->Hdmi;

    if (!Live(H, O) || H->Out[O].Vp != Vp)
        return FALSE;
    if (O == MW_OUT_PANEL)
        return TRUE;
    if (!MwTimingEqual(&H->Out[O].Wire, T))
        return FALSE;
    return !IsHdmi(O) || MwHdmiPortSame(A, O - MW_OUT_HDMI0, T);
}

/* ---- sources ---- */

/* A framebuffer for a source, or none (Va NULL). Under CopyLock, the CPU
 * writers that do not take it drained first (hpd.c UseFb). */
static void SetFb(MW_ADAPTER *A, ULONG Src, PUCHAR Va, PHYSICAL_ADDRESS Pa, UINT W, UINT H2, UINT Pitch)
{
    MW_HDMI *H = &A->Hdmi;

    InterlockedExchange(&H->FbSwitch, 1);
    for (ULONG i = 0; i < 5000 && H->FbUsers != 0; i++)
        KeStallExecutionProcessor(10);
    ExAcquireFastMutex(&A->CopyLock);
    if (Src == 0) {
        A->FbVa = Va;
        if (Va != NULL) {
            A->Fb.PhysicAddress = Pa;
            A->Fb.Width = W;
            A->Fb.Height = H2;
            A->Fb.Pitch = Pitch;
            A->FbSize = (SIZE_T)Pitch * H2;
        }
        A->ScanShowing = FALSE;
    } else {
        MW_SRC2 *s = &H->X[Src - 1];
        s->FbVa = Va;
        if (Va != NULL) {
            s->FbPa = Pa;
            s->FbW = W;
            s->FbH = H2;
            s->FbPitch = Pitch;
            s->FbSize = (SIZE_T)Pitch * H2;
        }
        s->Showing = FALSE;
    }
    KeMemoryBarrier();
    ExReleaseFastMutex(&A->CopyLock);
    InterlockedExchange(&H->FbSwitch, 0);
}

/* ---- Duplicate: the source's other windows, and the upright copy ---- */

/* The other outputs of Src: D's, or none (NULL). Between two copies and two
 * writers of the windows. PASSIVE_LEVEL. */
static void DupEdit(MW_ADAPTER *A, ULONG Src, const MW_DUP *D)
{
    MW_DUP *d = &A->Hdmi.Dup[Src];

    ExAcquireFastMutex(&A->CopyLock);
    /* The writers that do not hold CopyLock are flips and the vsync's DPC,
     * on another processor: a few register writes. */
    while (InterlockedExchange(&d->Pushing, 1) != 0)
        KeStallExecutionProcessor(1);
    d->N = 0;
    if (D != NULL) {
        RtlCopyMemory(d->M, D->M, sizeof(d->M));
        d->Upright = D->Upright;
        d->UpW = D->UpW;
        d->UpH = D->UpH;
        d->UpNext = D->UpNext;
        d->UpAt = D->UpAt;
        d->NotBefore = 0;
        for (ULONG k = 0; k < 2; k++) {
            d->UpVa[k] = D->UpVa[k];
            d->UpPa[k] = D->UpPa[k];
        }
        d->UpSeq = (Src == 0 ? A->FlipSeq : A->Hdmi.X[Src - 1].FlipSeq) - 1;   /* the current one is owed */
        KeMemoryBarrier();
        d->N = D->N;
    }
    InterlockedExchange(&d->Pushing, 0);
    MwDupPush(A, d);
    ExReleaseFastMutex(&A->CopyLock);
}

/* The current primary of a source on the turned panel, the right way up for
 * its other outputs. DWM draws it turned for the panel already; one it left
 * upright (MwFlipDegrees) is copied as it is. Read through the CPU's caches,
 * written to write-combining memory in 16 x 16 tiles (rotate.h), 4 MB for
 * 800x1280; one copy serves every output. CopyLock held. */
static void DupCopy(MW_ADAPTER *A, ULONG Src, MW_ALLOCATION *P, LONG Seq)
{
    MW_HDMI *H = &A->Hdmi;
    MW_DUP *d = &H->Dup[Src];
    MW_SRC2 *x = Src != 0 ? &H->X[Src - 1] : NULL;
    UINT deg = x != NULL ? x->RotDeg : A->RotDeg, w = d->UpW, h = d->UpH, inv = (360 - deg) % 360, lw, lh;
    BOOLEAN asis;
    ULONG pitch, k = d->UpNext;
    const UCHAR *src;
    ULONG64 t0 = MwTick(), now = KeQueryInterruptTime();
    MW_ROT_RECT l;

    InterlockedExchange(&d->UpSeq, Seq);
    if (P == NULL || P->Mdl == NULL || !(x != NULL ? x->Visible : A->SourceVisible) || A->Stopping || H->Hold ||
        (P->Flags & MW_ALLOC_AFBC) || P->Format == D3DDDIFMT_A2B10G10R10)
        return;
    src = MwAllocKva(P, P->Mdl);
    pitch = P->Pitch ? P->Pitch : P->Width * 4;
    asis = (x != NULL ? MwFlipDegreesX(x, P) : MwFlipDegrees(A, P)) != 0;
    MwRotLogicalSize(asis ? 0 : inv, w, h, &lw, &lh);
    if (src == NULL || P->Width != lw || P->Height != lh || !MwPixelsFit(lw, lh, pitch, MwAllocKvaBytes(P))) {
        H->DupSkips++;
        return;
    }
    if (MwCpuViewStale(P->Flags))
        MwDcCleanInvalidate((PVOID)(ULONG_PTR)src, MwAllocKvaBytes(P));
    l.Left = l.Top = 0;
    l.Right = (long)lw;
    l.Bottom = (long)lh;
    MwRotCopy(asis ? 0 : inv, d->UpVa[k], (long)w * 4, w, h, src, (long)pitch, 0, 0, &l);
    KeMemoryBarrier();
    d->UpAt = d->UpPa[k];
    d->UpNext = k ^ 1;
    MwDupPush(A, d);
    H->DupCopies++;
    MwTickAdd(&H->DupTicks, &H->DupMaxTicks, t0);
    /* At most half of the copy thread's time. */
    d->NotBefore = 2 * KeQueryInterruptTime() - now;
}

/* From the vsync's DPC, sources in Srcs due: a window that a mode set kept
 * from its flip gets it now. TRUE: the copy thread has something to do. */
BOOLEAN MwFourDupTick(MW_ADAPTER *A, ULONG Srcs)
{
    MW_HDMI *H = &A->Hdmi;
    BOOLEAN ask = FALSE;

    for (ULONG s = 0; s < MW_OUTS; s++) {
        MW_DUP *d = &H->Dup[s];
        if (d->N == 0)
            continue;
        MwDupPush(A, d);
        if (d->Upright && (Srcs & (1u << s)) && d->UpSeq != (s == 0 ? A->FlipSeq : H->X[s - 1].FlipSeq) &&
            KeQueryInterruptTime() >= d->NotBefore && InterlockedExchange(&d->Asked, 1) == 0)
            ask = TRUE;
    }
    return ask;
}

/* The copy thread's part (command.c). CopyLock held. */
void MwFourDupWork(MW_ADAPTER *A)
{
    for (ULONG s = 0; s < MW_OUTS; s++) {
        MW_DUP *d = &A->Hdmi.Dup[s];
        if (InterlockedExchange(&d->Asked, 0) == 0 || d->N == 0 || !d->Upright)
            continue;
        if (s == 0) {
            LONG seq = A->FlipSeq;
            DupCopy(A, s, A->ScanAlloc, seq);
        } else {
            LONG seq = A->Hdmi.X[s - 1].FlipSeq;
            DupCopy(A, s, A->Hdmi.X[s - 1].ScanAlloc, seq);
        }
    }
}

/* P, which source Src may be showing, is painted again or about to lose its
 * pages: its copy now, if that is still to come. CopyLock held. */
void MwFourDupOwed(MW_ADAPTER *A, ULONG Src, MW_ALLOCATION *P)
{
    MW_DUP *d = &A->Hdmi.Dup[Src];
    LONG seq = Src == 0 ? A->FlipSeq : A->Hdmi.X[Src - 1].FlipSeq;

    if (d->N != 0 && d->Upright && d->UpSeq != seq && P != NULL &&
        P == (Src == 0 ? A->ScanAlloc : A->Hdmi.X[Src - 1].ScanAlloc))
        DupCopy(A, Src, P, seq);
}

/* SetVidPnSourceVisibility: the copy is blanked, and made again, with the
 * source. PASSIVE_LEVEL. */
void MwFourDupVisible(MW_ADAPTER *A, ULONG Src, BOOLEAN Visible)
{
    MW_DUP *d = &A->Hdmi.Dup[Src];

    if (d->N == 0 || !d->Upright)
        return;
    ExAcquireFastMutex(&A->CopyLock);
    if (!Visible)
        for (ULONG k = 0; k < 2; k++)
            RtlZeroMemory(d->UpVa[k], (SIZE_T)d->UpW * 4 * d->UpH);
    InterlockedExchange(&d->UpSeq, (Src == 0 ? A->FlipSeq : A->Hdmi.X[Src - 1].FlipSeq) - 1);
    if (Visible)
        MwFourDupOwed(A, Src, Src == 0 ? A->ScanAlloc : A->Hdmi.X[Src - 1].ScanAlloc);
    ExReleaseFastMutex(&A->CopyLock);
}

/* A source lets go: its window onto its framebuffer, then neither window
 * nor framebuffer, so that no flip, copy or present of it lands in an
 * output another source gets. */
static void Unbind(MW_ADAPTER *A, ULONG Src)
{
    MW_HDMI *H = &A->Hdmi;
    PHYSICAL_ADDRESS none;

    none.QuadPart = 0;
    if (Src == 0) {
        A->Hdmi.ToFbFrom = 8;
        MwScanToFb(A);
        A->PathActive = FALSE;
        A->Win0Mst = 0;
        A->Win0Cfg = 0;
    } else {
        MW_SRC2 *s = &H->X[Src - 1];
        MwScanXToFb(A, s);
        s->Active = FALSE;
        s->WinMst = 0;
        s->WinCfg = 0;
        s->Target = MW_DUAL_NONE;
    }
    KeMemoryBarrier();
    DupEdit(A, Src, NULL);              /* its other windows went to the framebuffer with it */
    SetFb(A, Src, NULL, none, 0, 0, 0);
    H->FourSrcOut[Src] = MW_OUT_NONE;
    H->FourSrcMask[Src] = 0;
}

/* A source's rate and rotation, whether or not anything else changed. */
static void Describe(MW_ADAPTER *A, const MW_FOUR_PATH *P)
{
    MW_HDMI *H = &A->Hdmi;
    D3DKMDT_VIDEO_SIGNAL_INFO sig;

    RtlZeroMemory(&sig, sizeof(sig));
    MwHpdSignal(A, &P->T, &sig);
    if (P->Src == 0) {
        H->RefNum = sig.VSyncFreq.Numerator;
        H->RefDen = sig.VSyncFreq.Denominator;
        MwSetRotation(A, P->Deg, L"CommitRotation");
    } else {
        MW_SRC2 *s = &H->X[P->Src - 1];
        s->RefNum = sig.VSyncFreq.Numerator;
        s->RefDen = sig.VSyncFreq.Denominator;
        if (P->Deg != ~0u)
            s->RotDeg = P->Deg;
    }
}

/* An external output's window onto a W x H picture at Pa, scaled to the
 * timing on the wire when that is another size. The panel's: the address
 * alone. HwLock held. */
static void Show(MW_ADAPTER *A, ULONG O, ULONG Pa, UINT W, UINT H2, UINT Pitch)
{
    MW_HDMI *H = &A->Hdmi;
    MW_OUT *o = &H->Out[O];
    ULONG b = R88H_ESMART(o->Win), size = ((ULONG)H2 - 1) << 16 | (W - 1);
    MW_R88_SCL s;
    BOOLEAN scaled = W != o->Wire.HDisplay || H2 != o->Wire.VDisplay;

    RtlZeroMemory(&s, sizeof(s));
    if (O != MW_OUT_PANEL && (o->ShowW != W || o->ShowH != H2 || o->ShowPitch != Pitch)) {
        if (scaled && !MwR88CloneScale(W, H2, o->Wire.HDisplay, o->Wire.VDisplay, &s))
            return;                     /* the commit has asked: never */
        VW(H, b + R88H_WIN_VIR, Pitch / 4);
        VW(H, b + R88H_WIN_ACT_INFO, size);
        VW(H, b + R88H_WIN_DSP_INFO, scaled ? s.DspInfo : size);
        VW(H, b + R88H_WIN_DSP_ST, scaled ? s.DspSt : 0);
        VW(H, b + R88H_WIN_SCL_FACTOR, scaled ? s.SclFactor : 0x10001000u);
        VW(H, b + R88H_WIN_SCL_CTRL, scaled ? s.SclCtrl : 0);
        o->ShowW = W;
        o->ShowH = H2;
        o->ShowPitch = Pitch;
    }
    MwScanWinToFb(A, b + R88H_WIN_YRGB_MST, MwCfgDone(o->Vp), Pa);
    if (A->VopVa == NULL) {             /* no scan-out: the windows stay on the framebuffers */
        VW(H, b + R88H_WIN_YRGB_MST, Pa);
        VW(H, MW_VOP_CFG_DONE, MwCfgDone(o->Vp));
    }
}

/* The largest framebuffer of the outputs in Mask, First's when it will do. */
static ULONG BufferOf(MW_HDMI *H, ULONG Mask, ULONG First, SIZE_T Bytes)
{
    ULONG best = First;

    if (First != MW_OUT_PANEL && H->Out[First].FbBytes >= Bytes)
        return First;
    for (ULONG o = MW_OUT_HDMI0; o < MW_OUTS; o++)
        if ((Mask & (1u << o)) && (best == MW_OUT_PANEL || H->Out[o].FbBytes > H->Out[best].FbBytes))
            best = o;
    return best;
}

/* The other outputs of a source that has several, from its bound state:
 * their windows on what its own shows; or, with the panel among them and
 * turned, on a copy of the desktop the right way up. After Bind, and when
 * the rotation changed. PASSIVE_LEVEL. Trace: D4_DupHow (a nibble a source:
 * 1 one buffer, 2 a copy). */
static void DupSet(MW_ADAPTER *A, ULONG Src)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG lead = H->FourSrcOut[Src], mask = H->FourSrcMask[Src], pa, how = 0;
    UINT deg = Src == 0 ? A->RotDeg : H->X[Src - 1].RotDeg;
    UINT w = Src == 0 ? A->Fb.Width : H->X[Src - 1].FbW, h = Src == 0 ? A->Fb.Height : H->X[Src - 1].FbH;
    UINT pitch = Src == 0 ? A->Fb.Pitch : H->X[Src - 1].FbPitch;
    MW_DUP d;

    if (lead >= MW_OUTS || (mask & (mask - 1)) == 0)
        return;
    RtlZeroMemory(&d, sizeof(d));
    pa = Src == 0 ? A->Fb.PhysicAddress.LowPart : H->X[Src - 1].FbPa.LowPart;
    d.Upright = (mask & (1u << MW_OUT_PANEL)) != 0 && deg != 0;
    DupEdit(A, Src, NULL);
    if (d.Upright) {
        const MW_OUT *b = &H->Out[BufferOf(H, mask, MW_OUT_PANEL, 0)];
        SIZE_T n;
        MwR88CloneSize(w, h, deg, &d.UpW, &d.UpH);
        n = ((SIZE_T)d.UpW * 4 * d.UpH + PAGE_SIZE - 1) & ~((SIZE_T)PAGE_SIZE - 1);
        if (b->FbVa == NULL || n > b->FbBytes)
            return;                     /* the commit has asked: never */
        for (ULONG k = 0; k < 2; k++) {
            SIZE_T at = k != 0 && 2 * n <= b->FbBytes ? n : 0;
            d.UpVa[k] = b->FbVa + at;
            d.UpPa[k] = b->FbPa.LowPart + (ULONG)at;
        }
        RtlZeroMemory(b->FbVa, d.UpVa[1] != d.UpVa[0] ? 2 * n : n);
        KeMemoryBarrier();
        w = d.UpW;
        h = d.UpH;
        pitch = w * 4;
        pa = d.UpAt = d.UpPa[0];
        d.UpNext = 1;
    }
    for (ULONG o = 0; o < MW_OUTS; o++) {
        MW_MIRROR *m = &d.M[d.N];
        if (o == lead || !(mask & (1u << o)))
            continue;
        d.N++;
        m->Target = H->Out[o].Child;
        m->At = pa;
        if (!Live(H, o) || H->Out[o].Win > 3)
            continue;                   /* not driven: its vsyncs all the same */
        m->Mst = R88H_ESMART(H->Out[o].Win) + R88H_WIN_YRGB_MST;
        m->Cfg = MwCfgDone(H->Out[o].Vp);
        Lock(&H->HwLock);
        Show(A, o, pa, w, h, pitch);
        Unlock(&H->HwLock);
    }
    DupEdit(A, Src, &d);
    for (ULONG s = 0; s < MW_OUTS; s++)
        how |= (H->Dup[s].N == 0 ? 0u : H->Dup[s].Upright ? 2u : 1u) << (4 * s);
    MwLog(A, L"D4_DupHow", how);
}

/* The rate of a timing, in mHz. */
static ULONG Rate(const MW_TIMING *T)
{
    ULONG px = (ULONG)T->HTotal * T->VTotal;

    return px != 0 ? (ULONG)((ULONG64)T->Clock * 1000000 / px) : 0;
}

/* Of the outputs S has on Src, the one whose window and rate are the
 * source's: the panel (its size, rotation and framebuffer), else the slowest
 * that is driven, so that no primary is given back while a window of the
 * others still reads it. *Mask: all of them. */
static const MW_FOUR_PATH *LeadOf(MW_HDMI *H, const MW_FOUR_SET *S, ULONG Src, ULONG *Mask)
{
    const MW_FOUR_PATH *p = NULL;

    *Mask = 0;
    for (ULONG i = 0; i < S->N; i++) {
        const MW_FOUR_PATH *q = &S->P[i];
        if (q->Src != Src)
            continue;
        *Mask |= 1u << q->Out;
        if (p == NULL || q->Out == MW_OUT_PANEL ||
            (p->Out != MW_OUT_PANEL && Live(H, q->Out) &&
             (!Live(H, p->Out) || Rate(&q->T) < Rate(&p->T))))
            p = q;
    }
    return p;
}

/* A source onto its output, or outputs, that are driven (or, when they
 * could not be, onto the framebuffer alone: its flips are then done without
 * a picture). */
static void Bind(MW_ADAPTER *A, const MW_FOUR_SET *S, ULONG Src)
{
    MW_HDMI *H = &A->Hdmi;
    ULONG mask;
    const MW_FOUR_PATH *P = LeadOf(H, S, Src, &mask);
    const MW_OUT *o, *f;
    BOOLEAN win;
    ULONG mst, cfg;
    UINT pitch;

    if (P == NULL)
        return;
    o = &H->Out[P->Out];
    f = P->Out == MW_OUT_PANEL ? o : &H->Out[BufferOf(H, mask, P->Out, (SIZE_T)MwFbBytes(P->W, P->H))];
    win = Live(H, P->Out) && o->Win < 4;
    mst = win ? R88H_ESMART(o->Win) + R88H_WIN_YRGB_MST : 0;
    cfg = win ? MwCfgDone(o->Vp) : 0;
    pitch = P->Out == MW_OUT_PANEL ? H->FourPanelPitch : MwFbPitch(P->W);
    /* A framebuffer left at another size, or another source's. */
    if (P->Out != MW_OUT_PANEL && f->FbVa != NULL &&
        ((mask & (mask - 1)) != 0 || o->ShowW != P->W || o->ShowH != P->H || o->ShowPitch != pitch))
        RtlZeroMemory(f->FbVa, (SIZE_T)pitch * P->H);
    SetFb(A, Src, f->FbVa, f->FbPa, P->W, P->H, pitch);
    H->Dup[Src].Lead = f->FbPa.LowPart;
    Lock(&H->HwLock);
    if (win)
        Show(A, P->Out, f->FbPa.LowPart, P->W, P->H, pitch);
    Unlock(&H->HwLock);
    Describe(A, P);
    H->FourSrcOut[Src] = P->Out;
    H->FourSrcMask[Src] = mask;
    DupSet(A, Src);
    if (Src == 0) {
        A->SrcWidth = P->W;
        A->SrcHeight = P->H;
        H->ActiveTarget = o->Child;
        A->Win0Cfg = cfg;
        KeMemoryBarrier();
        A->Win0Mst = mst;
        A->PathActive = TRUE;
        InterlockedExchange(&A->ShownSeq, A->FlipSeq - 1);
    } else {
        MW_SRC2 *s = &H->X[Src - 1];
        s->Width = P->W;
        s->Height = P->H;
        s->Target = o->Child;
        s->WinCfg = cfg;
        KeMemoryBarrier();
        s->WinMst = mst;
        s->Active = TRUE;
        InterlockedExchange(&s->ShownSeq, s->FlipSeq - 1);
    }
    MwLog(A, L"D4_Bind", Src << 28 | P->Out << 24 | (win ? o->Vp << 20 | o->Win << 16 : 0xFFu << 16) | (P->W / 8 & 0xFFFF));
    MwRepaint(A, Src);
}

/* ---- from one arrangement to another ---- */

static const MW_FOUR_PATH *PathOfOut(const MW_FOUR_SET *S, ULONG Out)
{
    for (ULONG i = 0; i < S->N; i++)
        if (S->P[i].Out == Out)
            return &S->P[i];
    return NULL;
}

/* The board to New. Best FALSE: the first output that cannot be set ends it
 * with its status. Best TRUE (the way back): the others go on. */
static NTSTATUS Go(MW_ADAPTER *A, const MW_FOUR_SET *New, BOOLEAN Best)
{
    static const mwh_u8 order[3] = { MW_OUT_HDMI0, MW_OUT_HDMI1, MW_OUT_DP };
    MW_HDMI *H = &A->Hdmi;
    mwh_u8 vp[MW_FOUR_OUTS];
    ULONG on = 0;
    NTSTATUS st = STATUS_SUCCESS;

    for (ULONG i = 0; i < New->N; i++)
        on |= 1u << New->P[i].Out;
    if (!MwFourPorts(H->FourPanelVp, on, vp))
        return STATUS_GRAPHICS_INVALID_VIDPN;

    /* The sources that lose or change what they show. */
    for (ULONG s = 0; s < MW_FOUR_OUTS; s++) {
        ULONG mask = 0;
        BOOLEAN keep = TRUE;
        if (H->FourSrcOut[s] == MW_OUT_NONE)
            continue;
        for (ULONG i = 0; i < New->N; i++) {
            const MW_FOUR_PATH *p = &New->P[i];
            if (p->Src != s)
                continue;
            mask |= 1u << p->Out;
            keep = keep && Same(A, p->Out, &p->T, vp[p->Out]) &&
                   p->W == (s == 0 ? A->SrcWidth : H->X[s - 1].Width) &&
                   p->H == (s == 0 ? A->SrcHeight : H->X[s - 1].Height);
        }
        if (!keep || mask == 0 || mask != H->FourSrcMask[s])
            Unbind(A, s);
    }
    /* No path at all: the ports go on as they are, on what they show. */
    if (New->N == 0) {
        MwHpdBlackEvent(A, 3);
        return STATUS_SUCCESS;
    }

    for (ULONG i = 0; i < ARRAYSIZE(order); i++) {
        ULONG o = order[i];
        if (H->Out[o].Vp != MW_OUT_NONE && ((on & (1u << o)) == 0 || !H->Out[o].Live || H->Out[o].Vp != vp[o]))
            Park(A, o);
    }
    if (H->Dsi && !(on & 1u) && H->PanelVp != MW_PANEL_OFF)
        PanelLight(A, FALSE);
    Overlay(A);
    if ((on & 1u) && H->PanelVp == MW_PANEL_OFF)
        PanelLight(A, TRUE);
    for (ULONG i = 0; i < ARRAYSIZE(order); i++) {
        ULONG o = order[i];
        const MW_FOUR_PATH *p = PathOfOut(New, o);
        NTSTATUS r;
        if (p == NULL || Same(A, o, &p->T, vp[o]))
            continue;
        r = SetOut(A, o, &p->T, vp[o]);
        if (!NT_SUCCESS(r)) {
            st = r;
            if (!Best)
                return st;
        }
    }
    for (ULONG s = 0; s < MW_FOUR_OUTS; s++) {
        const MW_FOUR_PATH *p = PathOfOut(New, H->FourSrcOut[s]);
        UINT deg = s == 0 ? A->RotDeg : H->X[s - 1].RotDeg;
        if (H->FourSrcOut[s] == MW_OUT_NONE || p == NULL || p->Src != s) {
            Bind(A, New, s);
            continue;
        }
        Describe(A, p);
        if (deg != (s == 0 ? A->RotDeg : H->X[s - 1].RotDeg))
            DupSet(A, s);
    }
    return st;
}

/* A duplicated source has one rotation: the panel's path's, or that of the
 * first path when that is another's (dual_calc.h MwDualCloneDeg). */
static void OneRotation(MW_FOUR_SET *S, ULONG Src)
{
    const MW_FOUR_PATH *first = NULL, *panel = NULL, *other = NULL;
    UINT deg;

    for (ULONG i = 0; i < S->N; i++) {
        const MW_FOUR_PATH *q = &S->P[i];
        if (q->Src != Src)
            continue;
        if (first == NULL)
            first = q;
        if (q->Out == MW_OUT_PANEL)
            panel = q;
        else if (other == NULL || other->Deg == MW_DUAL_DEG_NONE)
            other = q;
    }
    deg = MwDualCloneDeg(panel != NULL ? panel->Deg : MW_DUAL_DEG_NONE, other != NULL ? other->Deg : MW_DUAL_DEG_NONE,
                         first != panel, MW_DUAL_DEG_NONE);
    for (ULONG i = 0; i < S->N; i++)
        if (S->P[i].Src == Src)
            S->P[i].Deg = deg;
}

/* CommitVidPn. Any set of the outputs, each from any source. Trace:
 * D4_Commits, D4_Commit (a nibble a source, source 0 lowest: its output,
 * 0xF none), D4_Dup (the same, for a source on several: its outputs, a bit
 * each), D4_CommitWhy (dual_calc.h's topology reason, or 0x10 a mode
 * that is not ours, 0x20 | MW_FOUR_*), D4_CommitStatus, D4_Fails,
 * D4_Back (the way back after a failure: its status). */
NTSTATUS MwFourCommit(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, const DXGKARG_COMMITVIDPN *Arg)
{
    MW_HDMI *H = &A->Hdmi;
    D3DKMDT_HVIDPN vidpn = Arg->hFunctionalVidPn;
    D3DKMDT_HVIDPNTOPOLOGY topo;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
    const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL, *next;
    MW_FOUR_SET *want, *old;
    MW_TIMING *m;
    MW_DUAL_PATH p[MW_DUAL_SOURCES_MAX];
    MW_DUAL_SUPPATH tp[4] = { 0 };
    ULONG why = 0, all = 0, map = 0xFFFF, dup = 0, sum = 0, on = 0;
    PATHS paths;
    mwh_u8 vp[MW_FOUR_OUTS];
    NTSTATUS st;

    want = (MW_FOUR_SET *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 2 * sizeof(*want) + MW_HDMI_MODES * sizeof(*m), MW_TAG);
    if (want == NULL)
        return STATUS_NO_MEMORY;
    old = want + 1;
    m = (MW_TIMING *)(old + 1);
    MwLog(A, L"D4_Commits", ++H->DualCommits);
    st = V->pfnGetTopology(vidpn, &topo, &ti);
    if (!NT_SUCCESS(st)) {
        ExFreePoolWithTag(want, MW_TAG);
        return st;
    }
    Paths(A, V, vidpn, &paths);
    st = ti->pfnAcquireFirstPathInfo(topo, &path);
    while (st == STATUS_SUCCESS && path != NULL) {
        UINT w = 0, h = 0;
        if (all < ARRAYSIZE(tp))
            MwHpdSupPath(A, V, vidpn, path, &tp[all]);
        all++;
        /* A path with no source mode pinned is being switched off. */
        if (MwHpdPinnedSource(V, vidpn, path->VidPnSourceId, &w, &h)) {
            ULONG o = MwOutOfChild(A, path->VidPnTargetId), k, khz = 0, mask = Group(H, &paths, path->VidPnSourceId);
            BOOLEAN any;
            LONG t;
            if (want->N >= ARRAYSIZE(want->P) || o == MW_OUT_NONE) {
                why = 0x10;
            } else {
                k = MwHpdTargetModes(A, path->VidPnTargetId, m);
                t = MwHpdPinnedTarget(A, V, vidpn, path->VidPnTargetId, m, k, &any);
                for (ULONG i = 0; !any && i < k && t < 0; i++)
                    if (mask != 0 ? ShowKhz(H, mask, o, &m[i], w, h) != 0 : m[i].HDisplay == w && m[i].VDisplay == h)
                        t = (LONG)i;
                if (t >= 0)
                    khz = mask != 0 ? ShowKhz(H, mask, o, &m[t], w, h)
                                    : m[t].HDisplay == w && m[t].VDisplay == h ? Cost(H, o, m[t].Clock) : 0;
                if (khz == 0 || (mask != 0 && !Holds(H, mask, w, h))) {
                    why = 0x10;
                } else {
                    MW_FOUR_PATH *u = &want->P[want->N];
                    u->Src = path->VidPnSourceId;
                    u->Out = o;
                    u->W = w;
                    u->H = h;
                    u->Deg = MwPathDegrees(path->ContentTransformation.Rotation);
                    u->T = m[t];
                    p[want->N].Src = (mwh_u8)min(u->Src, 0xFFu);
                    p[want->N].Tgt = (mwh_u8)min(path->VidPnTargetId, 0xFFu);
                    p[want->N].RotIdentity = 1;         /* every source turns its own */
                    sum += khz;
                    on |= 1u << o;
                    want->N++;
                }
            }
        }
        st = ti->pfnAcquireNextPathInfo(topo, path, &next);
        ti->pfnReleasePathInfo(topo, path);
        path = next;
    }
    if (why == 0)
        why = MwFourTopo(p, want->N, H->Children, H->Sources, H->DupSetting);
    if (why == 0 && !MwFourPorts(H->FourPanelVp, on, vp))
        why = 0x20 | MW_FOUR_NO_PORT;
    if (why == 0 && sum > H->FourBudget)
        why = 0x20 | MW_FOUR_OVER;
    MwHpdSupRing(A, TRUE, MwDualSupWord(all, why == 0, why & 7, 0, 3, tp), MwDualSupWordX(all, tp));
    MwLog(A, L"D4_CommitWhy", why);
    if (why != 0) {
        A->CommitsNotOurs++;
        MwLog(A, L"D4_Fails", ++H->DualFails);
        MwHpdComEnd(A, MW_DCOM_REFUSED, STATUS_GRAPHICS_INVALID_VIDPN);
        ExFreePoolWithTag(want, MW_TAG);
        return STATUS_GRAPHICS_INVALID_VIDPN;
    }
    for (ULONG s = 0; s < MW_FOUR_OUTS; s++) {
        ULONG mask;
        const MW_FOUR_PATH *l = LeadOf(H, want, s, &mask);
        if (l == NULL)
            continue;
        map = (map & ~(0xFu << (4 * s))) | l->Out << (4 * s);
        if ((mask & (mask - 1)) == 0)
            continue;
        dup |= mask << (4 * s);
        OneRotation(want, s);
    }
    MwLog(A, L"D4_Commit", map);
    MwLog(A, L"D4_Dup", dup);
    if (want->N == 0)
        A->CommitsNoPath++;
    else
        A->CommitsPinned++;

    *old = H->Set;
    st = Go(A, want, FALSE);
    if (NT_SUCCESS(st)) {
        H->Set = *want;
    } else {
        /* Windows keeps the VidPN it had, and its primaries. */
        MwLog(A, L"D4_Fails", ++H->DualFails);
        MwLog(A, L"D4_Back", (ULONG)Go(A, old, TRUE));
    }
    MwLog(A, L"D4_CommitStatus", (ULONG)st);
    MwLog(A, L"CommitStatus", (ULONG)st);
    MwHpdComEnd(A, NT_SUCCESS(st) ? (want->N ? MW_DCOM_OK : MW_DCOM_NOPATH) : MW_DCOM_STEPS, st);
    if (want->N != 0)
        MwHpdBaseline(A);
    ExFreePoolWithTag(want, MW_TAG);
    return st;
}

/* A rotation changed without a commit (display.c): source Src's. */
void MwFourRotate(MW_ADAPTER *A, ULONG Src, UINT Deg)
{
    /* The same again: a gamma ramp, or the other path of a duplicated source. */
    if (Deg == ~0u || Src >= A->Hdmi.Sources || Deg == (Src == 0 ? A->RotDeg : A->Hdmi.X[Src - 1].RotDeg))
        return;
    if (Src == 0)
        MwSetRotation(A, Deg, L"UpdatePathRotation");
    else
        A->Hdmi.X[Src - 1].RotDeg = Deg;
    for (ULONG i = 0; i < A->Hdmi.Set.N; i++)
        if (A->Hdmi.Set.P[i].Src == Src)
            A->Hdmi.Set.P[i].Deg = Deg;
    DupSet(A, Src);
}

/* The bugcheck screen (display.c MwSystemDisplayEnable, any IRQL): A->Fb,
 * A->FbVa and A->RotDeg those of the source that shows Target, or of any
 * that is on when none does, source 0 first. Its window goes onto the
 * framebuffer. FALSE: nothing is on. */
BOOLEAN MwFourBugScreen(MW_ADAPTER *A, ULONG Target)
{
    MW_HDMI *H = &A->Hdmi;
    MW_SRC2 *s = NULL;

    for (ULONG n = 0; n < MW_OUTS; n++)         /* a duplicated source's other output: that source */
        for (LONG i = 0; i < H->Dup[n].N; i++)
            if (H->Dup[n].M[i].Target == Target)
                Target = n == 0 ? H->ActiveTarget : H->X[n - 1].Target;
    if (A->FbVa != NULL && A->PathActive && H->ActiveTarget == Target)
        return TRUE;
    for (ULONG x = 0; x < MW_SRC_EXTRA && s == NULL; x++)
        if (H->X[x].Active && H->X[x].FbVa != NULL && H->X[x].Target == Target)
            s = &H->X[x];
    if (s == NULL && A->FbVa != NULL)
        return TRUE;
    for (ULONG x = 0; x < MW_SRC_EXTRA && s == NULL; x++)
        if (H->X[x].Active && H->X[x].FbVa != NULL)
            s = &H->X[x];
    if (s == NULL)
        return FALSE;
    A->Fb.PhysicAddress = s->FbPa;
    A->Fb.Width = s->FbW;
    A->Fb.Height = s->FbH;
    A->Fb.Pitch = s->FbPitch;
    A->FbVa = s->FbVa;
    A->FbSize = s->FbSize;
    A->RotDeg = s->RotDeg;
    A->ScanShowing = FALSE;
    if (s->WinMst != 0)
        MwScanWinToFb(A, s->WinMst, s->WinCfg, s->FbPa.LowPart);
    H->Dup[s - H->X + 1].Lead = s->FbPa.LowPart;
    MwDupPush(A, &H->Dup[s - H->X + 1]);
    return TRUE;
}

/* From MwStopDeviceAndReleasePostDisplayOwnership, before the stop: what
 * Basic Display gets. Source 0's screen when it has one, else the panel's
 * or another's that is on. */
void MwFourHandBack(MW_ADAPTER *A, DXGK_DISPLAY_INFORMATION *D)
{
    MW_HDMI *H = &A->Hdmi;

    if (A->PathActive && A->FbVa != NULL)
        return;
    for (ULONG i = 0; i < H->Set.N; i++) {
        const MW_SRC2 *s;
        if (H->Set.P[i].Src == 0)
            continue;
        s = &H->X[H->Set.P[i].Src - 1];
        if (s->Active && s->WinMst != 0) {
            D->PhysicAddress = s->FbPa;
            D->Width = s->FbW;
            D->Height = s->FbH;
            D->Pitch = s->FbPitch;
            return;
        }
    }
}

/* With Per_*: each port as the hardware has it. D4_Vp<n>: VP_DSP_CTRL's
 * low half | VP_INT_RAW << 16 (bit 20: POST_BUF_EMPTY since the last look,
 * the port ran out of pixels; it is cleared here). D4_W<n>: Esmart n's
 * address. D4_Empty counts the ports that did. D4_Out<n>: an output's mode
 * sets | failures << 16. */
void MwFourTrace(MW_ADAPTER *A)
{
    static const PCWSTR pn[4] = { L"D4_Vp0", L"D4_Vp1", L"D4_Vp2", L"D4_Vp3" };
    static const PCWSTR wn[4] = { L"D4_W0", L"D4_W1", L"D4_W2", L"D4_W3" };
    static const PCWSTR on[4] = { L"D4_Out0", L"D4_Out1", L"D4_Out2", L"D4_Out3" };
    MW_HDMI *H = &A->Hdmi;
    ULONG v[4], w[4];

    if (!MwHdmiPowered(A))
        return;
    Lock(&H->HwLock);
    for (ULONG i = 0; i < 4; i++) {
        ULONG raw = VR(H, R88H_VP_INT_RAW(i)), ctrl = VR(H, R88H_VP(i) + R88H_VP_DSP_CTRL);
        v[i] = (ctrl & 0xFFFF) | (raw & 0xFFFF) << 16;
        w[i] = (VR(H, R88H_ESMART(i) + R88H_WIN_REGION0_CTRL) & 1) ? VR(H, R88H_ESMART(i) + R88H_WIN_YRGB_MST) : 0;
        if ((raw & (1u << 4)) && !(ctrl & R88H_DSP_STANDBY) && !(H->Busy & (LONG)(1u << i))) {
            H->FourEmpty++;
            VW(H, R88H_VP_INT_CLR(i), 1u << 20 | 1u << 4);
        }
    }
    Unlock(&H->HwLock);
    for (ULONG i = 0; i < 4; i++) {
        MwLog(A, pn[i], v[i]);
        MwLog(A, wn[i], w[i]);
        MwLog(A, on[i], (H->Out[i].ModeSets & 0xFFFF) | H->Out[i].Fails << 16);
    }
    MwLog(A, L"D4_Empty", H->FourEmpty);
    MwLog(A, L"D4_DupCopies", H->DupCopies);
    MwLog(A, L"D4_DupSkips", H->DupSkips);
    MwLog(A, L"D4_DupVsyncs", H->DupVsyncs);
    if (H->DupCopies != 0 && A->PerfHz != 0) {
        MwLog(A, L"D4_DupUsAvg", (ULONG)(H->DupTicks * 1000000 / A->PerfHz / H->DupCopies));
        MwLog(A, L"D4_DupUsMax", (ULONG)(H->DupMaxTicks * 1000000 / A->PerfHz));
    }
}
