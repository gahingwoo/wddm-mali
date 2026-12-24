// SPDX-License-Identifier: GPL-2.0
/*
 * PowerResume (drivers/maliwddm/power.c, docs/dev/POWER.md): the adapter's
 * D3 and D0 as dxgkrnl calls them, on the pretend RK3588 and RK3576, in
 * every arrangement of the panel, HDMI and DisplayPort the host has.
 *
 *   - without the setting every register write is the old MwSetPowerState's
 *   - D3 and back with the power kept (a hibernation that was called off)
 *   - a hibernation: every register is the firmware's again, memory is kept
 *   - the firmware's framebuffer another size, or none
 *   - another monitor after it, and none
 *   - 50 hibernations: no memory left behind, the same picture each time
 *
 * "The same picture" is every register of the VOP2 except its interrupt
 * status, the IOMMU's directory and status with it.
 */
#include "host.h"
#include "edid.h"

static UCHAR e1080[256], e1440[256], eOther[256];
static const char *what = "";

#define VOPB (HwBoot == BOOT_R76_DSI ? 0x27D00000u : 0xFDD90000u)

typedef struct {
    const char *name;
    int boot, hdmi, dp, paths;
    const char *set[4];
    ULONG val[4];
} COMBO;

static const COMBO combos[] = {
    { "RK3588 panel", BOOT_DSI_VP2, 0, 0, 1 },
    { "RK3588 panel, HDMI", BOOT_DSI_VP2, 1, 0, 2 },
    { "RK3588 HDMI", BOOT_HDMI0, 1, 0, 1 },
    { "RK3588 panel, HDMI, DP", BOOT_DSI_VP2, 1, 1, 3, { "UsbcDp" }, { 1 } },
    { "RK3588 HDMI, DP", BOOT_HDMI0, 1, 1, 2, { "UsbcDp" }, { 1 } },
    { "RK3588 panel, HDMI, cursor and gamma", BOOT_DSI_VP2, 1, 0, 2, { "HwCursor", "VopGamma", "AfbcScanOut" }, { 1, 1, 1 } },
    { "RK3588 panel, HDMI, DisplayOffSignal", BOOT_DSI_VP2, 1, 0, 2, { "DisplayOffSignal" }, { 1 } },
    { "RK3576 panel", BOOT_R76_DSI, 0, 0, 1, { "HdmiHpd", "HdmiExtend" }, { 3, 1 } },
    { "RK3576 panel, HDMI", BOOT_R76_DSI, 1, 0, 2, { "HdmiHpd", "HdmiExtend" }, { 3, 1 } },
    { "RK3576 panel, HDMI, Duplicate", BOOT_R76_DSI, 1, 0, -2, { "HdmiHpd", "HdmiExtend", "HdmiDuplicate" }, { 3, 1, 1 } },
    { "RK3576 panel, HDMI, DP", BOOT_R76_DSI, 1, 1, 3, { "HdmiHpd", "HdmiExtend", "UsbcDp" }, { 3, 1, 1 } },
    { "RK3576 panel, HDMI, DisplayOffSignal", BOOT_R76_DSI, 1, 0, 2, { "HdmiHpd", "HdmiExtend", "DisplayOffSignal" }, { 3, 1, 1 } },
};
#define NCOMBO (sizeof(combos) / sizeof(combos[0]))

static const UCHAR *edid0 = e1440;

/* What the board's pins say, after HwReset or HwPowerCycle. */
static void pins(const COMBO *c)
{
    if (c->boot == BOOT_R76_DSI)
        HwPut(0x2604A440u, Bd.hpd[0] ? 1u << 3 | 1u << 6 : 0);
    else
        HwPut(0xFD58C384u, Bd.hpd[0] ? 0x1Fu << 16 : 0);
}

static TOPO topo(const COMBO *c)
{
    TOPO t = { 0 };
    int n = c->paths < 0 ? -c->paths : c->paths;

    t.n = n;
    for (int i = 0; i < n; i++) {
        t.p[i].src = c->paths < 0 ? 0 : (ULONG)i;
        t.p[i].tgt = (ULONG)i;
    }
    return t;
}

/* A pointer and a gamma ramp on source 0, where the arrangement has
 * HwCursor and VopGamma: what MwVxStop takes away at D3 and MwVxCommitted
 * brings back at D0. */
static unsigned extrasRegs;
static void extras(const COMBO *c);

static int begin(const COMBO *c, ULONG resume)
{
    TOPO t = topo(c);

    HwOnWrite = NULL; HwOnRead = NULL; HwOnDelay = NULL;
    HwNoPost = 0;
    ForgetKept();
    if (Ad) memset(Ad, 0, sizeof(*Ad)), free(Ad), Ad = NULL;
    memset(&Bd, 0, sizeof(Bd));
    ClearSettings();
    for (int i = 0; i < 4 && c->set[i]; i++)
        SetSetting(c->set[i], c->val[i]);
    if (resume)
        SetSetting("PowerResume", resume);
    HwReset(c->boot);
    Bd.hpd[0] = c->hdmi; Bd.edid[0] = edid0; Bd.edidBlocks[0] = 2;
    Bd.dp = c->dp; Bd.dpEdid = e1440;
    pins(c);
    HwLogReset();
    if (AdapterStart() != 1) { CHECK(0, "%s: start", c->name); return 0; }
    MwPowerSettings(Ad);                /* StartDevice's (adapter.c) */
    Pump(12);
    if (Set(&t) != 0) { CHECK(0, "%s: the arrangement", c->name); return 0; }
    Pump(4);
    RunVsync(40);
    extras(c);
    return 1;
}

static void children(BOOLEAN on)
{
    for (ULONG u = 0; u < Ad->Hdmi.Children; u++)
        MwPowerState(Ad, u, on ? PowerDeviceD0 : PowerDeviceD3, PowerActionNone);
}

/* dxgkrnl's order: the children down, then the adapter; the adapter up,
 * then the children. */
static void down(POWER_ACTION a)
{
    children(FALSE);
    CHECK(MwPowerState(Ad, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, a) == 0, "%s: D3", what);
}
/* Windows, told that HDMI's monitor went: it commits what is left, and
 * when the monitor is reported again, the arrangement it had. */
static const COMBO *cur;
static unsigned replugs;
static void windows(void)
{
    TOPO t = topo(cur), rest = { 0 };
    ULONG hdmi = Ad->Hdmi.Out[MW_OUT_HDMI0].Child;

    if (!cur->hdmi || Told[hdmi] != 0)
        return;
    replugs++;
    for (int i = 0; i < t.n; i++)
        if (t.p[i].tgt != hdmi)
            rest.p[rest.n++] = t.p[i];
    if (rest.n)
        CHECK(Set(&rest) == 0, "%s: what is left without HDMI", what);
    for (int k = 0; k < 80 && Told[hdmi] != 1 && Bd.hpd[0]; k++)
        Pump(1);
    if (Bd.hpd[0]) {
        CHECK(Told[hdmi] == 1, "%s: HDMI's monitor is not reported again", what);
        CHECK(Set(&t) == 0, "%s: the arrangement again", what);
    }
}
static void up(void)
{
    /* D0's action is not to be relied on (Microsoft Learn): a wrong one. */
    CHECK(MwPowerState(Ad, DISPLAY_ADAPTER_HW_ID, PowerDeviceD0, PowerActionShutdown) == 0, "%s: D0", what);
    children(TRUE);
    for (ULONG s2 = 0; s2 < Ad->Hdmi.Sources; s2++)
        MwHpdSourceVisible(Ad, s2);     /* and its sources are to be seen */
    Pump(2);
    windows();
    Pump(6);
    RunVsync(40);
}

/* The old MwSetPowerState (adapter.c before power.c), word for word. */
static void oldPower(ULONG Uid, DEVICE_POWER_STATE State)
{
    MW_ADAPTER *a = Ad;
    if (Uid != DISPLAY_ADAPTER_HW_ID && a != NULL && MwHpdOutputPower(a, Uid, State == PowerDeviceD0))
        return;
    if (Uid != DISPLAY_ADAPTER_HW_ID && a != NULL && a->Hdmi.R88 && MwDualOn(a))
        MwHpdChildPower(a, Uid, State == PowerDeviceD0);
    else if (Uid != DISPLAY_ADAPTER_HW_ID)
        MwBacklightPower(a, State == PowerDeviceD0);
    else if (a != NULL) {
        if (State != PowerDeviceD0) {
            MwR68IrqStop(a);
            MwVxStop(a);
        }
        MwR88DvfsPower(a, State == PowerDeviceD0);
        MwScanPower(a, State == PowerDeviceD0);
        if (State == PowerDeviceD0) {
            MwR68IrqStart(a);
            MwVxCommitted(a);
        }
    }
}

typedef struct { ULONG v[0x2100 / 4]; ULONG mmu[2][2]; } SNAP;
static void snap(SNAP *s)
{
    /* Not state: REG_CFG_DONE (what was last written to it), the ports'
     * interrupt status. */
    for (ULONG o = 0; o < 0x2100; o += 4)
        s->v[o / 4] = (o == 0 || (o >= 0xA0 && o < 0xE0)) ? 0 : HwRd(VOPB + o);
    for (int m = 0; m < 2; m++) {
        s->mmu[m][0] = HwRd(VOPB + 0x7E00 + m * 0x100);                 /* DTE_ADDR */
        s->mmu[m][1] = HwRd(VOPB + 0x7E04 + m * 0x100) & 1;             /* paging */
    }
}
static unsigned differ(const SNAP *a, const SNAP *b, int say)
{
    unsigned n = 0;
    for (ULONG o = 0; o < 0x2100; o += 4)
        if (a->v[o / 4] != b->v[o / 4]) {
            if (say && n < 12) printf("    VOP %04x: %08x, was %08x\n", o, b->v[o / 4], a->v[o / 4]);
            n++;
        }
    for (int m = 0; m < 2; m++)
        for (int k = 0; k < 2; k++)
            if (a->mmu[m][k] != b->mmu[m][k]) {
                if (say) printf("    MMU%d %s: %08x, was %08x\n", m, k ? "paging" : "directory", b->mmu[m][k], a->mmu[m][k]);
                n++;
            }
    return n;
}

/* The vsyncs Windows is told of in a second, by target. */
static void vsyncs(unsigned by[8])
{
    memset(VsyncBy, 0, sizeof(VsyncBy));
    RunVsync(1000);
    memcpy(by, VsyncBy, sizeof(VsyncBy));
}

static void extras(const COMBO *c)
{
    static D3DDDI_GAMMA_RAMP_RGB256x3x16 ramp;
    static UCHAR shape[32 * 32 * 4];
    DXGKARG_SETPOINTERSHAPE sh = { 0 };
    DXGKARG_SETPOINTERPOSITION pos = { 0 };
    D3DKMDT_VIDPN_PRESENT_PATH p = { 0 };
    SNAP a, b;
    NTSTATUS st;

    extrasRegs = 0;
    if (!c->set[0] || strcmp(c->set[0], "HwCursor"))
        return;
    snap(&a);
    for (int i = 0; i < 256; i++)
        ramp.Red[i] = ramp.Green[i] = ramp.Blue[i] = (USHORT)((i * i / 255) << 8);
    p.GammaRamp.Type = D3DDDI_GAMMARAMP_RGB256x3x16;
    p.GammaRamp.DataSize = sizeof(ramp);
    p.GammaRamp.Data.pRgb256x3x16 = &ramp;
    MwVxGammaPath(Ad, &p);
    memset(shape, 0xFF, sizeof(shape));
    sh.Flags.Value = 2;                 /* DXGK_POINTERFLAGS: Color */
    sh.Width = sh.Height = 32;
    sh.Pitch = 32 * 4;
    sh.pPixels = shape;
    st = MwVxSetPointerShape(Ad, &sh);
    pos.X = pos.Y = 100;
    pos.Flags.Visible = 1;
    (void)MwVxSetPointerPosition(Ad, &pos);
    MwVxCommitted(Ad);
    Pump(2);
    snap(&b);
    extrasRegs = differ(&a, &b, 0);
    CHECK(st == 0 && extrasRegs != 0, "%s: the pointer (0x%x, why 0x%x) and the ramp changed %u registers", c->name, (unsigned)st,
          Trace("Vx_CurWhy"), extrasRegs);
}

/* Without the setting: the same writes, to the last one, as the old code. */
static void identical(const COMBO *c)
{
    HWW *first;
    unsigned n;

    what = c->name;
    cur = c;
    if (!begin(c, 0)) return;
    CHECK(Ad->PwSetting == 0 && Trace("PowerResume") == 0, "%s: off by default", what);
    HwLogReset();
    for (ULONG u = 0; u < Ad->Hdmi.Children; u++) oldPower(u, PowerDeviceD3);
    oldPower(DISPLAY_ADAPTER_HW_ID, PowerDeviceD3);
    oldPower(DISPLAY_ADAPTER_HW_ID, PowerDeviceD0);
    for (ULONG u = 0; u < Ad->Hdmi.Children; u++) oldPower(u, PowerDeviceD0);
    for (ULONG s2 = 0; s2 < Ad->Hdmi.Sources; s2++) MwHpdSourceVisible(Ad, s2);
    Pump(2);
    windows();
    Pump(6); RunVsync(40);
    n = HwLogN;
    first = malloc((n + 1) * sizeof(HWW));
    memcpy(first, HwLog, n * sizeof(HWW));
    AdapterStop(1);

    if (!begin(c, 0)) { free(first); return; }
    HwLogReset();
    down(PowerActionHibernate);
    CHECK(GpuDowns == 0, "%s: the GPU is not asked without the setting", what);
    up();
    CHECK(HwLogN == n && memcmp(first, HwLog, n * sizeof(HWW)) == 0, "%s: %u writes, the old code made %u", what, HwLogN, n);
    CHECK(GpuDowns == 0 && GpuUps == 0 && Trace("Pw_Step") == 0xDEADDEADu, "%s: nothing of PowerResume ran", what);
    free(first);
    AdapterStop(1);
}

static void cycles(const COMBO *c)
{
    SNAP before, after;
    unsigned live, relit, ind, v0[8], v1[8];
    ULONG duty, maps;

    int told[8];

    what = c->name;
    cur = c;
    GpuDowns = GpuUps = 0;
    if (!begin(c, 3)) return;
    CHECK(Ad->PwSetting == 3, "%s: the setting", what);
    snap(&before);
    memcpy(told, Told, sizeof(told));

    /* D3 and back, the power kept. */
    down(PowerActionHibernate);
    CHECK(GpuDowns == 1 && Ad->PwAdapterD3 && Ad->PwAction == PowerActionHibernate && !DvfsD0, "%s: down", what);
    CHECK((HwRd(VOPB + 0x7E04) & 1) == 0, "%s: translation is off in D3", what);
    MwPowerState(Ad, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, PowerActionHibernate);    /* twice: once */
    CHECK(GpuDowns == 1, "%s: a second D3", what);
    up();
    snap(&after);
    CHECK(GpuUps == 1 && !Ad->PwAdapterD3 && DvfsD0 && Trace("Pw_Step") == 15 && Trace("Pw_Fb") == 0, "%s: up, step %u, fb %u",
          what, Trace("Pw_Step"), Trace("Pw_Fb"));
    if (differ(&before, &after, 0))
        CHECK(0, "%s: D3 and back, %u registers differ", what, differ(&before, &after, 1));

    /* A hibernation: the firmware has run again. */
    live = MmLive();
    maps = Ad->ScanMaps;
    relit = Ad->PwRelit;
    if (Ad->BlVa != NULL) {
        Ad->BlSmooth = FALSE;
        Ad->BlLevel = 40;
        MwBacklightPower(Ad, FALSE); MwBacklightPower(Ad, TRUE);
    }
    duty = Ad->BlDuty;
    vsyncs(v0);
    ind = Indicates;
    replugs = 0;
    down(PowerActionHibernate);
    HwPowerCycle(c->boot);
    pins(c);
    up();
    snap(&after);
    vsyncs(v1);
    for (int k = 0, any = 0; k < 8; k++) {
        any |= v0[k] != 0;
        CHECK(v1[k] + 2 >= v0[k] && v1[k] <= v0[k] + 2 && (k < 7 || any), "%s: target %d: %u vsyncs in a second, %u before", what, k,
              v1[k], v0[k]);
    }
    CHECK(Trace("Pw_Step") == 15 && Trace("Pw_Fb") == 0 && GpuUps == 2, "%s: hibernation, step %u fb %u", what,
          Trace("Pw_Step"), Trace("Pw_Fb"));
    if (differ(&before, &after, 0))
        CHECK(0, "%s: after a hibernation %u registers differ", what, differ(&before, &after, 1));
    if (Ad->BlVa != NULL)
        CHECK(Ad->BlDuty == duty && READ_REGISTER_ULONG((volatile ULONG *)(Ad->BlVa + (Ad->BlPwmV2 ? 0x08 : 0x14))) == duty,
              "%s: the backlight's duty %u, Windows had %u", what, Ad->BlDuty, duty);
    CHECK(Ad->PwRelitFails == 0, "%s: %u outputs not set again", what, Ad->PwRelitFails);
    if (c->hdmi)
        CHECK(Ad->PwRelit > relit && replugs != 0, "%s: HDMI, which the driver had set, did not go and come back", what);
    else
        CHECK(Indicates == ind, "%s: the panel alone: Windows was told something", what);
    for (int k = 0; k < 8; k++)
        CHECK(Told[k] == told[k], "%s: child %d told %d, was %d", what, k, Told[k], told[k]);

    /* 50 of them. */
    for (int i = 0; i < 50; i++) {
        down(i & 1 ? PowerActionHibernate : PowerActionSleep);
        HwPowerCycle(c->boot);
        pins(c);
        up();
        if (i == 0) live = MmLive();
    }
    snap(&after);
    CHECK(MmLive() == live, "%s: %u blocks of memory after 50, %u after one", what, MmLive(), live);
    CHECK(Ad->ScanMaps == maps, "%s: IOMMU mappings %u, were %u", what, Ad->ScanMaps, maps);
    CHECK(GpuDowns == 52 && GpuUps == 52 && Ad->PwRelitFails == 0, "%s: %u downs, %u ups", what, GpuDowns, GpuUps);
    if (differ(&before, &after, 0))
        CHECK(0, "%s: after 50 hibernations %u registers differ", what, differ(&before, &after, 1));
    AdapterStop(1);
}

/* The firmware's framebuffer is another one, or there is none: counted and
 * traced, and what the driver set itself is set again all the same. */
static void firmwareChanged(const COMBO *c)
{
    SNAP before, after;

    what = c->name;
    cur = c;
    if (!begin(c, 3)) return;
    snap(&before);
    down(PowerActionHibernate);
    HwPowerCycle(c->boot);
    pins(c);
    HwScreen(640, 480);
    up();
    CHECK(Trace("Pw_Fb") == 1 && Ad->PwFbChanged == 1 && Trace("Pw_FbW") == 640, "%s: another framebuffer: %u", what, Trace("Pw_Fb"));
    CHECK(Ad->PwRelitFails == 0 && Trace("Pw_Step") == 15, "%s: step %u", what, Trace("Pw_Step"));
    for (int np = 1; np <= 2; np++) {
        down(PowerActionHibernate);
        HwPowerCycle(c->boot);
        pins(c);
        HwNoPost = np;
        up();
        CHECK(Trace("Pw_Fb") == 2 && Ad->PwNoFb == (ULONG)np && Trace("Pw_Step") == 15, "%s: no POST display (%d): %u", what, np,
              Trace("Pw_Fb"));
        HwNoPost = 0;
    }
    snap(&after);
    /* The hardware is the firmware's as before in this model: the picture too. */
    if (differ(&before, &after, 0))
        CHECK(0, "%s: after them %u registers differ", what, differ(&before, &after, 1));
    AdapterStop(1);
}

/* Another monitor on HDMI after the hibernation, then none, then back. */
static void monitors(const COMBO *c)
{
    TOPO t = topo(c);
    unsigned ind;
    int hdmi = -1;

    what = c->name;
    cur = c;
    edid0 = e1080;
    if (!begin(c, 3)) { edid0 = e1440; return; }
    for (ULONG u = 0; u < Ad->Hdmi.Children; u++)
        if (u == Ad->Hdmi.Out[MW_OUT_HDMI0].Child) hdmi = (int)u;
    CHECK(hdmi >= 0 && Told[hdmi] == 1, "%s: HDMI's child %d", what, hdmi);

    down(PowerActionHibernate);
    HwPowerCycle(c->boot);
    Bd.edid[0] = eOther;
    pins(c);
    ind = Indicates;
    up();
    Pump(40);
    CHECK(Indicates >= ind + 2 && Told[hdmi] == 1, "%s: another monitor: %u indications, told %d", what, Indicates - ind, Told[hdmi]);
    CHECK(Ad->Hdmi.EdidSize >= 128 && memcmp(Ad->Hdmi.Edid, eOther, 128) == 0, "%s: the new monitor's EDID", what);
    CHECK(Set(&t) == 0, "%s: its arrangement", what);

    down(PowerActionHibernate);
    HwPowerCycle(c->boot);
    Bd.hpd[0] = 0;
    pins(c);
    up();
    Pump(60);
    CHECK(Told[hdmi] == 0, "%s: no monitor: told %d", what, Told[hdmi]);
    CHECK(Trace("Pw_Step") == 15, "%s: step %u", what, Trace("Pw_Step"));
    {
        TOPO one = { 1, { { 0, 0 } } };
        if (hdmi != 0)
            CHECK(Set(&one) == 0, "%s: the panel alone", what);
    }
    Bd.hpd[0] = 1; Bd.edid[0] = e1080;
    pins(c);
    Pump(60);
    CHECK(Told[hdmi] == 1, "%s: plugged in again: told %d", what, Told[hdmi]);
    CHECK(Set(&t) == 0, "%s: both again", what);
    AdapterStop(1);
    edid0 = e1440;
}

#include "power_calc.h"
/* The order of the steps (Pw_Step), and what the firmware's screen is taken for. */
static void calc(void)
{
    MW_PW_FB a = { 1920, 1080, 7680, 0xED000000ull }, b = a;
    unsigned last = 0;

    for (unsigned s = 1; s <= MW_PW_S_D0; s++) {
        CHECK(MwPwStepOk(last, s), "step %u after %u", s, last);
        last = s;
    }
    CHECK(MwPwStepOk(MW_PW_S_D0, MW_PW_S_IRQ_OFF) && MwPwStepOk(MW_PW_S_FW_WINDOW, MW_PW_S_D3), "down again, a step left out");
    CHECK(!MwPwStepOk(0, MW_PW_S_GPU_UP) && !MwPwStepOk(MW_PW_S_GPU_DOWN, MW_PW_S_GPU_UP), "up without a whole down");
    CHECK(!MwPwStepOk(MW_PW_S_WINDOW, MW_PW_S_MMU) && !MwPwStepOk(MW_PW_S_D3, MW_PW_S_FW_WINDOW) && !MwPwStepOk(3, 0) &&
          !MwPwStepOk(3, 16), "out of order");
    CHECK(MwPwFbState(1, &a, &b) == MW_PW_FB_SAME && MwPwFbState(0, &a, &b) == MW_PW_FB_NONE, "the same, the callback failed");
    b.Width = 0;
    CHECK(MwPwFbState(1, &b, &a) == MW_PW_FB_NONE, "width 0");
    b = a; b.Pitch = 7684;
    CHECK(MwPwFbState(1, &b, &a) == MW_PW_FB_CHANGED, "another pitch");
    b = a; b.Pa += 4096;
    CHECK(MwPwFbState(1, &b, &a) == MW_PW_FB_CHANGED, "another address");
}

int main(void)
{
    mon(e1080, &T1080, 1, 0); mon(e1440, &T1440, 2, 0); mon(eOther, &T1080, 9, 0);
    calc();
    printf("== PowerResume 0: every register write as before\n");
    for (unsigned i = 0; i < NCOMBO; i++) identical(&combos[i]);
    printf("== PowerResume 3: D3 and back, a hibernation, 50 of them\n");
    for (unsigned i = 0; i < NCOMBO; i++) cycles(&combos[i]);
    printf("== the firmware's screen changed, or none\n");
    for (unsigned i = 0; i < NCOMBO; i++) firmwareChanged(&combos[i]);
    printf("== another monitor, none\n");
    for (unsigned i = 0; i < NCOMBO; i++)
        if (combos[i].hdmi && combos[i].paths > 0) monitors(&combos[i]);
    printf("powertest: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
