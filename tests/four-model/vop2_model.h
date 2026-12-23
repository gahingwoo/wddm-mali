/* SPDX-License-Identifier: GPL-2.0 */
/*
 * A host model of the RK3588 VOP2: which port shows which buffer at which
 * timing, from the register writes a driver makes, and what is wrong with
 * them. Plain C, no driver header. It knows the ports, the overlay, the
 * windows, the output muxes, DCLK_VOP0..3 and the two GRF bits that let
 * HDMI out. It does not know the HDMI, DP and DSI controllers, the PHYs or
 * the IOMMU translation. A pass here is not a picture on a screen.
 *
 *   VM m;
 *   VmInit(&m, VM_FW_PANEL_VP2);       what the firmware leaves (or
 *                                      VM_FW_PANEL_VP3, VM_FW_NONE)
 *   m.PhyKhz[0] = 594000;              an HDMI PHY PLL runs (0: off)
 *   VmBegin(&m, 1u << 0);              from here only port 0 may change
 *   VmWr(&m, VM_VOP, off, value);      or VmWrPa(&m, physical address, value)
 *   VmEnd(&m);
 *   VmCheck(&m);                       the state as it is now
 *   m.Issues, m.Issue[]                everything found so far
 *   VmShows(&m, vp, &p), VmDump(&m, stdout)
 *
 * VmWrPa and VmRdPa return 0 for an address the model does not own: a
 * harness keeps its own memory for those. PhyKhz has to come from the
 * harness, as the PHY is not modelled.
 *
 * When a write acts:
 *   port and window registers   at the port's config done (a window's port
 *                               is OVL_PORT_SEL's). m.Defer 1: only at the
 *                               next VmFrame of that port
 *   OVL_PORT_SEL, _LAYER_SEL    at once with OVL_CTRL bit 28, else at the
 *                               config done of the port in OVL_CTRL 31:30
 *   DSP_IF_EN, _CTRL            at once with DSP_IF_POL bit 28, else at any
 *                               config done
 * A read of a register that is latched gives the value in use, not the last
 * one written (Linux polls OVL_PORT_SEL for that).
 *
 * Sources: mainline Linux rockchip_drm_vop2.[ch], rockchip_vop2_reg.c,
 * clk-rk3588.c. VP3's 200 MHz is from edk2-rk3588's Vop2Dxe. BudgetKhz is a
 * choice (DESIGN.md), not a hardware limit.
 */
#pragma once
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { VM_VOP, VM_CRU, VM_VOP_GRF, VM_VO1_GRF, VM_BLOCKS };
enum { VM_FW_NONE, VM_FW_PANEL_VP2, VM_FW_PANEL_VP3 };
enum { VM_HDMI0, VM_HDMI1, VM_DP0, VM_DP1, VM_MIPI0, VM_MIPI1, VM_EDP0, VM_EDP1, VM_OUTS };

typedef enum {
    VM_E_NONE,
    VM_E_CFG_DONE,          /* config done without its mask or bit 15, or for several ports */
    VM_E_PENDING,           /* a running port has writes no config done followed */
    VM_E_FOREIGN,           /* another running port's own register written (VmBegin) */
    VM_E_SHARED,            /* a shared register's field of another running port changed */
    VM_E_CLOCK_SHARED,      /* a PLL a running port uses changed, or another port's DCLK */
    VM_E_NO_MASK,           /* a CRU or GRF write whose upper half selects nothing */
    VM_E_OVL_RACE,          /* overlay written again before the last value was in use */
    VM_E_NO_OUTPUT,         /* a running port drives nothing */
    VM_E_TWO_OUTPUTS,       /* a port drives several outputs */
    VM_E_BAD_MUX,           /* an output on a port that cannot drive it */
    VM_E_NO_CLOCK,          /* DCLK gated, or its PHY PLL off */
    VM_E_WRONG_PHY,         /* HDMI not on its own PHY's clock */
    VM_E_LIMIT,             /* a port over its size or clock */
    VM_E_BUDGET,            /* all ports together over BudgetKhz */
    VM_E_TIMING,            /* totals and active area that make no picture */
    VM_E_DIV,               /* CLK_CTRL or DSP_IF_CTRL dividers wrong for the output */
    VM_E_DEPTH,             /* 10 bit output mode on VP3 */
    VM_E_BG_DLY,            /* BG_MIX_CTRL or PRE_SCAN not the port's */
    VM_E_LAYER,             /* a window on no layer, or on another port's */
    VM_E_WIN_TWICE,         /* a window on two layers: two ports or two mixers read it */
    VM_E_WINDOW,            /* a window's size, place, pitch or scaling */
    VM_E_AXI,               /* bus or read ids that are not the window's, or shared */
    VM_E_POWER,             /* the Esmart power domain is off */
    VM_E_GRF,               /* HDMI not let out in VOP_GRF_CON2 */
    VM_E_COUNT
} VM_ERR;

typedef struct { VM_ERR Err; int Vp; char Text[120]; } VM_ISSUE;

typedef struct {
    int On;                 /* the port runs */
    int Out;                /* VM_HDMI0.., -1 none */
    int Win;                /* 0..3 Cluster, 4..7 Esmart 0..3: the top one, -1 none (black) */
    uint32_t Addr, Pitch, W, H, X, Y;
    uint32_t HDisplay, VDisplay, HTotal, VTotal, PixelKhz, RefreshMilliHz;
} VM_PICTURE;

#define VM_MAX_ISSUES 64
#define VM_VOP_WORDS  (0x8000 / 4)
typedef struct {
    uint32_t Sh[VM_VOP_WORDS], Ac[VM_VOP_WORDS];    /* the VOP2: written, in use */
    uint32_t Cru[0x1000 / 4], VopGrf[0x400], Vo1Grf[0x400];
    uint32_t PhyKhz[2];
    uint32_t BudgetKhz;     /* sum of the pixel clocks, 0: not checked */
    unsigned Defer, Pend;
    int OvlDirty;
    unsigned Mask;          /* VmBegin's ports, 0: not said */
    unsigned Issues;        /* all of them; Issue[] keeps the first ones */
    VM_ISSUE Issue[VM_MAX_ISSUES];
} VM;

#define VM_CFG_DONE   0x000u
#define VM_IF_EN      0x028u
#define VM_IF_CTRL    0x02Cu
#define VM_IF_POL     0x030u
#define VM_PD_CTRL    0x034u
#define VM_INT_CLR(v) (0x0A4u + (v) * 0x10u)
#define VM_INT_RAW(v) (0x0ACu + (v) * 0x10u)
#define VM_OVL_CTRL   0x600u
#define VM_LAYER_SEL  0x604u
#define VM_PORT_SEL   0x608u
#define VM_BG_MIX(v)  (0x6E0u + (v) * 4u)
#define VM_VP(v)      (0xC00u + (v) * 0x100u)
#define VM_WIN(w)     (0x1000u + (w) * 0x200u)
#define VM_SEL(n)     (0x300u + (n) * 4u)
#define VM_GATE(n)    (0x800u + (n) * 4u)
#define VM_PLL(n)     ((n) * 4u)
#define VM_STANDBY    0x80000000u
#define VMS(m, o)     ((m)->Sh[(o) / 4])
#define VMA(m, o)     ((m)->Ac[(o) / 4])

static const char *const VmOutName[VM_OUTS] = { "HDMI0", "HDMI1", "DP0", "DP1", "DSI0", "DSI1", "eDP0", "eDP1" };
static const char *const VmWinName[8] = { "Cluster0", "Cluster1", "Cluster2", "Cluster3",
                                          "Esmart0", "Esmart1", "Esmart2", "Esmart3" };
static const uint8_t VmLayerId[8] = { 0, 1, 4, 5, 2, 3, 6, 7 };
static const struct { uint32_t W, H, Khz, BgDly; } VmPort[4] = {
    { 4096, 2304, 600000, 54 }, { 4096, 2304, 600000, 54 }, { 4096, 2304, 600000, 52 }, { 2048, 1536, 200000, 52 },
};
static const struct { uint8_t Bus, Y, Uv; } VmAxi[4] = { { 0, 0x0A, 0x0B }, { 0, 0x0C, 0x01 }, { 1, 0x0A, 0x0B }, { 1, 0x0C, 0x0D } };

static inline void VmFail(VM *M, VM_ERR E, int Vp, const char *Fmt, ...)
{
    va_list a;
    if (M->Issues < VM_MAX_ISSUES) {
        VM_ISSUE *i = &M->Issue[M->Issues];
        i->Err = E;
        i->Vp = Vp;
        va_start(a, Fmt);
        vsnprintf(i->Text, sizeof(i->Text), Fmt, a);
        va_end(a);
    }
    M->Issues++;
}

static inline int VmHas(const VM *M, VM_ERR E)
{
    for (unsigned i = 0; i < M->Issues && i < VM_MAX_ISSUES; i++)
        if (M->Issue[i].Err == E)
            return 1;
    return 0;
}

/* ---- what the registers say ---- */

static inline int VmRunning(const VM *M, int Vp)
{
    return !(VMA(M, VM_VP(Vp)) & VM_STANDBY) && VMA(M, VM_VP(Vp) + 0x48) != 0;
}

/* The layers of a port: 1 and First..Last, or 0. */
static inline int VmLayers(uint32_t PortSel, int Vp, unsigned *First, unsigned *Last)
{
    unsigned first = 0, m = 8;
    for (int v = 0; v <= Vp; v++) {
        m = (PortSel >> (4 * v)) & 0xF;
        if (v < Vp && m < 8)
            first = m + 1;
    }
    *First = first;
    *Last = m;
    return m < 8 && m >= first;
}

static inline int VmWinPort(uint32_t PortSel, int Win) { return (int)((PortSel >> (16 + 2 * Win)) & 3); }

static inline int VmWinOn(const uint32_t *R, int Win) { return R[(VM_WIN(Win) + (Win < 4 ? 0 : 0x10)) / 4] & 1; }

/* The port output Out is on in IfEn: -1 off, -2 a mux value with no port. */
static inline int VmOutPort(uint32_t IfEn, int Out)
{
    static const uint8_t en[VM_OUTS] = { 3, 5, 0, 1, 6, 7, 2, 4 }, sh[VM_OUTS] = { 16, 18, 12, 14, 20, 21, 16, 18 };
    unsigned v;

    if (!((IfEn >> en[Out]) & 1))
        return -1;
    v = (IfEn >> sh[Out]) & 3;
    if (Out == VM_MIPI0)
        return (v & 1) ? 3 : 2;
    if (Out == VM_MIPI1)
        return v == 0 ? 2 : v == 1 ? 3 : v == 3 ? 1 : -2;
    return (int)v;
}

static inline uint32_t VmPllKhz(const VM *M, unsigned Con)
{
    uint32_t c0 = M->Cru[Con], c1 = M->Cru[Con + 1], m = c0 & 0x3FF, p = c1 & 0x3F, s = (c1 >> 6) & 7;
    int64_t k = (int16_t)(M->Cru[Con + 2] & 0xFFFF);
    return p == 0 ? 0 : (uint32_t)(((24000ll * 65536 * m + 24000ll * k) / ((int64_t)p * 65536)) >> s);
}

/* DCLK_VOP<Vp> in kHz, 0 when it does not run. *Phy: the HDMI PHY it comes
 * from, or -1. *Pll: the PLL's CON number, or 0. */
static inline uint32_t VmDclk(const VM *M, int Vp, int *Phy, unsigned *Pll)
{
    static const unsigned con[4] = { 112, 104, 88, 96 };       /* gpll, cpll, v0pll, aupll */
    uint32_t s111 = M->Cru[VM_SEL(111) / 4], s112 = M->Cru[VM_SEL(112) / 4], s113 = M->Cru[VM_SEL(113) / 4];
    uint32_t g52 = M->Cru[VM_GATE(52) / 4], g53 = M->Cru[VM_GATE(53) / 4], mux, div;
    int gated, sgated;

    *Phy = -1;
    *Pll = 0;
    switch (Vp) {
    case 0:  mux = (s111 >> 7) & 3; div = s111 & 0x7F; gated = (g52 >> 13) & 1; sgated = (g52 >> 10) & 1; break;
    case 1:  mux = (s111 >> 14) & 3; div = (s111 >> 9) & 0x1F; gated = g53 & 1; sgated = (g52 >> 11) & 1; break;
    case 2:  mux = (s112 >> 5) & 3; div = s112 & 0x1F; gated = (g53 >> 1) & 1; sgated = (g52 >> 12) & 1; break;
    default: mux = (s113 >> 7) & 3; div = s113 & 0x7F; gated = (g53 >> 2) & 1; sgated = 0; break;
    }
    if (Vp < 3) {
        unsigned par = (s112 >> (7 + 2 * Vp)) & 3;
        if (par == 1 || par == 2) {
            *Phy = (int)par - 1;
            return gated ? 0 : M->PhyKhz[*Phy];
        }
        if (par == 3)
            return 0;
    }
    *Pll = con[mux];
    return gated || sgated ? 0 : VmPllKhz(M, *Pll) / (div + 1);
}

/* Four pixels a clock: dclk_core is the pixel clock / 4. */
static inline uint32_t VmPixelKhz(const VM *M, int Vp)
{
    int phy;
    unsigned pll;
    uint64_t d = VmDclk(M, Vp, &phy, &pll);
    return (uint32_t)((d * 4) >> (VMA(M, VM_VP(Vp) + 0x0C) & 3));
}

static inline int VmShows(const VM *M, int Vp, VM_PICTURE *P)
{
    uint32_t b = VM_VP(Vp), ps = VMA(M, VM_PORT_SEL), ls = VMA(M, VM_LAYER_SEL), ha, va;
    unsigned first, last;

    memset(P, 0, sizeof(*P));
    P->Out = P->Win = -1;
    P->On = VmRunning(M, Vp);
    for (int o = 0; o < VM_OUTS; o++)
        if (VmOutPort(VMA(M, VM_IF_EN), o) == Vp && P->Out < 0)
            P->Out = o;
    if (!P->On)
        return 0;
    ha = VMA(M, b + 0x4C);
    va = VMA(M, b + 0x54);
    P->HTotal = VMA(M, b + 0x48) >> 16;
    P->VTotal = VMA(M, b + 0x50) >> 16;
    P->HDisplay = (ha & 0xFFFF) - (ha >> 16);
    P->VDisplay = (va & 0xFFFF) - (va >> 16);
    P->PixelKhz = VmPixelKhz(M, Vp);
    if (P->HTotal && P->VTotal)
        P->RefreshMilliHz = (uint32_t)(P->PixelKhz * 1000000ull / (P->HTotal * (uint64_t)P->VTotal));
    if (VmLayers(ps, Vp, &first, &last))
        for (unsigned l = first; l <= last; l++)
            for (int w = 0; w < 8; w++)
                if (((ls >> (4 * l)) & 7) == VmLayerId[w] && VmWinPort(ps, w) == Vp && VmWinOn(M->Ac, w))
                    P->Win = w;
    if (P->Win >= 0) {
        uint32_t w = VM_WIN(P->Win), c = P->Win < 4;
        P->Addr = VMA(M, w + (c ? 0x10 : 0x14));
        P->Pitch = (VMA(M, w + (c ? 0x18 : 0x1C)) & 0xFFFF) * 4;
        P->W = (VMA(M, w + 0x24) & 0xFFFF) + 1;
        P->H = (VMA(M, w + 0x24) >> 16) + 1;
        P->X = VMA(M, w + 0x28) & 0xFFFF;
        P->Y = VMA(M, w + 0x28) >> 16;
    }
    return 1;
}

/* ---- writes ---- */

static inline void VmLatchPort(VM *M, int Vp)
{
    uint32_t ctl = VMS(M, VM_OVL_CTRL);

    if (M->OvlDirty && !(ctl & (1u << 28)) && (int)(ctl >> 30) == Vp) {
        VMA(M, VM_PORT_SEL) = VMS(M, VM_PORT_SEL);
        VMA(M, VM_LAYER_SEL) = VMS(M, VM_LAYER_SEL);
        M->OvlDirty = 0;
    }
    memcpy(&VMA(M, VM_VP(Vp)), &VMS(M, VM_VP(Vp)), 0x100);
    for (int w = 0; w < 8; w++)
        if (VmWinPort(VMA(M, VM_PORT_SEL), w) == Vp)
            memcpy(&VMA(M, VM_WIN(w)), &VMS(M, VM_WIN(w)), 0x200);
    if (VMA(M, VM_VP(Vp)) & VM_STANDBY)
        VMA(M, VM_INT_RAW(Vp)) |= 1u << 6;
    M->Pend &= ~(1u << Vp);
}

/* A frame starts on Vp. */
static inline void VmFrame(VM *M, int Vp)
{
    if ((M->Pend >> Vp) & 1)
        VmLatchPort(M, Vp);
    if (VmRunning(M, Vp))
        VMA(M, VM_INT_RAW(Vp)) |= 1u | 1u << 5;
}

static inline int VmOther(const VM *M, int Vp) { return M->Mask != 0 && !((M->Mask >> Vp) & 1) && VmRunning(M, Vp); }

/* From here to VmEnd only the ports in Mask are being worked on: a change to
 * what any other running port uses is an issue. */
static inline void VmBegin(VM *M, unsigned Mask) { M->Mask = Mask; }
static inline void VmEnd(VM *M) { M->Mask = 0; }

static inline void VmCheckIf(VM *M, uint32_t Reg, uint32_t Old, uint32_t New)
{
    static const uint32_t div[VM_OUTS] = { 7u << 16, 7u << 20, 0, 0, 3u << 24, 3u << 26, 7u << 16, 7u << 20 };
    static const uint32_t pol[VM_OUTS] = { 0, 0, 7u << 8, 7u << 12, 0, 0, 0, 0 };
    uint32_t en = VMA(M, VM_IF_EN);

    for (int o = 0; o < VM_OUTS; o++) {
        int was = VmOutPort(Reg == VM_IF_EN ? Old : en, o), is = Reg == VM_IF_EN ? VmOutPort(New, o) : was;
        if (was >= 0 && VmOther(M, was) &&
            (was != is || (Reg == VM_IF_CTRL && ((Old ^ New) & div[o])) || (Reg == VM_IF_POL && ((Old ^ New) & pol[o]))))
            VmFail(M, VM_E_SHARED, was, "0x%03x changes %s of running VP%d", Reg, VmOutName[o], was);
        else if (is >= 0 && is != was && VmOther(M, is))
            VmFail(M, VM_E_SHARED, is, "0x%03x puts %s on running VP%d", Reg, VmOutName[o], is);
    }
}

static inline void VmCheckOvl(VM *M, uint32_t Ps, uint32_t Ls)
{
    uint32_t ops = VMA(M, VM_PORT_SEL), ols = VMA(M, VM_LAYER_SEL);

    for (int v = 0; v < 4; v++) {
        unsigned f0, l0, f1, l1;
        int a = VmLayers(ops, v, &f0, &l0), b = VmLayers(Ps, v, &f1, &l1), bad = 0;
        if (!VmOther(M, v))
            continue;
        bad = a != b || (a && (f0 != f1 || l0 != l1));
        for (unsigned l = f0; !bad && a && l <= l0; l++)
            bad = ((ols ^ Ls) >> (4 * l) & 7) != 0;
        for (int w = 0; w < 8; w++)
            if (VmWinOn(M->Ac, w) && VmWinPort(ops, w) != VmWinPort(Ps, w) && (VmWinPort(ops, w) == v || VmWinPort(Ps, w) == v))
                bad = 1;
        if (bad)
            VmFail(M, VM_E_SHARED, v, "the overlay of running VP%d changes", v);
    }
}

static inline void VmWrVop(VM *M, uint32_t Off, uint32_t Val)
{
    uint32_t old = VMS(M, Off);

    if (Off == VM_CFG_DONE) {
        unsigned vps = Val & 0xF;
        if (vps != 0 && (!(Val & 0x8000) || (vps & (Val >> 16)) != vps))
            VmFail(M, VM_E_CFG_DONE, -1, "config done 0x%08x: a bit without its mask or without bit 15", Val);
        if (vps & (vps - 1))
            VmFail(M, VM_E_CFG_DONE, -1, "config done 0x%08x: several ports at once", Val);
        if (!(Val & 0x8000))
            return;
        for (int v = 0; v < 4; v++)
            if (((vps & (Val >> 16)) >> v) & 1) {
                if (VmOther(M, v))
                    VmFail(M, VM_E_FOREIGN, v, "config done for running VP%d", v);
                M->Pend |= 1u << v;
                VMA(M, VM_IF_EN) = VMS(M, VM_IF_EN);
                VMA(M, VM_IF_CTRL) = VMS(M, VM_IF_CTRL);
                if (!M->Defer)
                    VmLatchPort(M, v);
            }
        return;
    }
    for (int v = 0; v < 4; v++) {
        if (Off == VM_INT_CLR(v)) {
            VMA(M, VM_INT_RAW(v)) &= ~((Val >> 16) & Val);
            return;
        }
        if (Val != old && VmOther(M, v) && ((Off >= VM_VP(v) && Off < VM_VP(v) + 0x100) || Off == VM_BG_MIX(v) || Off == 0x70u + v * 4u))
            VmFail(M, VM_E_FOREIGN, v, "0x%04x of running VP%d written", Off, v);
    }
    VMS(M, Off) = Val;
    if (Off >= VM_WIN(0) && Off < VM_WIN(8)) {
        int w = (int)((Off - VM_WIN(0)) / 0x200), v = VmWinPort(VMA(M, VM_PORT_SEL), w);
        if (Val != old && VmWinOn(M->Ac, w) && VmOther(M, v))
            VmFail(M, VM_E_FOREIGN, v, "0x%04x: %s is on running VP%d", Off, VmWinName[w], v);
        return;                                 /* in use at a config done */
    }
    if (Off >= VM_VP(0) && Off < VM_VP(4))
        return;
    switch (Off) {
    case VM_IF_EN:
    case VM_IF_CTRL:
        VmCheckIf(M, Off, old, Val);
        if (VMS(M, VM_IF_POL) & (1u << 28))
            VMA(M, Off) = Val;
        return;
    case VM_IF_POL:
        VmCheckIf(M, Off, old, Val);
        break;
    case VM_OVL_CTRL:
        for (int v = 0; v < 4; v++)
            if (((old ^ Val) >> v & 1) && VmOther(M, v))
                VmFail(M, VM_E_SHARED, v, "OVL_CTRL changes the YUV mode of running VP%d", v);
        if (M->OvlDirty && !(old & (1u << 28)) && (old >> 30) != (Val >> 30))
            VmFail(M, VM_E_OVL_RACE, (int)(old >> 30), "OVL_CTRL changes port before the overlay is in use");
        break;
    case VM_PORT_SEL:
    case VM_LAYER_SEL: {
        /* PORT_SEL and LAYER_SEL are written one after the other: judged
         * by what each write alone does to the other running ports. */
        uint32_t ps = Off == VM_PORT_SEL ? Val : VMS(M, VM_PORT_SEL), ls = Off == VM_LAYER_SEL ? Val : VMS(M, VM_LAYER_SEL);
        if (ps == VMA(M, VM_PORT_SEL) && ls == VMA(M, VM_LAYER_SEL))
            return;
        VmCheckOvl(M, ps, ls);
        if (VMS(M, VM_OVL_CTRL) & (1u << 28)) {
            VMA(M, Off) = Val;
        } else {
            M->OvlDirty = 1;
        }
        return;
    }
    default:
        break;
    }
    VMA(M, Off) = Val;
}

static inline void VmWrCru(VM *M, uint32_t Off, uint32_t Val)
{
    uint32_t mask = Val >> 16, was[4], *r = &M->Cru[Off / 4];
    unsigned pll, con = Off / 4;
    int phy, p[4];

    if (Off < 0x160 || Off >= 0xC00) {
        *r = Val;                               /* nothing here is the display's */
        return;
    }
    if (mask == 0 && Val != 0)
        VmFail(M, VM_E_NO_MASK, -1, "CRU 0x%03x = 0x%08x changes nothing: no mask", Off, Val);
    for (int v = 0; v < 4; v++) {
        was[v] = VmDclk(M, v, &phy, &pll);
        p[v] = phy;
        if (VmRunning(M, v) && pll != 0 && con >= pll && con < pll + 5 && ((*r ^ Val) & mask))
            VmFail(M, VM_E_CLOCK_SHARED, v, "PLL register 0x%03x: running VP%d uses that PLL", Off, v);
    }
    *r = (*r & ~mask) | (Val & mask);
    for (int v = 0; v < 4; v++) {
        uint32_t now = VmDclk(M, v, &phy, &pll);
        if (VmOther(M, v) && (now != was[v] || phy != p[v]))
            VmFail(M, VM_E_CLOCK_SHARED, v, "CRU 0x%03x changes the DCLK of running VP%d", Off, v);
    }
}

static inline void VmWr(VM *M, int Block, uint32_t Off, uint32_t Val)
{
    static const uint32_t size[VM_BLOCKS] = { 0x8000, 0x1000, 0x1000, 0x1000 };

    Off &= ~3u;
    if (Block < 0 || Block >= VM_BLOCKS || Off >= size[Block])
        return;
    if (Block == VM_VOP) {
        VmWrVop(M, Off, Val);
    } else if (Block == VM_CRU) {
        VmWrCru(M, Off, Val);
    } else {
        uint32_t *r = Block == VM_VOP_GRF ? &M->VopGrf[Off / 4] : &M->Vo1Grf[Off / 4], mask = Val >> 16;
        uint32_t now = (*r & ~mask) | (Val & mask), d = now ^ *r;
        if (mask == 0 && Val != 0)
            VmFail(M, VM_E_NO_MASK, -1, "GRF 0x%03x = 0x%08x changes nothing: no mask", Off, Val);
        for (int port = 0; port < 2; port++) {
            uint32_t bits = Block == VM_VOP_GRF ? (Off == 0x08 ? (port ? 1u << 4 : 1u << 1) : 0)
                                                : (Off == 0x00 ? 3u << (port ? 7 : 5) : 0);
            int v = VmOutPort(VMA(M, VM_IF_EN), port);
            if ((d & bits) && v >= 0 && VmOther(M, v))
                VmFail(M, VM_E_SHARED, v, "GRF 0x%03x changes %s of running VP%d", Off, VmOutName[port], v);
        }
        *r = now;
    }
}

static inline uint32_t VmRd(const VM *M, int Block, uint32_t Off)
{
    static const uint32_t size[VM_BLOCKS] = { 0x8000, 0x1000, 0x1000, 0x1000 };

    Off &= ~3u;
    if (Block < 0 || Block >= VM_BLOCKS || Off >= size[Block])
        return 0;
    if (Block == VM_VOP) {
        if (Off == VM_CFG_DONE)
            return 0x8000u | M->Pend;
        return VMA(M, Off);
    }
    return Block == VM_CRU ? M->Cru[Off / 4] : Block == VM_VOP_GRF ? M->VopGrf[Off / 4] : M->Vo1Grf[Off / 4];
}

static inline int VmPa(uint64_t Pa, int *Block, uint32_t *Off)
{
    static const struct { uint32_t Base, Size; } b[VM_BLOCKS] = {
        { 0xFDD90000u, 0x8000 }, { 0xFD7C0000u, 0x1000 }, { 0xFD5A4000u, 0x1000 }, { 0xFD5A8000u, 0x1000 },
    };
    for (int i = 0; i < VM_BLOCKS; i++)
        if (Pa >= b[i].Base && Pa < (uint64_t)b[i].Base + b[i].Size) {
            *Block = i;
            *Off = (uint32_t)(Pa - b[i].Base);
            return 1;
        }
    return 0;
}

static inline int VmWrPa(VM *M, uint64_t Pa, uint32_t Val)
{
    int b;
    uint32_t o;
    if (!VmPa(Pa, &b, &o))
        return 0;
    VmWr(M, b, o, Val);
    return 1;
}

static inline int VmRdPa(const VM *M, uint64_t Pa, uint32_t *Val)
{
    int b;
    uint32_t o;
    if (!VmPa(Pa, &b, &o))
        return 0;
    *Val = VmRd(M, b, o);
    return 1;
}

/* ---- is the state right ---- */

static inline void VmCheckWin(VM *M, int Vp, int Win, const VM_PICTURE *P)
{
    uint32_t b = VM_WIN(Win), ps = VMA(M, VM_PORT_SEL), ls = VMA(M, VM_LAYER_SEL), act, dsp, st, pitch, c1;
    unsigned first = 0, last = 0, at = 0;
    int has = VmLayers(ps, Vp, &first, &last), in = 0, n = Win - 4;

    for (unsigned l = 0; l < 8; l++)
        if (((ls >> (4 * l)) & 7) == VmLayerId[Win]) {
            at++;
            in += has && l >= first && l <= last;
        }
    if (at > 1)
        VmFail(M, VM_E_WIN_TWICE, Vp, "%s is on %u layers", VmWinName[Win], at);
    if (!in)
        VmFail(M, VM_E_LAYER, Vp, "%s is VP%d's in PORT_SEL but on none of its layers", VmWinName[Win], Vp);
    if (n < 0)
        return;                                 /* a Cluster: AFBC, only its layer is checked */
    if (VMA(M, VM_PD_CTRL) & (1u << 7))
        VmFail(M, VM_E_POWER, Vp, "%s on, Esmart power domain off", VmWinName[Win]);
    act = VMA(M, b + 0x20);
    dsp = VMA(M, b + 0x24);
    st = VMA(M, b + 0x28);
    pitch = (VMA(M, b + 0x1C) & 0xFFFF) * 4;
    if ((dsp & 0xFFFF) + 1 + (st & 0xFFFF) > P->HDisplay || (dsp >> 16) + 1 + (st >> 16) > P->VDisplay)
        VmFail(M, VM_E_WINDOW, Vp, "%s ends outside VP%d's picture", VmWinName[Win], Vp);
    if ((act & 0xFFFF) + 1 > 4096 || pitch < ((act & 0xFFFF) + 1) * 4)
        VmFail(M, VM_E_WINDOW, Vp, "%s reads %u pixels from a pitch of %u", VmWinName[Win], (act & 0xFFFF) + 1, pitch);
    if (((act ^ dsp) & 0xFFFF) != 0 ? !(VMA(M, b + 0x30) & 3) : (VMA(M, b + 0x30) & 3) != 0)
        VmFail(M, VM_E_WINDOW, Vp, "%s: horizontal scaler does not fit its sizes", VmWinName[Win]);
    if (((act ^ dsp) >> 16) != 0 ? !(VMA(M, b + 0x30) & 0x30) : (VMA(M, b + 0x30) & 0x30) != 0)
        VmFail(M, VM_E_WINDOW, Vp, "%s: vertical scaler does not fit its sizes", VmWinName[Win]);
    c1 = VMA(M, b + 0x04);
    if (((VMA(M, b + 0x08) >> 1) & 1) != VmAxi[n].Bus || ((c1 >> 4) & 0x1F) != VmAxi[n].Y || ((c1 >> 12) & 0x1F) != VmAxi[n].Uv)
        VmFail(M, VM_E_AXI, Vp, "%s: AXI bus or read ids are not its own", VmWinName[Win]);
}

static inline unsigned VmCheck(VM *M)
{
    uint32_t en = VMA(M, VM_IF_EN), ctl = VMA(M, VM_IF_CTRL);
    uint64_t sum = 0;
    unsigned before = M->Issues;

    for (int o = 0; o < VM_OUTS; o++) {
        int v = VmOutPort(en, o);
        if (v == -2 || (v == 3 && o != VM_MIPI0 && o != VM_MIPI1))
            VmFail(M, VM_E_BAD_MUX, v, "%s cannot be on the port its mux names", VmOutName[o]);
    }
    if (M->OvlDirty)
        VmFail(M, VM_E_PENDING, -1, "the overlay was written but is not in use");
    for (int v = 0; v < 4; v++) {
        VM_PICTURE p;
        uint32_t b = VM_VP(v), dclk, clk, out, hs, vs, pre;
        unsigned pll;
        int outs = 0, phy;

        if (!VmShows(M, v, &p)) {
            if (VMS(M, b) != 0 && !(VMS(M, b) & VM_STANDBY) && VMS(M, b + 0x48) != 0)
                VmFail(M, VM_E_PENDING, v, "VP%d switched on without config done", v);
            continue;
        }
        if (memcmp(&VMA(M, b), &VMS(M, b), 0x100) != 0)
            VmFail(M, VM_E_PENDING, v, "VP%d: registers written but not in use", v);
        for (int o = 0; o < VM_OUTS; o++)
            outs += VmOutPort(en, o) == v;
        if (outs == 0)
            VmFail(M, VM_E_NO_OUTPUT, v, "VP%d runs with no output", v);
        if (outs > 1)
            VmFail(M, VM_E_TWO_OUTPUTS, v, "VP%d drives %d outputs", v, outs);

        dclk = VmDclk(M, v, &phy, &pll);
        if (dclk == 0)
            VmFail(M, VM_E_NO_CLOCK, v, "VP%d runs without DCLK", v);
        if ((p.Out == VM_HDMI0 || p.Out == VM_HDMI1) ? phy != p.Out - VM_HDMI0 : phy >= 0)
            VmFail(M, VM_E_WRONG_PHY, v, "%s on VP%d: DCLK from PHY %d", p.Out < 0 ? "nothing" : VmOutName[p.Out], v, phy);
        if (p.HDisplay > VmPort[v].W || p.VDisplay > VmPort[v].H || dclk > VmPort[v].Khz || p.PixelKhz > VmPort[v].Khz)
            VmFail(M, VM_E_LIMIT, v, "VP%d: %ux%u at %u kHz", v, p.HDisplay, p.VDisplay, p.PixelKhz);
        sum += p.PixelKhz;

        hs = VMA(M, b + 0x48) & 0xFFFF;
        vs = VMA(M, b + 0x50) & 0xFFFF;
        if (hs == 0 || vs == 0 || p.HDisplay == 0 || p.VDisplay == 0 || p.HDisplay > 0x7FFF || p.VDisplay > 0x7FFF ||
            (VMA(M, b + 0x4C) >> 16) < hs || (VMA(M, b + 0x54) >> 16) < vs || (VMA(M, b + 0x4C) & 0xFFFF) > p.HTotal ||
            (VMA(M, b + 0x54) & 0xFFFF) > p.VTotal)
            VmFail(M, VM_E_TIMING, v, "VP%d: %ux%u in %ux%u", v, p.HDisplay, p.VDisplay, p.HTotal, p.VTotal);

        clk = VMA(M, b + 0x0C);
        out = VMA(M, b) & 0xF;
        if (p.Out == VM_HDMI0 || p.Out == VM_HDMI1) {
            unsigned s = p.Out == VM_HDMI1 ? 20 : 16;
            if ((clk & 3) != 2 || ((ctl >> s) & 7) != 6)
                VmFail(M, VM_E_DIV, v, "%s on VP%d: CLK_CTRL %u, IF_CTRL %u", VmOutName[p.Out], v, clk & 15, (ctl >> s) & 7);
            if (!(M->VopGrf[2] & (p.Out == VM_HDMI1 ? 1u << 4 : 1u << 1)))
                VmFail(M, VM_E_GRF, v, "%s not enabled in VOP_GRF_CON2", VmOutName[p.Out]);
        } else if (p.Out >= VM_DP0 && p.Out <= VM_MIPI1 && (clk & 3) != ((clk >> 2) & 3)) {
            VmFail(M, VM_E_DIV, v, "%s on VP%d: core and out dividers differ", VmOutName[p.Out], v);
        }
        if (v == 3 && out == 0xF)
            VmFail(M, VM_E_DEPTH, v, "VP3 has no 10 bit output (OUT_MODE AAAA)");
        pre = (VmPort[v].BgDly + (p.HDisplay >> 1) - 1) << 16;
        if ((VMA(M, VM_BG_MIX(v)) >> 24) != VmPort[v].BgDly || (VMA(M, b + 0x30) & 0xFFFF0000u) != pre)
            VmFail(M, VM_E_BG_DLY, v, "VP%d: BG_MIX 0x%08x PRE_SCAN 0x%08x", v, VMA(M, VM_BG_MIX(v)), VMA(M, b + 0x30));

        for (int w = 0; w < 8; w++) {
            if (VmWinPort(VMA(M, VM_PORT_SEL), w) != v)
                continue;
            if ((VmWinOn(M->Ac, w) || VmWinOn(M->Sh, w)) && memcmp(&VMA(M, VM_WIN(w)), &VMS(M, VM_WIN(w)), 0x200) != 0)
                VmFail(M, VM_E_PENDING, v, "%s: registers written but not in use", VmWinName[w]);
            if (VmWinOn(M->Ac, w))
                VmCheckWin(M, v, w, &p);
        }
    }
    if (M->BudgetKhz != 0 && sum > M->BudgetKhz)
        VmFail(M, VM_E_BUDGET, -1, "all ports together %u kHz, allowed %u", (unsigned)sum, M->BudgetKhz);
    return M->Issues - before;
}

static inline void VmDump(const VM *M, FILE *F)
{
    for (int v = 0; v < 4; v++) {
        VM_PICTURE p;
        if (!VmShows(M, v, &p)) {
            fprintf(F, "VP%d off\n", v);
            continue;
        }
        fprintf(F, "VP%d %s %ux%u %u.%03u Hz %u kHz", v, p.Out < 0 ? "nothing" : VmOutName[p.Out], p.HDisplay, p.VDisplay,
                p.RefreshMilliHz / 1000, p.RefreshMilliHz % 1000, p.PixelKhz);
        if (p.Win < 0)
            fprintf(F, ", black\n");
        else
            fprintf(F, ", %s 0x%08x pitch %u %ux%u+%u+%u\n", VmWinName[p.Win], p.Addr, p.Pitch, p.W, p.H, p.X, p.Y);
    }
    for (unsigned i = 0; i < M->Issues && i < VM_MAX_ISSUES; i++)
        fprintf(F, "  issue %d: %s\n", (int)M->Issue[i].Err, M->Issue[i].Text);
}

/* ---- what the firmware leaves ---- */

#define VM_FW_ADDR 0xEB000000u

/* The TaishanPi 4M's 800x1280 panel on DSI1, 71 MHz from V0PLL. On VP2 with
 * the overlay edk2-rk3588 writes today; on VP3 as DESIGN.md asks the
 * firmware to leave it. The window is Esmart2 in both. */
static inline void VmInit(VM *M, int Fw)
{
    int vp = Fw == VM_FW_PANEL_VP3 ? 3 : 2;
    uint32_t b = VM_VP(vp), w = VM_WIN(6);

    memset(M, 0, sizeof(*M));
    M->BudgetKhz = 1260000;
    M->Cru[112] = 198; M->Cru[113] = 2 | 1 << 6;                        /* GPLL 1188 MHz */
    M->Cru[104] = 250; M->Cru[105] = 2 | 1 << 6;                        /* CPLL 1500 MHz */
    M->Cru[88] = 213; M->Cru[89] = 2 | 2 << 6;                          /* V0PLL 639 MHz */
    M->Cru[96] = 262; M->Cru[97] = 2 | 2 << 6; M->Cru[98] = 9437;       /* AUPLL 786.432 MHz */
    VMS(M, VM_IF_POL) = 1u << 28;
    VMS(M, VM_OVL_CTRL) = 1u << 28;
    VMS(M, VM_LAYER_SEL) = Fw == VM_FW_PANEL_VP3 ? 0x46571302u : 0x76543210u;
    VMS(M, VM_PORT_SEL) = Fw == VM_FW_PANEL_VP3 ? 0xB4B47531u : 0xA5A47738u;
    for (int v = 0; v < 4; v++)
        VMS(M, VM_VP(v)) = VM_STANDBY;
    for (int n = 0; n < 4; n++) {
        VMS(M, VM_WIN(4 + n) + 0x04) = (uint32_t)VmAxi[n].Y << 4 | (uint32_t)VmAxi[n].Uv << 12;
        VMS(M, VM_WIN(4 + n) + 0x08) = (uint32_t)VmAxi[n].Bus << 1;
    }
    if (Fw != VM_FW_NONE) {
        if (vp == 3)
            M->Cru[VM_SEL(113) / 4] = 2u << 7 | 8;
        else
            M->Cru[VM_SEL(112) / 4] = 2u << 5 | 8;
        VMS(M, VM_IF_EN) = 1u << 7 | (vp == 3 ? 1u << 21 : 0);
        VMS(M, b + 0x00) = 0;                                           /* P888, running */
        VMS(M, b + 0x0C) = 2 | 2 << 2;
        VMS(M, b + 0x30) = (52u + 400 - 1) << 16 | 8;
        VMS(M, b + 0x34) = VMS(M, b + 0x4C) = 56u << 16 | 856;          /* HBP 48 + HSYNC 8 */
        VMS(M, b + 0x38) = VMS(M, b + 0x54) = 22u << 16 | 1302;         /* VBP 16 + VSYNC 6 */
        VMS(M, b + 0x3C) = 0x10001000;
        VMS(M, b + 0x48) = 908u << 16 | 8;
        VMS(M, b + 0x50) = 1317u << 16 | 6;
        VMS(M, VM_BG_MIX(vp)) = 52u << 24;
        VMS(M, w + 0x10) = 1;
        VMS(M, w + 0x14) = VM_FW_ADDR;
        VMS(M, w + 0x1C) = 800;
        VMS(M, w + 0x20) = VMS(M, w + 0x24) = 1279u << 16 | 799;
        VMS(M, w + 0x34) = 0x10001000;
    }
    memcpy(M->Ac, M->Sh, sizeof(M->Ac));
}
