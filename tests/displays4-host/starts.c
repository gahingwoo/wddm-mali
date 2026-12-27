// SPDX-License-Identifier: GPL-2.0
/*
 * Displays4 on, from whatever today's firmware leaves: any set of outputs
 * lit on VP2, monitors on HDMI and USB-C there or not, little memory. A
 * start runs four.c and every monitor comes up, also after unplugging and
 * after restarts of the adapter; or D4_Off says why not, and then the driver
 * does what it does with Displays4 0, write by write. It never has fewer
 * displays than that.
 */
#include "lit.h"

static ULONG64 hash;
static void took(int vopOnly)
{
    for (unsigned i = 0; i < HwLogN; i++) {
        if (vopOnly && (HwLog[i].pa & 0xFFFF0000u) != 0xFDD90000u)
            continue;
        hash = (hash ^ HwLog[i].pa) * 0x100000001B3ull;
        hash = (hash ^ HwLog[i].v) * 0x100000001B3ull;
    }
    for (int i = 0; i < 4; i++) hash = (hash ^ (ULONG64)Told[i]) * 0x100000001B3ull;
    HwLogReset();
}
static int monitors(void) { int n = 0; for (ULONG c = 0; c < Ad->Hdmi.Children; c++) n += Told[c] == 1; return n; }

/* What the driver does without Displays4, the same whether it was asked for
 * or not. */
static void plain(int vopOnly)
{
    TOPO a = { 1, { { 0, 0 } } }, b = { 2, { { 0, 0 }, { 1, 1 } } };
    took(vopOnly);
    Set(&a); Pump(12); took(vopOnly);
    if (Ad->Hdmi.Children > 1) { Set(&b); took(vopOnly); }
    pins(1); Pump(14); Set(&a); if (Ad->Hdmi.Children > 1) Set(&b); took(vopOnly);
    pins(0); Pump(14); pins(2); Pump(14); Set(&a); if (Ad->Hdmi.Children > 1) Set(&b); took(vopOnly);
}

/* Every connected output extended; with three next to the panel on VP2 the
 * last is left out. Each shows its framebuffer, whole. */
static void extend(const char *who)
{
    TOPO t = { 0 };
    int want[4] = { 0 };
    for (int o = 0; o < 4; o++)
        if (Ad->Hdmi.Out[o].Present && Told[Ad->Hdmi.Out[o].Child] == 1 && !(Ad->Hdmi.FourPanelVp == 2 && t.n == 3)) {
            t.p[t.n].src = t.n; t.p[t.n++].tgt = Ad->Hdmi.Out[o].Child;
            want[o] = 1;
        }
    if (t.n == 0) return;
    CHECK(Set(&t) == 0, "%s, %s: %d displays refused", what, who, t.n);
    for (int v = 0; v < 4; v++) VmFrame(&vm, v);
    for (int o = 0; o < 4; o++) {
        VM_PICTURE p;
        int seen = 0, vo = o == 0 ? VM_MIPI1 : o == 3 ? VM_DP0 : VM_HDMI0 + o - 1;
        for (int v = 0; v < 4; v++) if (VmShows(&vm, v, &p) && p.Out == vo) { seen = p.Win >= 0; break; }
        CHECK(seen == want[o], "%s, %s: output %d %s", what, who, o, seen ? "is on" : "shows nothing");
        if (seen) CHECK(p.W == p.HDisplay && p.H == p.VDisplay && p.RefreshMilliHz > 50000 && p.RefreshMilliHz < 70000 && Owned(p.Addr, 4),
                        "%s, %s: output %d %ux%u in %ux%u at %u", what, who, o, p.W, p.H, p.HDisplay, p.VDisplay, p.RefreshMilliHz);
    }
    judge(who);
}

/* What is on when nothing is set, by board; 0 turns each off. */
static void defaults(void)
{
    static const struct { int board, usbc, four, dup, set4, setdup, dp; } k[] = {
        { 0, 0, 0, 0, -1, -1, 0 }, { 0, 1, 0, 0, -1, -1, 0 }, { 1, 1, 1, 1, -1, -1, 2 }, { 1, 0, 1, 1, -1, -1, 0 },
        { 1, 1, 0, 1, 0, -1, 2 }, { 1, 1, 1, 0, -1, 0, 2 }, { 1, 1, 0, 0, 0, 0, 2 }, { 0, 0, 1, 0, 1, -1, 2 }, { 0, 0, 1, 1, 1, 1, 2 },
    };
    dpThere = 0; ramMb = 0;
    for (unsigned i = 0; i < ARRAYSIZE(k); i++) {
        snprintf(what, sizeof(what), "defaults %u", i);
        ClearSettings();
        if (k[i].set4 >= 0) SetSetting("Displays4", k[i].set4);
        if (k[i].setdup >= 0) SetSetting("HdmiDuplicate", k[i].setdup);
        tspi4m = k[i].board; usbcpd = k[i].usbc;
        CHECK(boot(F_DSI, 1, 800, 1280, 1), "%s: no start", what);
        CHECK(Ad->Hdmi.Four == k[i].four && Ad->Hdmi.DupSetting == k[i].dup, "%s: Displays4 %d, HdmiDuplicate %d", what, Ad->Hdmi.Four, Ad->Hdmi.DupSetting);
        CHECK(Ad->Hdmi.Dp.Setting + Ad->Hdmi.Dp.HotPlug == k[i].dp, "%s: UsbcDp %d", what, Ad->Hdmi.Dp.Setting + Ad->Hdmi.Dp.HotPlug);
        AdapterStop(0);
    }
    tspi4m = usbcpd = 0;
}

static int counts[16], fourN, oldN;
static void one(unsigned lit, int mon, int dp, ULONG mb, int usbc)
{
    int panel = (lit & F_DSI) != 0, old, now, dpOn = dp || (lit & F_DP0);
    ULONG64 h0;
    ULONG why;

    dpThere = dp; ramMb = mb;
    /* Displays4 0 first */
    ClearSettings();
    if (usbc >= 0) SetSetting("UsbcDp", usbc);
    HwLogReset();
    snprintf(what, sizeof(what), "Displays4 0");
    CHECK(boot(lit, mon, panel ? 800 : 1920, panel ? 1280 : 1080, 1), "no start");
    old = monitors();
    hash = 0; plain((lit & F_DP0) != 0); h0 = hash;
    AdapterStop(0);

    snprintf(what, sizeof(what), "lit%s%s%s%s%s, monitors%s%s%s, %u MB%s", lit & 1 ? " HDMI0" : "", lit & 2 ? " HDMI1" : "", lit & 4 ? " DP" : "",
             panel ? " DSI" : "", lit ? "" : " nothing", mon & 1 ? " HDMI0" : "", mon & 2 ? " HDMI1" : "", dpOn ? " USB-C" : "", mb,
             usbc == 0 ? ", UsbcDp 0" : "");
    ClearSettings(); SetSetting("Displays4", 1);
    if (usbc >= 0) SetSetting("UsbcDp", usbc);
    HwLogReset();
    CHECK(boot(lit, mon, panel ? 800 : 1920, panel ? 1280 : 1080, 1), "%s: no start", what);
    why = Trace("D4_Off");
    if (why < 16) counts[why]++;
    now = monitors();
    CHECK(now >= old, "%s: %d displays, %d without Displays4 (D4_Off %u)", what, now, old, why);
    CHECK(now > 0, "%s: no display at all (D4_Off %u)", what, why);
    CHECK(Ad->Hdmi.Four == (why == 0), "%s: D4_Off %u", what, why);
    if (!Ad->Hdmi.Four) {
        oldN++;
        hash = 0; plain((lit & F_DP0) != 0);
        CHECK(hash == h0, "%s: not as with Displays4 0 (D4_Off %u)", what, why);
        /* a restart after it, with a monitor there: Displays4 where it can */
        AdapterStop(1);
        CHECK(AdapterStart() && monitors() > 0, "%s: restarted, no display", what);
        if (Ad->Hdmi.Four) extend("restarted");
        AdapterStop(0);
        return;
    }
    fourN++;
    if (lit != F_DP0) judge("start");
    CHECK(now == panel + (mon & 1) + (mon >> 1) + (dpOn && usbc != 0) || mb, "%s: %d displays", what, now);
    extend("first");
    /* everything out, back in, the other way round */
    pins(0); Pump(14);
    for (int o = 1; o < 3; o++) CHECK(Told[Ad->Hdmi.Out[o].Child] != 1, "%s: HDMI%d is still told", what, o - 1);
    extend("unplugged");
    if (!mb) {
        pins(3); Pump(14);
        for (int o = 1; o < 3; o++) CHECK(Told[Ad->Hdmi.Out[o].Child] == 1, "%s: HDMI%d is not told", what, o - 1);
        extend("both HDMI plugged in");
    }
    pins(mon); Pump(14);
    extend("back");
    for (int k = 0; k < 3; k++) {
        AdapterStop(k & 1);
        judge("stopped");
        CHECK(AdapterStart(), "%s: no restart", what);
        CHECK(Ad->Hdmi.Four && monitors() == now, "%s: restart %d: %d displays, D4_Off %u", what, k, monitors(), Trace("D4_Off"));
        judge("restarted");
        extend("after a restart");
    }
    /* restarted with every monitor gone, and one plugged in after that. With
     * HDMI0 on VP0 only four.c can take it; HDMI1 on VP2 is as after the
     * firmware, and the other way does. */
    if (!panel && !dpOn) {
        pins(0); Pump(14);
        AdapterStop(1);
        CHECK(AdapterStart() && (Ad->Hdmi.Four ? monitors() == 0 : monitors() == 1 && Trace("D4_Off") == 8), "%s: restarted without a monitor: %d displays, D4_Off %u", what, monitors(), Trace("D4_Off"));
        pins(mon); Pump(20);
        if (Ad->Hdmi.Four) {
            CHECK(monitors() == now, "%s: a monitor plugged in after it is not told", what);
            extend("plugged in after a restart");
        } else {
            TOPO t = { 1, { { 0, 0 } } };
            VM_PICTURE p;
            CHECK(monitors() == 1 && Set(&t) == 0, "%s: a monitor plugged in after it", what);
            for (int v = 0; v < 4; v++) VmFrame(&vm, v);
            CHECK(VmShows(&vm, 2, &p) && p.Win >= 0 && p.W == p.HDisplay && p.H == p.VDisplay, "%s: it shows nothing", what);
            judge("plugged in after a restart without Displays4");
        }
    }
    AdapterStop(0);
}

int main(void)
{
    mon(e1080, &T1080, 1, 0); mon(e1440, &T1440, 2, 0);
    defaults();
    for (unsigned lit = 0; lit < 16; lit++)
        for (int m = 0; m < 4; m++)
            for (int dp = 0; dp < ((lit & F_DP0) ? 1 : 2); dp++)
                one(lit, m, dp, 0, -1);
    /* little memory: 40 MB (one framebuffer), 5 (none) */
    for (ULONG mb = 5; mb <= 40; mb += 35)
        for (int m = 0; m < 4; m++) {
            one(F_DSI, m, 0, mb, -1); one(F_DSI, m, 1, mb, -1);
            if (m) one(m & 1 ? F_HDMI0 : F_HDMI1, m, 0, mb, -1);
            one(F_DP0, m, 0, mb, -1);
        }
    one(F_DP0, 0, 0, 0, 0); one(F_DP0, 1, 0, 0, 0); one(F_DSI, 1, 1, 0, 0);
    printf("starts: %d with Displays4, %d as without it (D4_Off", fourN, oldN);
    for (int i = 1; i < 16; i++) if (counts[i]) printf(" %d: %d", i, counts[i]);
    printf("); %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
