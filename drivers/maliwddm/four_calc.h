/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Displays4 (four.c, docs/dev/FOUR-DISPLAYS.md): the arithmetic of up to four
 * displays at once on the RK3588. Which port and window an output gets, the
 * overlay for that, what a set of modes may ask of the VOP2, and when each
 * source's emulated vsync is due. No register is touched here.
 *
 * Ports (mainline Linux rockchip_vop2_reg.c rk3588_vop_video_ports,
 * rk3588_set_intf_mux, rk3588_get_mipi_port_mux):
 *   VP0 to VP2   4096x2304, 600 MHz, any of HDMI0, HDMI1, DP0
 *   VP3          2048x1536, 200 MHz, 8 bits: the DSI panel only
 * The panel is never moved: it stays on the port the firmware lit it on. On
 * VP3, or without a panel, there is a port for each of the others. On VP2
 * (firmware without the four display option) VP0 and VP1 are left, so any
 * two of the three others.
 *
 * Plain C with no WDK header, for tests/displays4-host.
 */
#pragma once
#include "rk3588_dp_calc.h"

#define MW_FOUR_PANEL       0u          /* MW_OUT_* (maliwddm.h) */
#define MW_FOUR_HDMI0       1u
#define MW_FOUR_HDMI1       2u
#define MW_FOUR_DP          3u
#define MW_FOUR_OUTS        4u
#define MW_FOUR_NONE        0xFFu

/* ---- ports and windows ---- */

/* The Esmart of each port. PanelWin: the panel's, the firmware's. HDMI1 and
 * the panel share AXI bus 1 (Esmart2, Esmart3), HDMI0 and DP bus 0. */
MW_HC_INLINE unsigned MwFourWin(unsigned PanelVp, unsigned PanelWin, unsigned Vp)
{
    if (Vp == PanelVp)
        return PanelWin;
    return Vp == 0 ? 0u : Vp == 1 ? 1u : PanelWin == 3 ? 2u : 3u;
}

/* The port of every output in On (a bit each), MW_FOUR_NONE for one that is
 * off. PanelVp 2 or 3, MW_FOUR_NONE without a panel. 0 when there are not
 * enough ports. With the panel on VP2, HDMI1 is on VP1, or on VP0 while DP,
 * which is always on VP1, is in use too. */
MW_HC_INLINE int MwFourPorts(unsigned PanelVp, unsigned On, mwh_u8 Vp[MW_FOUR_OUTS])
{
    unsigned ext = (On >> MW_FOUR_HDMI0) & 7u;

    for (unsigned o = 0; o < MW_FOUR_OUTS; o++)
        Vp[o] = MW_FOUR_NONE;
    if ((On & 1u) && PanelVp == MW_FOUR_NONE)
        return 0;
    if (On & 1u)
        Vp[MW_FOUR_PANEL] = (mwh_u8)PanelVp;
    if (PanelVp == 2 && ext == 7)
        return 0;
    if (On & (1u << MW_FOUR_HDMI0))
        Vp[MW_FOUR_HDMI0] = 0;
    if (On & (1u << MW_FOUR_DP))
        Vp[MW_FOUR_DP] = 1;
    if (On & (1u << MW_FOUR_HDMI1))
        Vp[MW_FOUR_HDMI1] = PanelVp != 2 ? 2 : (On & (1u << MW_FOUR_DP)) ? 0 : 1;
    return 1;
}

/* OVL_LAYER_SEL and OVL_PORT_SEL for a port each: two layers a port, the
 * Esmart at the bottom, a Cluster window that stays off above it, as
 * mainline has it with four ports. With the panel's window Esmart2 these
 * are 0x46571302 and 0xB4B47531. */
MW_HC_INLINE void MwFourOverlay(unsigned PanelWin, mwh_u32 *PortSel, mwh_u32 *LayerSel)
{
    static const mwh_u8 clusterOf[4] = { 0, 1, 3, 2 };          /* by port */
    static const mwh_u8 clusterId[4] = { 0, 1, 4, 5 };          /* layer_sel_id */
    mwh_u32 ps = 0x7531u, ls = 0;

    for (unsigned vp = 0; vp < 4; vp++) {
        unsigned e = MwFourWin(3, PanelWin, vp), c = clusterOf[vp];
        ls |= (MwR88EsmartLayerId(e) | (mwh_u32)clusterId[c] << 4) << (8 * vp);
        ps |= (mwh_u32)vp << (16 + 2 * c) | (mwh_u32)vp << R88H_PORT_SEL_ESMART_SHIFT(e);
    }
    *PortSel = ps;
    *LayerSel = ls;
}

/* DSP_IF_EN's outputs as they run: each one's port, MW_FOUR_NONE when off
 * or on a port it cannot be on. Mipi: which DSI host, for the panel. */
MW_HC_INLINE void MwFourLit(mwh_u32 IfEn, mwh_u8 Vp[MW_FOUR_OUTS], unsigned *Mipi)
{
    unsigned m1 = (IfEn >> 21) & 3;

    for (unsigned o = 0; o < MW_FOUR_OUTS; o++)
        Vp[o] = MW_FOUR_NONE;
    *Mipi = 0;
    if (IfEn & R88H_IF_MIPI0)
        Vp[MW_FOUR_PANEL] = (IfEn >> 20) & 1 ? 3 : 2;
    if ((IfEn & R88H_IF_MIPI1) && m1 <= 1) {
        Vp[MW_FOUR_PANEL] = m1 ? 3 : 2;
        *Mipi = 1;
    }
    if ((IfEn & R88H_IF_HDMI0) && ((IfEn >> 16) & 3) != 3)
        Vp[MW_FOUR_HDMI0] = (mwh_u8)((IfEn >> 16) & 3);
    if ((IfEn & R88H_IF_HDMI1) && ((IfEn >> 18) & 3) != 3)
        Vp[MW_FOUR_HDMI1] = (mwh_u8)((IfEn >> 18) & 3);
    if ((IfEn & R88D_IF_DP0) && ((IfEn >> R88D_IF_DP0_MUX_SHIFT) & 3) != 3)
        Vp[MW_FOUR_DP] = (mwh_u8)((IfEn >> R88D_IF_DP0_MUX_SHIFT) & 3);
}

/* ---- what a set of modes may ask for ---- */

/* The sum of the pixel clocks of all lit outputs. Not a measured limit: it
 * is what three displays may ask for without Displays4 (two at 3840x2160
 * and 60 Hz and the panel), at 4 bytes a pixel 5 GB/s. Displays4MaxMHz. */
#define MW_FOUR_BUDGET_KHZ  1260000u
#define MW_FOUR_PORT_KHZ    600000u

/* IsSupportedVidPn's path reasons past hpd.c's (0 to 5), MW_FOUR_OK: fine. */
#define MW_FOUR_OK          0u
#define MW_FOUR_NO_PORT     6u          /* more outputs than ports */
#define MW_FOUR_OVER        7u          /* together over the budget */

/* A timing an external output's port can run. */
MW_HC_INLINE int MwFourTimingOk(const MW_TIMING *T, unsigned long long FbBytes)
{
    return T->HDisplay != 0 && T->VDisplay != 0 && T->HDisplay <= 4096 && T->VDisplay <= 2304 &&
           T->Clock <= MW_FOUR_PORT_KHZ && (unsigned long long)T->HDisplay * 4 * T->VDisplay <= FbBytes;
}

/* What a path may still choose costs at least this: its lowest clock, of
 * the timings of the size pinned on its source when one is (W not 0). 0 for
 * no timing at all. */
MW_HC_INLINE mwh_u32 MwFourLeast(const MW_TIMING *M, unsigned N, unsigned W, unsigned H)
{
    mwh_u32 k = 0;

    for (unsigned i = 0; i < N; i++)
        if ((W == 0 || (M[i].HDisplay == W && M[i].VDisplay == H)) && (k == 0 || M[i].Clock < k))
            k = M[i].Clock;
    return k;
}

/* Of the N timings of a path, those that fit next to Others kHz, in place
 * and in order. The count left. */
MW_HC_INLINE unsigned MwFourFit(MW_TIMING *M, unsigned N, mwh_u32 Others, mwh_u32 Budget)
{
    unsigned k = 0;

    for (unsigned i = 0; i < N; i++)
        if (Others < Budget && M[i].Clock <= Budget - Others)
            M[k++] = M[i];
    return k;
}

/* ---- Duplicate ----
 *
 * One source on several outputs. All of them read one buffer, each through
 * its own window, which scales it onto the output's own timing with black
 * around it (MwR88CloneScale). The panel's window is never scaled, so with
 * the panel among them the source has the panel's size. */

/* What the window of an output at T reads to show a W x H picture, as a
 * pixel clock: T's own, more when the picture is scaled down. 0: it cannot
 * (up to 8 times up, under 2 times down, a port's 600 MHz). */
MW_HC_INLINE mwh_u32 MwFourShowKhz(const MW_TIMING *T, unsigned W, unsigned H)
{
    MW_R88_SCL s;
    unsigned long long px = (unsigned long long)W * H, k = T->Clock;

    if (W == T->HDisplay && H == T->VDisplay)
        return T->Clock;
    if (W > 4096 || H > 4096 || !MwR88CloneScale(W, H, T->HDisplay, T->VDisplay, &s))
        return 0;
    if (px > (unsigned long long)s.W * s.H)
        k = (k * px + (unsigned long long)s.W * s.H - 1) / ((unsigned long long)s.W * s.H);
    return k > MW_FOUR_PORT_KHZ ? 0 : (mwh_u32)k;
}

/* The same for a desktop the panel turns: it has to fit both ways up. */
MW_HC_INLINE mwh_u32 MwFourShowTurnedKhz(const MW_TIMING *T, unsigned W, unsigned H)
{
    mwh_u32 a = MwFourShowKhz(T, W, H), b = MwFourShowKhz(T, H, W);

    return a == 0 || b == 0 ? 0 : a > b ? a : b;
}

/* MwDualCheckN where a source may have several targets (Dup). */
MW_HC_INLINE unsigned MwFourTopo(const MW_DUAL_PATH *P, unsigned N, unsigned Targets, unsigned Sources, int Dup)
{
    if (!Dup)
        return MwDualCheckN(P, N, Targets, Sources);
    if (N > Targets)
        return MW_DUAL_TOO_MANY;
    for (unsigned i = 0; i < N; i++) {
        if (P[i].Src >= Sources || P[i].Tgt >= Targets)
            return MW_DUAL_BAD_ID;
        for (unsigned j = 0; j < i; j++)
            if (P[j].Tgt == P[i].Tgt)
                return MW_DUAL_TGT_TWICE;
    }
    return MW_DUAL_OK;
}

/* ---- the framebuffers ----
 *
 * One for each external output, contiguous, below 4 GB: what its window
 * shows while no primary can (a mode set, D3, the bugcheck screen, flips
 * copied). Sizes tried in turn; an output takes no mode larger than its
 * own. On a board with less than 6 GB of memory only the first output gets
 * the largest (65 MB in all in place of 97). 0: no more sizes. */
MW_HC_INLINE mwh_u32 MwFourFbPixels(unsigned Try, mwh_u32 MaxPixels, unsigned Nth, mwh_u32 RamMb)
{
    static const mwh_u32 size[3] = { 3840u * 2160, 2560u * 1600, 1920u * 1200 };
    unsigned i = 0;

    if (RamMb != 0 && RamMb < 6144 && Nth != 0)
        i = 1;
    if (Try == 0 && MaxPixels < size[i])
        return MaxPixels;
    while (i < 3 && size[i] > MaxPixels)
        i++;
    if (MaxPixels < size[0] && i < 3 && size[i] < MaxPixels && Try != 0)
        Try--;                          /* MaxPixels itself was the first */
    i += Try;
    return i < 3 ? size[i] : 0;
}

/* ---- the emulated vsync, a period a source ---- */

typedef struct _MW_FOUR_VS {
    unsigned long long Base, Period, N; /* tick n is due at Base + n * Period (100 ns) */
} MW_FOUR_VS;

/* At Now: the sources (a bit each) whose tick is due, and in *Next when to
 * look again (0: no source). Want[s] is the source's period now, 0 for one
 * that is off; a changed one starts anew. Ticks missed are skipped. A tick
 * due within 0.2 ms is taken with this one, so that sources in step stay
 * one interrupt. */
#define MW_FOUR_VS_SLACK    2000ull
MW_HC_INLINE unsigned MwFourVsync(MW_FOUR_VS *V, const unsigned long long *Want, unsigned Count,
                                  unsigned long long Now, unsigned long long *Next)
{
    unsigned due = 0;

    *Next = 0;
    for (unsigned s = 0; s < Count; s++) {
        unsigned long long at;
        if (Want[s] == 0) {
            V[s].Period = 0;
            continue;
        }
        if (V[s].Period != Want[s]) {
            V[s].Period = Want[s];
            V[s].Base = Now;
            V[s].N = 1;
        }
        at = V[s].Base + V[s].N * V[s].Period;
        if (at <= Now + MW_FOUR_VS_SLACK) {
            due |= 1u << s;
            V[s].N = (Now + MW_FOUR_VS_SLACK - V[s].Base) / V[s].Period + 1;
            at = V[s].Base + V[s].N * V[s].Period;
        }
        if (*Next == 0 || at < *Next)
            *Next = at;
    }
    return due;
}
