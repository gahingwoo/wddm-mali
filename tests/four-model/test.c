// SPDX-License-Identifier: GPL-2.0
/*
 * vop2_model.h against the driver's own register values. First the
 * arrangements the TaishanPi 4M has shown on a board (the panel on VP2,
 * HDMI on VP0, DP on VP1): the model must find nothing wrong with them, or
 * the model is wrong. Then four displays, then one mistake at a time, each
 * of which it has to name.
 *
 * The sequences are copies, in order, of what hdmi.c (R88Vp0Program,
 * R88DclkToPhy, R88Vp0Park, R88Overlay) and dp.c (R88DpModeSet) write; the
 * values come from the headers those files use.
 */
#include <stdio.h>
#include "../../drivers/maliwddm/rk3588_dp_calc.h"
#include "vop2_model.h"

static int fails, checks;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        checks++;                                                              \
        if (!(cond)) {                                                         \
            fails++;                                                           \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
        }                                                                      \
    } while (0)

#define CLEAN(m) do { unsigned n_ = VmCheck(m); CHECK(n_ == 0 && (m)->Issues == 0, "issues"); if ((m)->Issues) VmDump(m, stdout); } while (0)

static const MW_TIMING m1080 = { 148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 1, 1, 16, 0 };
static const MW_TIMING m1440 = { 241500, 2560, 2608, 2640, 2720, 1440, 1443, 1448, 1481, 1, 0, 0, 0 };
static const MW_TIMING m2160 = { 594000, 3840, 4016, 4104, 4400, 2160, 2168, 2178, 2250, 1, 1, 97, 0 };
static const MW_TIMING m2160p30 = { 297000, 3840, 4016, 4104, 4400, 2160, 2168, 2178, 2250, 1, 1, 95, 0 };

#define FB_HDMI0 0xD0000000u
#define FB_HDMI1 0xD4000000u
#define FB_DP    0xD8000000u
#define LS4      0x46571302u
#define PS4      0xB4B47531u

static void Vop(VM *M, uint32_t Off, uint32_t Val) { VmWr(M, VM_VOP, Off, Val); }

static void Standby(VM *M, unsigned Vp)
{
    Vop(M, R88H_VP_INT_CLR(Vp), 1u << 22 | 1u << 6);
    Vop(M, R88H_VP(Vp) + R88H_VP_DSP_CTRL, R88H_DSP_STANDBY);
    Vop(M, 0, MwCfgDone(Vp));
    CHECK(VmRd(M, VM_VOP, R88H_VP_INT_RAW(Vp)) & (1u << 6), "VP%u: no DSP_HOLD_VALID", Vp);
}

static void Overlay(VM *M, uint32_t PortSel, uint32_t LayerSel, unsigned Vp)
{
    Vop(M, R88H_OVL_CTRL, VmRd(M, VM_VOP, R88H_OVL_CTRL) | R88H_OVL_REGDONE_IMD);
    Vop(M, R88H_OVL_PORT_SEL, PortSel);
    Vop(M, R88H_OVL_LAYER_SEL, LayerSel);
    Vop(M, 0, MwCfgDone(Vp));
}

static void Dclk(VM *M, unsigned Vp, unsigned Sel)
{
    unsigned sh = R88H_DCLK_VOP_SHIFT(Vp), g = R88H_CRU_GATE(R88H_DCLK_VOP_GATE(Vp)), bit = R88H_DCLK_VOP_GATE_BIT(Vp);
    VmWr(M, VM_CRU, g, bit << 16 | bit);
    VmWr(M, VM_CRU, R88H_CRU_CLKSEL(112), 3u << (sh + 16) | Sel << sh);
    VmWr(M, VM_CRU, g, bit << 16);
}

static void PortRegs(VM *M, unsigned Vp, const MW_VP_REGS *R)
{
    uint32_t b = R88H_VP(Vp);
    Vop(M, b + R88H_VP_MIPI_CTRL, 0);
    Vop(M, b + R88H_VP_CLK_CTRL, R->ClkCtrl);
    Vop(M, b + R88H_VP_DSP_CTRL, R->DspCtrl | R88H_DSP_STANDBY);
    Vop(M, b + R88H_VP_HTOTAL_HS_END, R->HTotalHsEnd);
    Vop(M, b + R88H_VP_HACT_ST_END, R->HActStEnd);
    Vop(M, b + R88H_VP_VACT_ST_END, R->VActStEnd);
    Vop(M, b + R88H_VP_VTOTAL_VS_END, R->VTotalVsEnd);
    Vop(M, b + R88H_VP_POST_HACT, R->PostHAct);
    Vop(M, b + R88H_VP_POST_VACT, R->PostVAct);
    Vop(M, b + R88H_VP_POST_SCL, R->PostSclFactor);
    Vop(M, b + R88H_VP_POST_SCL_CTRL, R->PostSclCtrl);
    Vop(M, R88H_BG_MIX_CTRL(Vp), R88H_BG_DLY_VP(Vp) << 24);
    Vop(M, b + R88H_VP_PRE_SCAN, R->PreScan);
    Vop(M, b + R88H_VP_DSP_BG, 0);
    Vop(M, R88H_LINE_FLAG(Vp), R->LineFlag);
}

static void Window(VM *M, unsigned Esmart, const MW_TIMING *T, uint32_t Fb)
{
    uint32_t w = R88H_ESMART(Esmart);
    MW_REGW l[MW_R88_WIN_WRITES];
    unsigned n = MwR88EsmartWrites(Esmart, T->HDisplay, T->VDisplay, T->HDisplay * 4u, Fb,
                                   VmRd(M, VM_VOP, w + R88H_WIN_CTRL1), VmRd(M, VM_VOP, w + R88H_WIN_AXI_CTRL), l);
    for (unsigned i = 0; i < n; i++)
        Vop(M, l[i].Off, l[i].Val);
    Vop(M, w + R88H_WIN_REGION0_CTRL, 1);
}

/* HDMI Port on Vp through Esmart. Ps 0: the overlay is left alone. */
static void Hdmi(VM *M, unsigned Port, unsigned Vp, unsigned Esmart, const MW_TIMING *T, uint32_t Fb, uint32_t Ps, uint32_t Ls)
{
    MW_VP_REGS r;

    VmBegin(M, 1u << Vp);
    MwR88VpRegsOn(T, 0, Vp, &r);
    Standby(M, Vp);
    Dclk(M, Vp, R88H_DCLK_VOP2_SRC);
    Vop(M, R88H_DSP_IF_CTRL, MwR88IfCtrlHdmi(VmRd(M, VM_VOP, R88H_DSP_IF_CTRL), Port));
    Vop(M, R88H_DSP_IF_EN, MwR88IfEnHdmiOn(VmRd(M, VM_VOP, R88H_DSP_IF_EN), Port, Vp));
    VmWr(M, VM_VOP_GRF, R88H_GRF_VOP_CON2, R88H_VOP_GRF_HDMITX_EN(Port) << 16 | R88H_VOP_GRF_HDMITX_EN(Port));
    VmWr(M, VM_VO1_GRF, R88H_GRF_VO1_CON0, MwR88SyncPol(T, Port));
    PortRegs(M, Vp, &r);
    Vop(M, R88H_OVL_CTRL, VmRd(M, VM_VOP, R88H_OVL_CTRL) & ~R88H_OVL_YUV_MODE(Vp));
    Window(M, Esmart, T, Fb);
    if (Ps != 0)
        Overlay(M, Ps, Ls, Vp);
    Vop(M, 0, MwCfgDone(Vp));
    M->PhyKhz[Port] = T->Clock;
    Dclk(M, Vp, R88H_DCLK_VOP2_PIXEL(Port));
    Vop(M, R88H_VP(Vp) + R88H_VP_DSP_CTRL, r.DspCtrl);
    Vop(M, 0, MwCfgDone(Vp));
    VmEnd(M);
}

static void HdmiPark(VM *M, unsigned Port, unsigned Vp, unsigned Esmart)
{
    VmBegin(M, 1u << Vp);
    Standby(M, Vp);
    Vop(M, R88H_ESMART(Esmart) + R88H_WIN_REGION0_CTRL, 0);
    Vop(M, R88H_DSP_IF_EN, MwR88IfEnHdmiOff(VmRd(M, VM_VOP, R88H_DSP_IF_EN), Vp));
    Vop(M, 0, MwCfgDone(Vp));
    M->PhyKhz[Port] = 0;
    VmEnd(M);
}

/* DP on VP1 through Esmart1 (dp.c). Returns the clock it gets. */
static uint32_t Dp(VM *M, const MW_TIMING *T, uint32_t Fb, uint32_t Ps, uint32_t Ls)
{
    MW_R88DP_DCLK dc;
    MW_TIMING t = *T;
    MW_VP_REGS r;
    MW_REGW l[MW_R88DP_DCLK_WRITES];
    unsigned n;

    VmBegin(M, 1u << R88D_VP);
    CHECK(MwR88DpDclk(T->Clock, 1188000, 1500000, &dc) <= MW_R88DP_CLK_TOL_PPM, "DP clock");
    t.Clock = dc.Khz;
    MwR88DpVpRegs(&t, 0, &r);
    Standby(M, R88D_VP);
    n = MwR88DpDclkWrites(&dc, l);
    for (unsigned i = 0; i < n; i++)
        VmWr(M, VM_CRU, l[i].Off, l[i].Val);
    if (Ps != 0)
        Overlay(M, Ps, Ls, R88D_VP);
    Window(M, R88D_ESMART, &t, Fb);
    PortRegs(M, R88D_VP, &r);
    Vop(M, R88D_DSP_IF_POL, MwR88DpPol(VmRd(M, VM_VOP, R88D_DSP_IF_POL), &t));
    Vop(M, R88H_VP(R88D_VP) + R88H_VP_DSP_CTRL, r.DspCtrl);
    Vop(M, R88H_DSP_IF_EN, MwR88IfEnDpOn(VmRd(M, VM_VOP, R88H_DSP_IF_EN), R88D_VP));
    Vop(M, 0, MwCfgDone(R88D_VP));
    VmEnd(M);
    return dc.Khz;
}

static void Expect(const VM *M, int Vp, int Out, int Win, uint32_t Addr, const MW_TIMING *T, uint32_t Khz)
{
    VM_PICTURE p;
    CHECK(VmShows(M, Vp, &p), "VP%d does not run", Vp);
    CHECK(p.Out == Out && p.Win == Win && p.Addr == Addr, "VP%d: out %d win %d addr %08x", Vp, p.Out, p.Win, p.Addr);
    CHECK(p.HDisplay == T->HDisplay && p.VDisplay == T->VDisplay && p.HTotal == T->HTotal && p.VTotal == T->VTotal &&
          p.PixelKhz == Khz, "VP%d: %ux%u of %ux%u at %u", Vp, p.HDisplay, p.VDisplay, p.HTotal, p.VTotal, p.PixelKhz);
    CHECK(p.W == T->HDisplay && p.H == T->VDisplay && p.Pitch == T->HDisplay * 4u, "VP%d: window", Vp);
}

static const MW_TIMING panel = { 71000, 800, 852, 860, 908, 1280, 1295, 1301, 1317, 1, 1, 0, 1 };

/* What the 4M has shown: panel VP2, HDMI VP0, DP VP1. */
static void Today(void)
{
    static VM m;
    unsigned win = 9;
    mwh_u32 ps, ls, dps, dls;

    VmInit(&m, VM_FW_PANEL_VP2);
    CLEAN(&m);
    Expect(&m, 2, VM_MIPI1, 6, VM_FW_ADDR, &panel, 71000);
    /* R88DpStart puts DP's overlay on top of HDMI's: both write the same. */
    CHECK(MwR88DualMix(0xA5A47738u, 0x76543210u, 2, &win, &ps, &ls) == MW_R88_DUAL_OK && win == 0, "mix");
    CHECK(MwR88DpMix(ps, ls, R88D_ESMART, &dps, &dls) == MW_R88DP_MIX_OK, "DP mix");
    Hdmi(&m, 1, 0, win, &m1080, FB_HDMI1, dps, dls);
    CLEAN(&m);
    Dp(&m, &m1440, FB_DP, dps, dls);
    CLEAN(&m);
    Expect(&m, 0, VM_HDMI1, 4, FB_HDMI1, &m1080, 148500);
    Expect(&m, 1, VM_DP0, 5, FB_DP, &m1440, 237600);
    Expect(&m, 2, VM_MIPI1, 6, VM_FW_ADDR, &panel, 71000);
    HdmiPark(&m, 1, 0, win);
    CLEAN(&m);
    Hdmi(&m, 0, 0, win, &m2160, FB_HDMI0, dps, dls);
    Dp(&m, &m2160, FB_DP, dps, dls);
    CLEAN(&m);                  /* two 4K60 and the panel: offered today, 1259 MHz */
}

static void Four(VM *M, const MW_TIMING *A, const MW_TIMING *B, const MW_TIMING *C)
{
    VmInit(M, VM_FW_PANEL_VP3);
    Hdmi(M, 0, 0, 0, A, FB_HDMI0, 0, 0);
    Hdmi(M, 1, 2, 3, B, FB_HDMI1, 0, 0);
    Dp(M, C, FB_DP, 0, 0);
}

static void FourSets(void)
{
    static VM m;

    VmInit(&m, VM_FW_PANEL_VP3);
    CLEAN(&m);
    Four(&m, &m2160, &m1440, &m1440);
    CLEAN(&m);
    Expect(&m, 0, VM_HDMI0, 4, FB_HDMI0, &m2160, 594000);
    Expect(&m, 1, VM_DP0, 5, FB_DP, &m1440, 237600);
    Expect(&m, 2, VM_HDMI1, 7, FB_HDMI1, &m1440, 241500);
    Expect(&m, 3, VM_MIPI1, 6, VM_FW_ADDR, &panel, 71000);
    CHECK(VmRd(&m, VM_VOP, R88H_DSP_IF_EN) == 0x002810A9u, "IF_EN %08x", VmRd(&m, VM_VOP, R88H_DSP_IF_EN));

    /* One output goes and comes back, another changes its mode. */
    HdmiPark(&m, 0, 0, 0);
    CLEAN(&m);
    Hdmi(&m, 0, 0, 0, &m1080, FB_HDMI0, 0, 0);
    Dp(&m, &m2160p30, FB_DP, 0, 0);
    Hdmi(&m, 1, 2, 3, &m2160, FB_HDMI1, 0, 0);
    CLEAN(&m);

    /* A flip of each port. */
    for (unsigned v = 0; v < 4; v++) {
        static const uint8_t win[4] = { 0, 1, 3, 2 };
        VM_PICTURE p;
        VmBegin(&m, 1u << v);
        Vop(&m, R88H_ESMART(win[v]) + R88H_WIN_YRGB_MST, 0xE0000000u + v * 0x100000u);
        Vop(&m, 0, MwCfgDone(v));
        VmEnd(&m);
        CHECK(VmShows(&m, (int)v, &p) && p.Addr == 0xE0000000u + v * 0x100000u, "flip on VP%u", v);
    }
    CLEAN(&m);

    /* The driver writes the overlay itself, before any external output. */
    VmInit(&m, VM_FW_NONE);
    Overlay(&m, PS4, LS4, 0);
    Hdmi(&m, 0, 0, 0, &m1440, FB_HDMI0, 0, 0);
    Hdmi(&m, 1, 2, 3, &m1440, FB_HDMI1, 0, 0);
    Dp(&m, &m1080, FB_DP, 0, 0);
    CLEAN(&m);

    /* PLAN.md's split is as good for the hardware: HDMI1 on VP1. */
    VmInit(&m, VM_FW_NONE);
    Overlay(&m, PS4, LS4, 0);
    Hdmi(&m, 0, 0, 0, &m1440, FB_HDMI0, 0, 0);
    Hdmi(&m, 1, 1, 1, &m1440, FB_HDMI1, 0, 0);
    CLEAN(&m);
}

/* A mistake, and the one kind of issue it must raise. */
#define BAD(err, ...)                                                          \
    do {                                                                       \
        Four(&m, &m1440, &m1440, &m1080);                                      \
        CHECK(m.Issues == 0, "%s: the set before is not clean", #err);         \
        __VA_ARGS__;                                                           \
        VmCheck(&m);                                                           \
        CHECK(VmHas(&m, err), "%s not found", #err);                           \
        seen |= 1u << (err);                                                   \
    } while (0)

static void Mistakes(void)
{
    static VM m;
    const uint32_t done3 = MwCfgDone(3), done0 = MwCfgDone(0), done2 = MwCfgDone(2), done1 = MwCfgDone(1);
    unsigned seen = 0;

    BAD(VM_E_CFG_DONE, Vop(&m, 0, 0x80000001u));
    BAD(VM_E_CFG_DONE, Vop(&m, 0, 0x800F800Fu));
    BAD(VM_E_CFG_DONE, Vop(&m, 0, 0x00010001u));
    BAD(VM_E_PENDING, Vop(&m, R88H_ESMART(0) + R88H_WIN_YRGB_MST, 0x1000));
    BAD(VM_E_PENDING, Vop(&m, R88H_ESMART(3) + R88H_WIN_YRGB_MST, 0x1000); Vop(&m, 0, done1));   /* the wrong port's */
    BAD(VM_E_FOREIGN, VmBegin(&m, 1); Vop(&m, R88H_ESMART(3) + R88H_WIN_YRGB_MST, 0x1000));
    BAD(VM_E_FOREIGN, VmBegin(&m, 1); Vop(&m, R88H_VP(2) + R88H_VP_DSP_CTRL, R88H_DSP_STANDBY));
    /* IF_EN written whole from a value taken before HDMI1 came. */
    BAD(VM_E_SHARED, VmBegin(&m, 1); Vop(&m, R88H_DSP_IF_EN, 0x00200088u));
    BAD(VM_E_SHARED, VmBegin(&m, 1); Vop(&m, R88H_DSP_IF_CTRL, 6u << 16));
    BAD(VM_E_SHARED, VmBegin(&m, 1); Vop(&m, R88H_OVL_PORT_SEL, 0xA5A47738u));
    BAD(VM_E_SHARED, VmBegin(&m, 1); VmWr(&m, VM_VOP_GRF, 8, 0xFFFF0002u));
    BAD(VM_E_CLOCK_SHARED, VmBegin(&m, 1); VmWr(&m, VM_CRU, R88H_CRU_CLKSEL(112), 0xFFFF0080u));
    BAD(VM_E_CLOCK_SHARED, VmWr(&m, VM_CRU, 0x160, 0x03FF00FAu));                                /* V0PLL */
    BAD(VM_E_CLOCK_SHARED, VmWr(&m, VM_CRU, 0x1C0, 0x03FF00FAu));                                /* GPLL, DP's */
    BAD(VM_E_NO_MASK, VmWr(&m, VM_CRU, R88H_CRU_CLKSEL(112), 0x80u));
    BAD(VM_E_OVL_RACE, Vop(&m, R88H_OVL_CTRL, 0); Vop(&m, R88H_OVL_LAYER_SEL, 0x46571320u); Vop(&m, R88H_OVL_CTRL, 1u << 30));
    BAD(VM_E_NO_OUTPUT, Vop(&m, R88H_DSP_IF_EN, 0x002810A1u));
    BAD(VM_E_TWO_OUTPUTS, Vop(&m, R88H_DSP_IF_EN, 0x002010A9u));                                 /* HDMI1 on VP0 too */
    BAD(VM_E_BAD_MUX, Vop(&m, R88H_DSP_IF_EN, 0x002830A9u));                                     /* DP on VP3 */
    BAD(VM_E_BAD_MUX, Vop(&m, R88H_DSP_IF_EN, 0x004810A9u));                                     /* DSI1 mux 2 */
    BAD(VM_E_NO_CLOCK, VmWr(&m, VM_CRU, R88H_CRU_GATE(53), 0x00040004u));
    BAD(VM_E_NO_CLOCK, m.PhyKhz[1] = 0);
    BAD(VM_E_WRONG_PHY, VmWr(&m, VM_CRU, R88H_CRU_CLKSEL(112), 0x18000800u));                    /* VP2 on PHY0 */
    BAD(VM_E_LIMIT, m.PhyKhz[0] = 640000);
    BAD(VM_E_LIMIT, VmWr(&m, VM_CRU, R88H_CRU_CLKSEL(113), 0x007F0001u));                        /* VP3 at 319 MHz */
    BAD(VM_E_LIMIT, Vop(&m, R88H_VP(3) + R88H_VP_HACT_ST_END, 56u << 16 | 2616); Vop(&m, 0, done3));
    BAD(VM_E_BUDGET, m.PhyKhz[0] = m.PhyKhz[1] = 594000);
    BAD(VM_E_TIMING, Vop(&m, R88H_VP(0) + R88H_VP_HTOTAL_HS_END, 1000u << 16 | 32); Vop(&m, 0, done0));
    BAD(VM_E_DIV, Vop(&m, R88H_VP(2) + R88H_VP_CLK_CTRL, 0); Vop(&m, 0, done2));
    BAD(VM_E_DIV, Vop(&m, R88H_DSP_IF_CTRL, 6u << 16));
    BAD(VM_E_DEPTH, Vop(&m, R88H_VP(3), 0xF); Vop(&m, 0, done3));
    BAD(VM_E_BG_DLY, Vop(&m, R88H_BG_MIX_CTRL(2), 54u << 24));
    BAD(VM_E_LAYER, Vop(&m, R88H_OVL_LAYER_SEL, 0x76543210u));
    BAD(VM_E_WIN_TWICE, Vop(&m, R88H_OVL_LAYER_SEL, 0x46571322u));
    BAD(VM_E_WINDOW, Vop(&m, R88H_ESMART(0) + R88H_WIN_DSP_ST, 16); Vop(&m, 0, done0));
    BAD(VM_E_WINDOW, Vop(&m, R88H_ESMART(0) + R88H_WIN_VIR, 1920); Vop(&m, 0, done0));
    BAD(VM_E_WINDOW, Vop(&m, R88H_ESMART(0) + R88H_WIN_DSP_INFO, 719u << 16 | 1279); Vop(&m, 0, done0));
    BAD(VM_E_AXI, Vop(&m, R88H_ESMART(3) + R88H_WIN_AXI_CTRL, 0); Vop(&m, 0, done2));
    BAD(VM_E_POWER, Vop(&m, VM_PD_CTRL, 1u << 7));
    BAD(VM_E_GRF, VmWr(&m, VM_VOP_GRF, 8, 0x00100000u));
    for (int e = VM_E_NONE + 1; e < VM_E_COUNT; e++)
        CHECK((seen >> e) & 1, "no test raises error %d", e);
}

/* Two ports take the window of one: HDMI1 is given HDMI0's Esmart0. */
static void SharedWindow(void)
{
    static VM m;

    VmInit(&m, VM_FW_PANEL_VP3);
    Hdmi(&m, 0, 0, 0, &m1440, FB_HDMI0, 0, 0);
    Hdmi(&m, 1, 2, 0, &m1440, FB_HDMI1, 0, 0);
    VmCheck(&m);
    CHECK(VmHas(&m, VM_E_FOREIGN) && VmHas(&m, VM_E_PENDING), "a shared window is not found");
}

/* Writes act at the frame when Defer is set, and by address. */
static void Latch(void)
{
    static VM m;
    VM_PICTURE p;
    uint32_t v;

    Four(&m, &m1080, &m1080, &m1080);
    m.Defer = 1;
    CHECK(VmWrPa(&m, 0xFDD91814u, 0x12345000u) && VmWrPa(&m, 0xFDD90000u, MwCfgDone(0)), "by address");
    CHECK(VmShows(&m, 0, &p) && p.Addr == FB_HDMI0, "used before the frame");
    CHECK(VmRdPa(&m, 0xFDD90000u, &v) && (v & 0xF) == 1, "CFG_DONE %08x", v);
    VmFrame(&m, 1);
    CHECK(VmShows(&m, 0, &p) && p.Addr == FB_HDMI0, "used at another port's frame");
    VmFrame(&m, 0);
    CHECK(VmShows(&m, 0, &p) && p.Addr == 0x12345000u, "not used at the frame");
    CHECK(VmRd(&m, VM_VOP, R88H_VP_INT_RAW(0)) & 1, "no frame start");
    CHECK(!VmWrPa(&m, 0xFDE80000u, 1), "the HDMI controller is not the model's");
    CLEAN(&m);
}

int main(int argc, char **argv)
{
    static VM m;

    (void)argv;
    Today();
    FourSets();
    Mistakes();
    SharedWindow();
    Latch();
    if (argc > 1) {
        Four(&m, &m2160, &m1440, &m1440);
        VmCheck(&m);
        VmDump(&m, stdout);
    }
    printf("four-model: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
