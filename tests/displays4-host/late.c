// SPDX-License-Identifier: GPL-2.0
/*
 * Whatever outputs the firmware lit, HDMI comes up (rk3588_hdmi_calc.h
 * MwR88FwTake, one HDMI output, Displays4 0). Every set of HDMI0, HDMI1,
 * DP0 and the panel on VP2, with the monitors there at the start or plugged
 * in later, on either port, then moved to the other one. The registers are
 * judged by tests/four-model.
 */
#include "host.h"
#include "edid.h"
#include "../four-model/vop2_model.h"

#define F_HDMI0 1u
#define F_HDMI1 2u
#define F_DP0   4u
#define F_DSI   8u
#define VOPPA(o) (0xFDD90000u + (o))
#define FB 0xED000000u

static VM vm;
static UCHAR e1080[256], e1440[256];
static char what[160];
static unsigned vopWrites;

static void onWrite(ULONG pa, ULONG v)
{
    if (pa >= 0xFDD90000u && pa < 0xFDD97E00u) vopWrites++;
    VmWrPa(&vm, pa, v);
    for (int p = 0; p < 2; p++)
        if (pa == (p ? 0xFD5E4000u : 0xFD5E0000u) && (v & (1u << 23)))
            vm.PhyKhz[p] = (v & (1u << 7)) ? Trace("Mset_Clock") : 0;
}
static ULONG onRead(ULONG pa, ULONG v)
{
    uint32_t x;
    if (pa == 0xFD5E0080u || pa == 0xFD5E4080u)
        return vm.PhyKhz[pa == 0xFD5E4080u] ? 0xE : 0;
    if (pa == 0xFDD97E04u || pa == 0xFDD97F04u)
        return v;
    return VmRdPa(&vm, pa, &x) ? x : v;
}
static void onDelay(void) { for (int v = 0; v < 4; v++) VmFrame(&vm, v); }
static void judge(const char *who)
{
    vm.Issues = 0;
    VmCheck(&vm);
    for (unsigned i = 0; i < vm.Issues && i < VM_MAX_ISSUES; i++)
        CHECK(0, "%s, %s: %s", what, who, vm.Issue[i].Text);
    vm.Issues = 0;
}
static void pins(int m)
{
    Bd.hpd[0] = m & 1; Bd.hpd[1] = (m >> 1) & 1;
    HwPut(0xFD58C384u, (m & 1 ? 0x1Fu << 16 : 0) | (m & 2 ? 0x1Fu << 24 : 0));
}
static void vop(ULONG o, ULONG v) { VmWrPa(&vm, VOPPA(o), v); }

/* The firmware's picture on VP2 through Esmart2, on every output in Lit. Win
 * 0: its window is off. */
static int boot(unsigned lit, int mon, UINT w, UINT h, int win)
{
    ULONG ifen = 0, ht = w == 640 ? 800 : w == 800 ? 908 : 2200, vt = w == 640 ? 525 : w == 800 ? 1317 : 1125;

    HwOnWrite = NULL; HwOnRead = NULL;
    ForgetKept();
    if (Ad) { free(Ad); Ad = NULL; }
    memset(&Bd, 0, sizeof(Bd));
    HwReset(lit & F_DSI ? BOOT_DSI_VP2 : BOOT_HDMI0);
    HwScreen(w, h);
    VmInit(&vm, lit & F_DSI ? VM_FW_PANEL_VP2 : VM_FW_NONE);
    if (lit & F_HDMI0) { ifen |= 1u << 3 | 2u << 16; vm.PhyKhz[0] = ht * vt * 60 / 1000; }
    if (lit & F_HDMI1) { ifen |= 1u << 5 | 2u << 18; vm.PhyKhz[1] = ht * vt * 60 / 1000; }
    VmWrPa(&vm, 0xFD5A4008u, 0x120000u | (lit & F_HDMI0 ? 2u : 0) | (lit & F_HDMI1 ? 0x10u : 0));
    if (lit & F_DP0) ifen |= 1u << 0 | 2u << 12;
    if (lit & F_DSI) ifen |= 1u << 7;
    vop(0x600, 1u << 28); vop(0x604, 0x76543210u); vop(0x608, 0xA5A47738u); vop(0x030, 1u << 28);
    if (lit & (F_HDMI0 | F_HDMI1))              /* the first HDMI output's PHY clocks VP2 */
        VmWrPa(&vm, 0xFD7C0000u + 0x300 + 112 * 4, (3u << 16 | (lit & F_HDMI0 ? 1u : 2u)) << 11);
    if (lit != F_DSI) {
        vop(0xE0C, 2);
        vop(0xE48, ht << 16 | 44); vop(0xE4C, 100u << 16 | (100 + w));
        vop(0xE50, vt << 16 | 5); vop(0xE54, 20u << 16 | (20 + h));
        vop(0xE30, (52 + w / 2 - 1) << 16 | 44); vop(0x6E8, 52u << 24);
        vop(0x02C, 6u << 16 | 6u << 20);
        vop(0x028, ifen);
        vop(0xE00, lit ? 0xF : 0x8000000F);
    }
    vop(0x1C04, 0x0A << 4 | 0x0B << 12); vop(0x1C08, 2);
    vop(0x1C14, FB); vop(0x1C1C, w); vop(0x1C20, (h - 1) << 16 | (w - 1)); vop(0x1C24, (h - 1) << 16 | (w - 1));
    vop(0x1C10, win);
    vop(0x000, 0x48004u);
    Bd.edid[0] = e1440; Bd.edid[1] = e1080; Bd.edidBlocks[0] = Bd.edidBlocks[1] = 2; Bd.dp = (lit & F_DP0) != 0;
    pins(mon);
    vm.Issues = 0;
    HwOnWrite = onWrite; HwOnRead = onRead; HwOnDelay = onDelay;
    vopWrites = 0;
    return AdapterStart();
}

/* The commit Windows makes when it hears of a monitor, its preferred mode,
 * and what is on the wires then: HDMI on VP2, or on VP0 next to the panel.
 * Dp: DP0 still shows HDMI's picture, as no mode was set. */
static void commit(int port, int panel, int dp)
{
    TOPO t = { 1, { { 0, 0 } } };
    VM_PICTURE p;
    int vp = panel ? 0 : 2, st;
    UINT w = port ? 1920 : 2560, h = port ? 1080 : 1440;

    if (panel) { t.n = 2; t.p[1].src = 1; t.p[1].tgt = 1; }
    st = Set(&t);
    CHECK(st == 0, "%s: HDMI%d's commit 0x%x", what, port, st);
    CHECK(Ad->Hdmi.R88Port == (ULONG)port, "%s: port %u, the monitor is on HDMI%d", what, Ad->Hdmi.R88Port, port);
    CHECK(VmShows(&vm, vp, &p) && (p.Out == VM_HDMI0 + port || dp) && p.Win >= 0, "%s: HDMI%d shows nothing (out %d window %d)",
          what, port, p.Out, p.Win);
    CHECK(p.HDisplay == w && p.VDisplay == h && p.W == w && p.H == h, "%s: HDMI%d at %ux%u, window %ux%u", what, port,
          p.HDisplay, p.VDisplay, p.W, p.H);
    CHECK(p.RefreshMilliHz > 59000 && p.RefreshMilliHz < 61000, "%s: HDMI%d at %u mHz", what, port, p.RefreshMilliHz);
    CHECK(p.Addr == (panel ? Ad->Hdmi.X[0].FbPa.LowPart : Ad->Fb.PhysicAddress.LowPart), "%s: HDMI%d reads 0x%x", what, port,
          p.Addr);
    if (panel) {
        CHECK(VmShows(&vm, 2, &p) && p.Out == VM_MIPI1 && p.Win >= 0 && p.W == 800 && p.H == 1280, "%s: the panel is dark", what);
        CHECK(p.RefreshMilliHz > 50000 && p.RefreshMilliHz < 70000, "%s: the panel at %u mHz", what, p.RefreshMilliHz);
    }
    CHECK(vm.PhyKhz[port ^ 1] == 0, "%s: HDMI%d's PHY still runs", what, port ^ 1);
    if (!dp) judge("after the commit");
}

/* Unplugged, and plugged into the other port. */
static void move(int from, int child, int panel)
{
    pins(0); Pump(12);
    CHECK(Told[child] == 0, "%s: the unplug is not told", what);
    vm.PhyKhz[from] = 0;                        /* the old port's PHY is left on: not this test's */
    pins(from ? 1 : 2); Pump(14);
    CHECK(Told[child] == 1, "%s: the monitor on the other port is not told", what);
    commit(from ^ 1, panel, 0);
}

static void sets(void)
{
    static const struct { UINT w, h; } size[] = { { 1920, 1080 }, { 640, 480 } };

    for (unsigned lit = 0; lit < 16; lit++)
        for (int early = 0; early < 4; early++)
            for (int late = 0; late < 2; late++)
                for (int s = 0; s < 2; s++) {
                    int panel = (lit & F_DSI) != 0, child = panel, port = early == 3 ? panel || (lit & 3) == 2 : early ? early - 1 : late;
                    unsigned n;
                    if ((early && late) || (panel && s))
                        continue;
                    snprintf(what, sizeof(what), "lit%s%s%s%s, %s HDMI%d%s, %ux%u", lit & 1 ? " HDMI0" : "", lit & 2 ? " HDMI1" : "",
                             lit & 4 ? " DP0" : "", panel ? " DSI" : lit ? "" : " nothing", early ? "monitor on" : "plugged later into",
                             port, early == 3 ? " and the other" : "", panel ? 800 : size[s].w, panel ? 1280 : size[s].h);
                    CHECK(boot(lit, early, panel ? 800 : size[s].w, panel ? 1280 : size[s].h, 1), "%s: no start", what);
                    if (lit == F_DP0) {
                        CHECK(Ad->Hdmi.Level == 0 && Trace("R88_Off") == 3 && vopWrites == 0, "%s: DP alone is not left alone", what);
                        AdapterStop(0);
                        continue;
                    }
                    CHECK(Ad->Hdmi.Level == 3 && Trace("R88_Off") == 0, "%s: hot plug is off (R88_Off %u)", what, Trace("R88_Off"));
                    if (Ad->Hdmi.Level != 3) { AdapterStop(0); continue; }
                    CHECK(vopWrites == 0 || panel, "%s: %u VOP2 writes at start", what, vopWrites);
                    CHECK((int)Ad->Hdmi.Dsi == panel, "%s: Dsi %d", what, Ad->Hdmi.Dsi);
                    if (panel) {
                        VM_PICTURE p;
                        CHECK(VmShows(&vm, 2, &p) && (p.Out == VM_MIPI1 || (lit & F_DP0)) && p.W == 800 && p.RefreshMilliHz > 50000 && p.RefreshMilliHz < 70000,
                              "%s: the panel after the start (out %d, %u mHz)", what, p.Out, p.RefreshMilliHz);
                        CHECK(!vm.PhyKhz[0] && !vm.PhyKhz[1], "%s: a PHY runs next to the panel", what);
                        if (!(lit & F_DP0)) judge("after the start");
                    }
                    if (!early) {
                        TOPO t = { 1, { { 0, 0 } } };
                        Pump(10);
                        CHECK(Set(&t) == 0, "%s: no commit without a monitor", what);
                        if (!panel && s == 0 && (lit & (lit - 1)))
                            CHECK(vopWrites == 0, "%s: the firmware's picture is gone without a monitor", what);
                        n = Indicates;
                        pins(1 << port); Pump(14);
                        CHECK(Told[child] == 1 && Indicates > n, "%s: the plug is not told", what);
                        CHECK(Ad->Hdmi.EdidSize == 256, "%s: no EDID", what);
                    }
                    n = Indicates;
                    if (lit == (panel ? F_DSI : 1u << port) && early && s == 0 && !panel)
                        CHECK(Ad->Hdmi.Wire.Clock != 0, "%s: a plain boot forgets its timing", what);
                    if (!(panel && (lit & F_DP0))) {            /* DP0 mirrors the panel, as before: two outputs */
                        /* the plain boot, its timing the monitor's own: nothing is set */
                        commit(port, panel, (lit & F_DP0) && port == 1 && early && s == 0 && (lit & 3) == 2);
                        Pump(20);
                        CHECK(Indicates == n, "%s: told again after the commit", what);
                        move(port, child, panel);
                    }
                    AdapterStop(0);
                }
}

/* No window on the firmware's framebuffer; DSI next to HDMI with HDMI's
 * timing; a pinned port; HdmiHpd below 3 writes nothing. */
static void odd(void)
{
    snprintf(what, sizeof(what), "the firmware's window off");
    CHECK(boot(F_HDMI0, 1, 1920, 1080, 0) && Ad->Hdmi.Level == 3 && Trace("R88_AnyWin") == 1, "%s: not taken", what);
    commit(0, 0, 0);
    AdapterStop(0);
    snprintf(what, sizeof(what), "the panel's window off");
    CHECK(boot(F_DSI, 1, 800, 1280, 0) && Ad->Hdmi.Level == 0 && Trace("R88_Off") == 4 && vopWrites == 0, "%s: taken", what);
    AdapterStop(0);
    for (int port = 0; port < 2; port++) {
        snprintf(what, sizeof(what), "all lit, HDMI%d pinned", port);
        SetSetting("Rk3588HdmiPort", port);
        CHECK(boot(7, 3, 1920, 1080, 1), "%s: no start", what);
        commit(port, 0, 0);
        AdapterStop(0);
        snprintf(what, sizeof(what), "HDMI%d lit, HDMI%d pinned", port ^ 1, port);
        CHECK(boot(1u << (port ^ 1), 3, 1920, 1080, 1), "%s: no start", what);
        commit(port, 0, 0);
        AdapterStop(0);
        ClearSettings();
    }
    for (int level = 1; level < 3; level++)
        for (unsigned lit = 0; lit < 16; lit++) {
            snprintf(what, sizeof(what), "HdmiHpd %d, lit 0x%x", level, lit);
            SetSetting("HdmiHpd", level);
            CHECK(boot(lit, 0, lit & 8 ? 800 : 1920, lit & 8 ? 1280 : 1080, 1), "%s: no start", what);
            pins(3); Pump(20); pins(0); Pump(20);
            CHECK(vopWrites == 0, "%s: %u VOP2 writes", what, vopWrites);
            AdapterStop(0);
            ClearSettings();
        }
}

/* The panel and HDMI, HDMI alone, and the driver restarted there: the panel
 * is given back, and the next start knows it. */
static void restart(void)
{
    /* HDMI alone from the panel, next to the panel, and alone on source 1
     * from the panel and from Extend. */
    for (int hdmi = 0; hdmi < 2; hdmi++)
        for (int k = 0; k < 4; k++) {
            const int both = k == 1, src = k >= 2;
            TOPO t = { 1, { { src, 1 } } }, e = { 2, { { 0, 0 }, { 1, 1 } } };
            VM_PICTURE p;
            snprintf(what, sizeof(what), "DSI, HDMI%d %s on source %d%s, restart", hdmi, both ? "next to it" : "alone", src,
                     k == 3 ? " from Extend" : "");
            if (both) { t.n = 2; t.p[1].src = 1; t.p[1].tgt = 0; }
            CHECK(boot(F_DSI, 1 << hdmi, 800, 1280, 1), "%s: no start", what);
            Pump(14);
            CHECK(k != 3 || Set(&e) == 0, "%s: no Extend", what);
            CHECK(Set(&t) == 0, "%s: no commit", what);
            for (int n = 0; n < 2; n++) {
                AdapterStop(1);
                CHECK(AdapterStart(), "%s: no second start", what);
                CHECK(Ad->Hdmi.Level == 3 && Trace("R88_Off") == 0 && Ad->Hdmi.Dsi, "%s: level %u, R88_Off %u", what, Ad->Hdmi.Level,
                      Trace("R88_Off"));
                CHECK(VmShows(&vm, 2, &p) && p.Out == VM_MIPI1 && p.Win >= 0 && p.W == 800 && p.H == 1280, "%s: the panel is dark", what);
                Pump(14);
                CHECK(Set(&t) == 0, "%s: no commit after it", what);
                CHECK(VmShows(&vm, 0, &p) && p.Out == VM_HDMI0 + hdmi && p.Win >= 0, "%s: HDMI is dark after it", what);
            }
            AdapterStop(0);
        }
}

/* The same with DisplayPort alone, from the panel and from Extend. */
static void restartDp(void)
{
    for (int k = 0; k < 4; k++) {
        const int from = k & 1, src = k >> 1;
        TOPO a = { 1, { { 0, 0 } } }, t = { 1, { { src, 2 } } };
        VM_PICTURE p;
        snprintf(what, sizeof(what), "DSI, DP alone on source %d from %s, restart", src, from ? "Extend" : "the panel");
        if (from) { a.n = 2; a.p[1].src = 1; a.p[1].tgt = 1; }
        ClearSettings();
        SetSetting("UsbcDp", 1);
        CHECK(boot(F_DSI, 1, 800, 1280, 1), "%s: no start", what);
        AdapterStop(0);                         /* boot() has no monitor on USB-C with the panel */
        Bd.dp = 1; Bd.dpEdid = e1440;
        CHECK(AdapterStart(), "%s: no start with it", what);
        Pump(14);
        CHECK(Ad->Hdmi.Dp.On && Ad->Hdmi.Children == 3, "%s: DP %u, children %u", what, Ad->Hdmi.Dp.On, Ad->Hdmi.Children);
        CHECK(Set(&a) == 0 && Set(&t) == 0, "%s: no commit", what);
        for (int n = 0; n < 2; n++) {
            AdapterStop(1);
            CHECK(AdapterStart(), "%s: no second start", what);
            CHECK(Ad->Hdmi.Level == 3 && Trace("R88_Off") == 0 && Ad->Hdmi.Dsi, "%s: level %u, R88_Off %u", what, Ad->Hdmi.Level,
                  Trace("R88_Off"));
            CHECK(VmShows(&vm, 2, &p) && p.Win >= 0 && p.W == 800 && p.H == 1280, "%s: the panel is dark", what);
            Pump(14);
            CHECK(Set(&t) == 0, "%s: no commit after it", what);
        }
        AdapterStop(0);
        ClearSettings();
    }
}

/* Rk3588LateHdmi 0: a single HDMI or panel output is taken over, nothing
 * else, and hot plug works on it without the first plug's own handling. */
static void off(void)
{
    for (unsigned lit = 0; lit < 16; lit++) {
        int n = (lit & 1) + ((lit >> 1) & 1) + ((lit >> 3) & 1), panel = (lit & F_DSI) != 0;
        snprintf(what, sizeof(what), "Rk3588LateHdmi 0, lit 0x%x", lit);
        SetSetting("Rk3588LateHdmi", 0);
        CHECK(boot(lit, 0, panel ? 800 : 1920, panel ? 1280 : 1080, 1), "%s: no start", what);
        CHECK(vopWrites == 0, "%s: %u VOP2 writes at start", what, vopWrites);
        if (n != 1) {
            CHECK(Ad->Hdmi.Level == 0 && Trace("R88_Off") == 3, "%s: taken over", what);
        } else {
            CHECK(Ad->Hdmi.Level == 3 && Trace("R88_Off") == 0, "%s: hot plug is off", what);
            pins(lit & F_HDMI1 ? 2 : 1); Pump(14);
            CHECK(!Ad->Hdmi.R88Assumed && !Ad->Hdmi.R88Late && !Ad->Hdmi.R88Keep && Ad->Hdmi.R88Extra == 0, "%s: the late plug's handling", what);
            CHECK(Ad->Hdmi.EdidSize == (panel ? 256 : 0) || !panel, "%s: hot plug", what);
            if (panel) CHECK(Told[1] == 1, "%s: the plug is not told", what);
        }
        AdapterStop(0);
        ClearSettings();
    }
}

int main(void)
{
    mon(e1080, &T1080, 1, 0); mon(e1440, &T1440, 2, 0);
    sets(); odd(); off(); restart(); restartDp();
    printf("late: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
