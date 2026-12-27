// SPDX-License-Identifier: GPL-2.0
/*
 * Displays4 0: what the driver writes, scenario by scenario, as a hash of
 * every register write in order, against legacy.txt, which was made from
 * the driver before Displays4 and DisplayOffSignal (next-integration
 * 3fd04ff; make golden). dsi-hdmi0-exclusive is newer: its last start finds
 * HDMI lit through a window that is not on the firmware's framebuffer, which
 * hot plug now takes over (R88_AnyWin). So are the four with DP: it goes off
 * before a stop, and a sink is woken before its EDID is read.
 */
#include "host.h"
#include "edid.h"
static ULONG64 h;
static UCHAR e1080[256], e1440[256], e2160[256];
static void mix(ULONG64 v) { for (int i = 0; i < 8; i++) h = (h ^ ((v >> (8 * i)) & 0xFF)) * 0x100000001B3ull; }
static void took(void)
{
    for (unsigned i = 0; i < HwLogN; i++) { mix(HwLog[i].pa); mix(HwLog[i].v); }
    mix(HwLogN);
    for (int i = 0; i < 4; i++) { mix((ULONG64)Told[i]); mix(VsyncBy[i]); }
    if (getenv("WRITES")) for (unsigned i = 0; i < HwLogN; i++) printf("  %08x %08x\n", HwLog[i].pa, HwLog[i].v);
    HwLogReset();
}
static TOPO T(int n, ULONG s0, ULONG t0, ULONG s1, ULONG t1, ULONG s2, ULONG t2)
{ TOPO t = { n, { { s0, t0 }, { s1, t1 }, { s2, t2 } } }; return t; }
static void set(TOPO t) { int st = Set(&t); mix((ULONG64)(LONG64)st); took(); }
static MW_ALLOCATION *cur[4][3];
static void draw(ULONG src, UINT w, UINT hh)
{
    for (int i = 0; i < 3; i++) { if (cur[src][i]) Unprimary(cur[src][i]); cur[src][i] = Primary(src, w, hh); }
    for (int i = 0; i < 5; i++) { Flip(src, cur[src][i % 3]); RunVsync(17); }
    took();
}
static void undraw(void) { for (int s = 0; s < 4; s++) for (int i = 0; i < 3; i++) if (cur[s][i]) { Unprimary(cur[s][i]); cur[s][i] = NULL; } took(); }
static void vis(ULONG s, BOOLEAN on) { DXGKARG_SETVIDPNSOURCEVISIBILITY v = { s, on }; MwSetVidPnSourceVisibility(Ad, &v); took(); }
/* adapter.c MwSetPowerState for a child; without DisplayOffSignal in the
 * tree that made legacy.txt. */
extern BOOLEAN MwHpdOutputPower(MW_ADAPTER *A, ULONG Uid, BOOLEAN On) __attribute__((weak));
static void power(ULONG uid, BOOLEAN on)
{
    if (!MwHpdOutputPower || !MwHpdOutputPower(Ad, uid, on)) {
        if (Ad->Hdmi.R88 && MwDualOn(Ad)) MwHpdChildPower(Ad, uid, on);
        else MwBacklightPower(Ad, on);
    }
    took();
}
/* The display timeout: the sources invisible, the monitors down, a minute,
 * and back; then with the monitors' hot plug gone meanwhile. */
static void timeout(ULONG hpd)
{
    ULONG n = Ad->Hdmi.Children;
    for (int again = 0; again < 2; again++) {
        for (ULONG s = 0; s < (n > 1 ? 2u : 1u); s++) vis(s, FALSE);
        for (ULONG c = 0; c < n; c++) power(c, FALSE);
        if (again) HwPut(0xFD58C384u, 0);
        Pump(20); took();
        if (again) HwPut(0xFD58C384u, hpd);
        for (ULONG c = 0; c < n; c++) power(c, TRUE);
        for (ULONG s = 0; s < (n > 1 ? 2u : 1u); s++) vis(s, TRUE);
        Pump(20); took();
    }
}
static void walk(int boot, int dp)
{
    ULONG n;
    n = Ad->Hdmi.Children;
    mix(n);
    for (ULONG a = 0; a < n; a++) { set(T(1, 0, a, 0, 0, 0, 0)); RunVsync(40); took(); }
    for (ULONG a = 0; a < n; a++) for (ULONG b = 0; b < n; b++) { set(T(2, 0, a, 1, b, 0, 0)); RunVsync(40); took(); }
    /* Duplicate, refused but with HdmiDuplicate */
    if (n > 1) { TOPO t = T(2, 0, 0, 0, 1, 0, 0); set(t); t.p[0].rot = t.p[1].rot = 90; set(t); draw(0, 800, 1280); undraw(); }
    if (n > 2) { set(T(3, 0, 0, 1, 1, 2, 2)); set(T(3, 0, 1, 1, 2, 2, 0)); set(T(3, 0, 2, 1, 0, 2, 1)); }
}
static int tspi4m;              /* the same on the TaishanPi 4M with its defaults turned off */
static void run(const char *name, int boot, int p0, int p1, int dp)
{
    TOPO t;
    if (tspi4m) { SetSetting("Displays4", 0); if (!HasSetting("HdmiDuplicate")) SetSetting("HdmiDuplicate", 0); }
    h = 0xCBF29CE484222325ull;
    ForgetKept();
    if (Ad) memset(Ad, 0, sizeof(*Ad)), free(Ad), Ad = NULL;
    memset(&Bd, 0, sizeof(Bd));
    Bd.tspi4m = tspi4m;
    HwReset(boot);
    HwLogReset();
    Bd.hpd[0] = p0; Bd.hpd[1] = p1; Bd.dp = dp;
    Bd.edid[0] = e1440; Bd.edid[1] = e1080; Bd.edidBlocks[0] = Bd.edidBlocks[1] = 2; Bd.dpEdid = e1440;
    HwPut(0xFD58C384u, (p0 ? 0x1Fu << 16 : 0) | (p1 ? 0x1Fu << 24 : 0));
    mix((ULONG64)AdapterStart());
    took();
    walk(boot, dp);
    /* the desktop, on the first arrangement */
    if (Ad->Hdmi.Children > 1) {
        t = T(2, 0, 0, 1, 1, 0, 0);
        set(t);
        draw(0, Ad->Fb.Width, Ad->Fb.Height);
        draw(1, 1920, 1080); draw(1, 2560, 1440);
        vis(1, FALSE); vis(1, TRUE); vis(0, FALSE); vis(0, TRUE);
        t.p[1].w = 1920; t.p[1].h = 1080; set(t); draw(1, 1920, 1080);
        t.p[1].w = 1280; t.p[1].h = 720; set(t); draw(1, 1280, 720);
        t.p[0].rot = 90; set(t); t.p[0].rot = 0; set(t);
    } else {
        t = T(1, 0, 0, 0, 0, 0, 0); set(t); draw(0, Ad->Fb.Width, Ad->Fb.Height);
        t.p[0].w = 1280; t.p[0].h = 720; set(t); draw(0, 1280, 720);
    }
    timeout((p0 ? 0x1Fu << 16 : 0) | (p1 ? 0x1Fu << 24 : 0));
    /* unplugged, the other port plugged, back */
    HwPut(0xFD58C384u, 0); Bd.hpd[0] = Bd.hpd[1] = 0; Pump(12); took();
    HwPut(0xFD58C384u, 0x1Fu << 16); Bd.hpd[0] = 1; Pump(12); took(); set(t);
    HwPut(0xFD58C384u, 0); Bd.hpd[0] = 0; Pump(12); took();
    HwPut(0xFD58C384u, 0x1Fu << 24); Bd.hpd[1] = 1; Pump(12); took(); t.p[1].w = t.p[1].h = 0; set(t);
    /* a PHY that does not lock */
    HwPut(0xFD5E0080u, 0); HwPut(0xFD5E4080u, 0);
    if (Ad->Hdmi.Children > 1) { t.p[1].w = 1280; t.p[1].h = 720; set(t); }
    HwPut(0xFD5E0080u, 0xE); HwPut(0xFD5E4080u, 0xE); set(t);
    MwScanPower(Ad, FALSE); MwScanPower(Ad, TRUE); took();
    Bd.dp = 0; Pump(12); Bd.dp = dp; Pump(20); took();
    undraw();
    AdapterStop(1); took();
    mix((ULONG64)AdapterStart()); took();
    set(T(1, 0, 0, 0, 0, 0, 0)); AdapterStop(1); took();
    printf("%-28s %016llx\n", name, (unsigned long long)h);
}
int main(int argc, char **argv)
{
    tspi4m = argc > 1;
    mon(e1080, &T1080, 1, 0); mon(e1440, &T1440, 2, 0); mon(e2160, &T2160, 3, 1);
    run("dsi", BOOT_DSI_VP2, 0, 0, 0);
    run("dsi-hdmi0", BOOT_DSI_VP2, 1, 0, 0);
    run("dsi-hdmi1", BOOT_DSI_VP2, 0, 1, 0);
    run("hdmi0", BOOT_HDMI0, 1, 0, 0);
    run("hdmi1", BOOT_HDMI1, 0, 1, 0);
    SetSetting("UsbcDp", 1);
    run("dsi-hdmi0-dp1", BOOT_DSI_VP2, 1, 0, 1);
    run("hdmi0-dp1", BOOT_HDMI0, 1, 0, 1);
    SetSetting("UsbcDp", 2);
    run("dsi-dp2-late", BOOT_DSI_VP2, 0, 0, 0);
    run("dsi-both-dp2", BOOT_DSI_VP2, 1, 1, 1);
    SetSetting("HdmiDuplicate", 1);
    run("dsi-hdmi1-dp2-dup", BOOT_DSI_VP2, 0, 1, 1);
    ClearSettings(); SetSetting("HdmiExtend", 0);
    run("dsi-hdmi0-exclusive", BOOT_DSI_VP2, 1, 0, 0);
    ClearSettings(); SetSetting("HwCursor", 1); SetSetting("VopGamma", 1); SetSetting("AfbcScanOut", 1);
    run("dsi-hdmi0-cursor-afbc", BOOT_DSI_VP2, 1, 0, 0);
    return fails != 0;
}
