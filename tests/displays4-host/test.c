// SPDX-License-Identifier: GPL-2.0
/*
 * Displays4: the driver's files on the pretend board, tests/four-model
 * judging every register state. Every set of outputs and every way from one
 * to another, every order of plugging, a mode set that fails, limits, a
 * restart with four screens, flips, copies, rotation and the vsyncs.
 */
#include "host.h"
#include "edid.h"
#include "../four-model/vop2_model.h"

static VM vm;
static UCHAR e1080[256], e1440[256], e2160[256], eOther[256];
static const char *what = "";

/* ---- the model behind the registers ---- */
static ULONG phyClock(int p) { return Trace(p ? "H1_Mset_Clock" : "H0_Mset_Clock"); }
static void onWrite(ULONG pa, ULONG v)
{
    VmWrPa(&vm, pa, v);
    for (int p = 0; p < 2; p++)
        if (pa == (p ? 0xFD5E4000u : 0xFD5E0000u) && (v & (1u << 23)))
            vm.PhyKhz[p] = (v & (1u << 7)) && !Bd.phyFail[p] ? phyClock(p) : 0;
}
static ULONG onRead(ULONG pa, ULONG v)
{
    uint32_t x;
    if (pa == 0xFD5E0080u || pa == 0xFD5E4080u)
        return Bd.phyFail[pa == 0xFD5E4080u] ? 0 : 0xE;
    if (pa == 0xFDD97E04u || pa == 0xFDD97F04u)
        return v;
    return VmRdPa(&vm, pa, &x) ? x : v;
}
static MW_ALLOCATION *racer[4];         /* flipped by every source while a mode set waits */
static ULONG raced;
static void onDelay(void)
{
    for (int v = 0; v < 4; v++) VmFrame(&vm, v);
    for (int s = 0; s < 4; s++) if (racer[s]) { Flip(s, racer[s]); raced++; }
}
static void judge(const char *who)
{
    static unsigned seen;
    if (vm.Issues < seen) seen = 0;
    VmCheck(&vm);
    for (; seen < vm.Issues && seen < VM_MAX_ISSUES; seen++)
        CHECK(0, "%s, %s: %s", what, who, vm.Issue[seen].Text);
    if (vm.Issues >= VM_MAX_ISSUES) { vm.Issues = 0; seen = 0; }
}

/* ---- the board ---- */
static void hpdPins(void) { HwPut(0xFD58C384u, (Bd.hpd[0] ? 0x1Fu << 16 : 0) | (Bd.hpd[1] ? 0x1Fu << 24 : 0)); }
/* The firmware's HDMI picture: on VP2 through Esmart2, or where the four
 * display firmware has it. */
static void hdmiLit(int port, int vp, int e)
{
    ULONG w = 0x1800 + 0x200 * e, b = vp * 0x100;
    static const ULONG r[] = { 0xC0C, 0xC48, 0xC4C, 0xC50, 0xC54 };
    vm.PhyKhz[port] = 148500;
    VmWrPa(&vm, 0xFD7C0000u + 0x300 + 112 * 4, (3u << 16 | (port + 1u)) << (7 + 2 * vp));
    VmWrPa(&vm, 0xFD5A4008u, port ? 0x100010u : 0x20002u);
    for (int i = 0; i < 5; i++) VmWrPa(&vm, 0xFDD90000u + b + r[i], HwRd(0xFDD90000u + b + r[i]));
    VmWrPa(&vm, 0xFDD90C30u + b, ((vp == 2 ? 52 : 54) + 960 - 1) << 16 | 44); VmWrPa(&vm, 0xFDD906E0u + 4 * vp, (vp == 2 ? 52u : 54u) << 24);
    for (ULONG o = 0x600; o < 0x60C; o += 4) VmWrPa(&vm, 0xFDD90000u + o, HwRd(0xFDD90000u + o));
    for (ULONG o = w; o < w + 0x40; o += 4) VmWrPa(&vm, 0xFDD90000u + o, HwRd(0xFDD90000u + o));
    VmWrPa(&vm, 0xFDD90004u + w, (e & 1 ? 0x0C : 0x0A) << 4 | (e == 3 ? 0x0D : 0x0B) << 12); VmWrPa(&vm, 0xFDD90008u + w, e >= 2 ? 2 : 0);
    VmWrPa(&vm, 0xFDD9002Cu, HwRd(0xFDD9002Cu) | (port ? 6u << 20 : 6u << 16));
    VmWrPa(&vm, 0xFDD90028u, HwRd(0xFDD90028u));
    VmWrPa(&vm, 0xFDD90C00u + b, 0xF);
    VmWrPa(&vm, 0xFDD90000u, 0x8000u | 0x10001u << vp);
}
static int start(int boot, int p0, int p1, int dp)
{
    HwOnWrite = NULL; HwOnRead = NULL;
    ForgetKept();
    if (Ad) { free(Ad); Ad = NULL; }
    memset(&Bd, 0, sizeof(Bd));
    HwReset(boot);
    VmInit(&vm, boot == BOOT_DSI_VP2 ? VM_FW_PANEL_VP2 : boot == BOOT_DSI_VP3 ? VM_FW_PANEL_VP3 : VM_FW_NONE);
    if (boot == BOOT_HDMI0 || boot == BOOT_HDMI1) hdmiLit(boot == BOOT_HDMI1, 2, 2);
    if (boot == BOOT_F_HDMI0) hdmiLit(0, 0, 0);
    if (boot == BOOT_F_HDMI1) hdmiLit(1, 2, 3);
    /* The panel's framebuffer where dxgkrnl says it is. */
    if (boot == BOOT_DSI_VP2 || boot == BOOT_DSI_VP3) {
        for (ULONG o = 0x1C10; o < 0x1C2C; o += 4) VmWrPa(&vm, 0xFDD90000u + o, HwRd(0xFDD90000u + o));
        VmWrPa(&vm, 0xFDD90000u, boot == BOOT_DSI_VP3 ? 0x88008u : 0x48004u);
    }
    Bd.hpd[0] = p0; Bd.hpd[1] = p1; Bd.dp = dp;
    Bd.edid[0] = e1440; Bd.edid[1] = e1080; Bd.edidBlocks[0] = Bd.edidBlocks[1] = 2; Bd.dpEdid = e1440;
    hpdPins();
    vm.BudgetKhz = 1260000;
    HwOnWrite = onWrite; HwOnRead = onRead; HwOnDelay = onDelay;
    SetSetting("Displays4", 1);
    CHECK(AdapterStart(), "%s: no start", what);
    CHECK(Ad->Hdmi.Four, "%s: Displays4 does not run", what);
    judge("start");
    return Ad->Hdmi.Four;
}
static ULONG child(int out) { return Ad->Hdmi.Out[out].Child; }
static int vmOut(int out) { return out == 0 ? (HwBoot == BOOT_DSI_VP2 || HwBoot == BOOT_DSI_VP3 ? VM_MIPI1 : -1) : out == 3 ? VM_DP0 : VM_HDMI0 + out - 1; }
/* The port the model says shows out, -1 none. */
static int portOf(int out, VM_PICTURE *p)
{
    for (int v = 0; v < 4; v++)
        if (VmShows(&vm, v, p) && p->Out == vmOut(out)) return v;
    return -1;
}

/* A commit of the outputs in t (tgt an output here), and all that must be
 * true after it. */
static int go(TOPO t)
{
    ULONG sets[4], before[4], on = 0, mask = 0;
    MW_TIMING wire[4];
    TOPO u = t;
    int st;
    for (int o = 0; o < 4; o++) { sets[o] = Ad->Hdmi.Out[o].ModeSets; before[o] = Ad->Hdmi.Out[o].Vp; wire[o] = Ad->Hdmi.Out[o].Wire; }
    for (int i = 0; i < t.n; i++) { u.p[i].tgt = child(t.p[i].tgt); on |= 1u << t.p[i].tgt; }
    st = Set(&u);
    if (st == 0 && t.n)
        for (int o = 0; o < 4; o++) {
            VM_PICTURE p;
            const PATH *q = NULL;
            int v = portOf(o, &p), k;
            for (int i = 0; i < t.n; i++) if (t.p[i].tgt == (ULONG)o) q = &t.p[i];
            if (o == 0 && vmOut(0) < 0) continue;
            if (!q) {
                CHECK(v < 0 || (o == 0 && p.Win < 0), "%s: output %d is still on, VP%d", what, o, v);
                continue;
            }
            CHECK(v >= 0 && p.Win >= 0, "%s: output %d shows nothing (VP%d window %d)", what, o, v, p.Win);
            if (v < 0 || p.Win < 0) continue;
            CHECK((ULONG)v == Ad->Hdmi.Out[o].Vp || o == 0, "%s: output %d on VP%d, the table says %u", what, o, v, Ad->Hdmi.Out[o].Vp);
            CHECK(p.W == p.HDisplay && p.H == p.VDisplay, "%s: output %d window %ux%u in %ux%u", what, o, p.W, p.H, p.HDisplay, p.VDisplay);
            if (q->w) CHECK(p.W == q->w && p.H == q->h, "%s: output %d is %ux%u", what, o, p.W, p.H);
            k = (int)q->src;
            {
                ULONG fb = k ? Ad->Hdmi.X[k - 1].FbPa.LowPart : Ad->Fb.PhysicAddress.LowPart;
                ULONG iova = k ? Ad->Hdmi.X[k - 1].WinIova : Ad->ScanWinIova;
                BOOLEAN sh = k ? Ad->Hdmi.X[k - 1].Showing : Ad->ScanShowing;
                CHECK(p.Addr == (sh ? iova : fb), "%s: output %d reads %x, source %d has %x", what, o, p.Addr, k, sh ? iova : fb);
                CHECK((k ? Ad->Hdmi.X[k - 1].Target : Ad->Hdmi.ActiveTarget) == child(o), "%s: source %d's target", what, k);
            }
        }
    for (int o = 1; o < 4; o++) (void)sets, (void)before, (void)wire, (void)mask;
    judge("commit");
    return st;
}
static TOPO set(unsigned on, int perm)
{
    TOPO t = { 0 };
    ULONG s = 0;
    for (int k = 0; k < 4; k++) { int o = perm ? 3 - k : k; if (on & (1u << o)) { t.p[t.n].src = s++; t.p[t.n++].tgt = o; } }
    return t;
}

/* The same with source n for output n, so that one more or less moves no other. */
static TOPO own(unsigned on) { TOPO t = set(on, 0); for (int i = 0; i < t.n; i++) t.p[i].src = t.p[i].tgt; return t; }

/* ---- the tests ---- */

static void subsets(int boot, const char *name)
{
    what = name;
    unsigned have = boot == BOOT_DSI_VP2 || boot == BOOT_DSI_VP3 ? 15 : 14;
    if (!start(boot, 1, 1, 1)) return;
    CHECK(Ad->Hdmi.Children == (have == 15 ? 4u : 3u), "%s: %u children", name, Ad->Hdmi.Children);
    CHECK(Ad->Hdmi.Sources == (boot == BOOT_DSI_VP3 ? 4u : 3u), "%s: %u sources", name, Ad->Hdmi.Sources);
    if (boot == BOOT_DSI_VP2) {
        TOPO t = { 3, { { 0, child(1) }, { 1, child(2) }, { 2, child(3) } } };
        CHECK(Supported(&t) == 0, "%s: three on two ports", name);
        t.n = 2;
        CHECK(Supported(&t) == 1, "%s: two on two ports", name);
    }
    for (int perm = 0; perm < 2; perm++)
        for (unsigned a = 0; a < 16; a++)
            for (unsigned b = 0; b < 16; b++) {
                ULONG s[4], v0[4];
                TOPO ta = set(a, perm), tb = set(b, perm);
                int full = boot == BOOT_DSI_VP2 && (a & 14) == 14, fullb = boot == BOOT_DSI_VP2 && (b & 14) == 14, st;
                if ((a & ~have) || (b & ~have)) continue;
                st = go(ta);
                CHECK((st == 0) == !full, "%s: to %x: %x", name, a, st);
                for (int o = 0; o < 4; o++) { s[o] = Ad->Hdmi.Out[o].ModeSets; v0[o] = Ad->Hdmi.Out[o].Vp; }
                st = go(tb);
                CHECK((st == 0) == !fullb, "%s: %x to %x: %x", name, a, b, st);
                /* what stays on is not set again */
                for (int o = 1; o < 4 && st == 0; o++)
                    if (!full && (a & b & (1u << o)) && v0[o] == Ad->Hdmi.Out[o].Vp)
                        CHECK(s[o] == Ad->Hdmi.Out[o].ModeSets, "%s: %x to %x: output %d was set again", name, a, b, o);
            }
    AdapterStop(0);
}

/* One output worked on: no other running port may see a write. */
static void quiet(void)
{
    TOPO t = own(15);
    what = "one at a time";
    if (!start(BOOT_DSI_VP3, 1, 1, 1)) return;
    CHECK(go(t) == 0, "four on");
    for (int o = 1; o < 4; o++)
        for (int k = 0; k < 3; k++) {
            TOPO u = t;
            if (k == 0) { u.p[o].w = 1280; u.p[o].h = 720; }
            if (k == 1) u = own(15 & ~(1u << o));
            VmBegin(&vm, 1u << Ad->Hdmi.Out[o].Vp);
            CHECK(go(u) == 0, "output %d, step %d", o, k);
            VmEnd(&vm);
            if (k == 1) { VmBegin(&vm, 1u << (o == 1 ? 0 : o == 2 ? 2 : 1)); CHECK(go(t) == 0, "output %d back", o); VmEnd(&vm); }
        }
    AdapterStop(0);
}

static void plug(int o, int in) { if (o == 3) { Bd.dp = in; Bd.usbcpd = 1; UsbC(in); } else { Bd.hpd[o - 1] = in; hpdPins(); } }
/* The USB-C plug turned round while Windows keeps the path: the retraining
 * drives the pads the lanes are on now. */
static void turned(void)
{
    static const ULONG grf[2] = { 0xC00 | 0xE4, 0xF00 | 0x1B };     /* lane 0 on pad 0, on pad 3 */

    what = "USB-C turned round";
    if (!start(BOOT_DSI_VP2, 0, 0, 0)) return;
    HwPut(0xFD5A6000u, grf[0]);
    plug(3, 1);
    Pump(40);
    CHECK(go(set(9, 0)) == 0 && Ad->Hdmi.Dp.Live && Ad->Hdmi.Dp.Pad[0] == 0, "%s: at first on pad %u", what, Ad->Hdmi.Dp.Pad[0]);
    for (int k = 1; k < 4; k++) {
        plug(3, 0);
        Pump(40);
        HwPut(0xFD5A6000u, grf[k & 1]);
        plug(3, 1);
        Pump(40);
        CHECK(Ad->Hdmi.Dp.Live && Ad->Hdmi.Dp.Pad[0] == (k & 1 ? 3 : 0) && Ad->Hdmi.Dp.Pad[3] == (k & 1 ? 0 : 3),
              "%s, %d: live %d, lanes on pads %u..%u", what, k, Ad->Hdmi.Dp.Live, Ad->Hdmi.Dp.Pad[0], Ad->Hdmi.Dp.Pad[3]);
    }
    Ad->Hdmi.Dp.Trace = 1;
    for (int k = 0; k < 9; k++) {
        static const int tests[] = { 1, 2, 4, 105, 106, 4, 7, 107, 4 };
        SetSetting("DpTest", tests[k]);
        Pump(40);
        CHECK(Trace("DpT_Done") == (ULONG)tests[k] && Ad->Hdmi.Dp.Live, "DpTest %d: %x", tests[k], Trace("DpT_Done"));
    }
    AdapterStop(0);
    what = "";
}
static void plugOrders(void)
{
    static const int ord[6][3] = { {1,2,3},{1,3,2},{2,1,3},{2,3,1},{3,1,2},{3,2,1} };
    for (int boot = 0; boot < 2; boot++)
        for (int a = 0; a < 6; a++)
            for (int b = 0; b < 6; b++) {
                unsigned on = 1;
                char n[64];
                snprintf(n, 64, "VP%d in %d%d%d out %d%d%d", boot ? 3 : 2, ord[a][0], ord[a][1], ord[a][2], ord[b][0], ord[b][1], ord[b][2]);
                what = n;
                if (!start(boot ? BOOT_DSI_VP3 : BOOT_DSI_VP2, 0, 0, 0)) return;
                CHECK(go(set(1, 0)) == 0, "%s: the panel alone", n);
                for (int k = 0; k < 6; k++) {
                    int o = k < 3 ? ord[a][k] : ord[b][k - 3], in = k < 3, st;
                    plug(o, in);
                    Pump(40);
                    CHECK(Told[child(o)] == in, "%s: output %d told %d", n, o, Told[child(o)]);
                    on = in ? on | 1u << o : on & ~(1u << o);
                    st = go(set(on, 0));
                    CHECK((st == 0) == (boot || on != 15), "%s: %x: %x", n, on, st);
                    if (st) { CHECK(go(set(on & ~(1u << o), 0)) == 0, "%s: three of four", n); }
                }
                AdapterStop(0);
            }
    what = "";
}

static void failing(void)
{
    for (int o = 1; o < 4; o++)
        for (int k = 0; k < 2; k++) {
            TOPO t = own(k ? 15 : 15 & ~(1u << o)), u = own(15);
            ULONG s[4];
            VM_PICTURE p;
            char n[40];
            snprintf(n, 40, "output %d fails, %s", o, k ? "a mode change" : "a new display");
            what = n;
            if (!start(BOOT_DSI_VP3, 1, 1, 1)) return;
            CHECK(go(t) == 0, "%s: before", n);
            u.p[o].w = 1280; u.p[o].h = 720;
            for (int i = 0; i < 4; i++) s[i] = Ad->Hdmi.Out[i].ModeSets;
            if (o == 3) Bd.dpTrainFail = 1; else Bd.phyFail[o - 1] = 1;
            VmBegin(&vm, 1u << (o == 1 ? 0 : o == 2 ? 2 : 1));
            CHECK(go(u) < 0, "%s: the commit did not fail", n);
            VmEnd(&vm);
            for (int i = 1; i < 4; i++)
                if (i != o) CHECK(s[i] == Ad->Hdmi.Out[i].ModeSets && portOf(i, &p) >= 0, "%s: output %d was touched", n, i);
            CHECK(portOf(0, &p) == 3 && p.Win >= 0, "%s: the panel", n);
            CHECK(portOf(o, &p) < 0, "%s: it is on after two failures", n);
            Bd.phyFail[0] = Bd.phyFail[1] = Bd.dpTrainFail = 0;
            CHECK(go(u) == 0, "%s: once it works", n);
            /* fails once, the way back works */
            if (o != 3) {
                Bd.phyFail[o - 1] = 1;
                u.p[o].w = 1920; u.p[o].h = 1080;
                {
                    TOPO w = u;
                    for (int i = 0; i < w.n; i++) w.p[i].tgt = child(w.p[i].tgt);
                    CHECK(Set(&w) < 0, "%s: second failure", n);
                }
                Bd.phyFail[o - 1] = 0;
                CHECK(go(u) == 0, "%s: and after it", n);
            }
            AdapterStop(0);
        }
    what = "";
}

static void limits(void)
{
    TOPO t = set(15, 0);
    what = "limits";
    if (!start(BOOT_DSI_VP3, 0, 0, 0)) return;
    AdapterStop(0);
    if (!start(BOOT_DSI_VP3, 1, 1, 1)) return;
    Bd.edid[0] = Bd.edid[1] = e2160; Bd.dpEdid = e2160;
    AdapterStop(0);
    CHECK(AdapterStart(), "restart");
    for (int i = 0; i < 4; i++) t.p[i].tgt = child(i);
    {
        TOPO u = t;
        /* one alone, two alone: 3840x2160 at 60 */
        u.n = 2;
        CHECK(Offered(&u, 1, 3840, 2160, 60) == 1, "HDMI0 at 4K60 next to the panel");
        u.n = 3; u.p[1].w = 3840; u.p[1].h = 2160; u.p[1].hz = 60;
        CHECK(Offered(&u, 2, 3840, 2160, 60) == 1, "a second 4K60");
        u.p[2].w = 3840; u.p[2].h = 2160; u.p[2].hz = 60;
        u.n = 4;
        CHECK(Offered(&u, 3, 1920, 1080, 60) == -1, "two 4K60 and any third");
        u.p[2].hz = 30;
        CHECK(Offered(&u, 3, 3840, 2160, 60) == 0, "4K60 for the fourth");
        CHECK(Offered(&u, 3, 1920, 1080, 60) == 1, "1080p60 for the fourth");
        u.p[3].w = 1920; u.p[3].h = 1080; u.p[3].hz = 60;
        CHECK(Set(&u) == 0, "4K60, 4K30, 1080p60 and the panel");
        judge("limits");
        /* nothing pinned: supported, since lower modes exist */
        u = t;
        CHECK(Supported(&u) == 1, "four with nothing pinned");
        /* Windows' preferred for all four in turn: it gets there */
        CHECK(Set(&t) == 0, "four at what is preferred");
        judge("preferred");
    }
    AdapterStop(0);
    what = "";
}

static void restart(void)
{
    unsigned first = 0;
    TOPO t = set(15, 0);
    what = "restart";
    if (!start(BOOT_DSI_VP3, 1, 1, 1)) return;
    for (int k = 0; k < 8; k++) {
        t = set(k & 1 ? 14 : 15, k & 2);
        if (k == 5) t = own(6);                 /* source 0 on nothing: dxgkrnl gets another screen */
        CHECK(go(t) == 0, "round %d: %u displays", k, t.n);
        AdapterStop(1);
        CHECK(Trace("Fb_Lost") == 0, "round %d: lost", k);
        if (getenv("KEEP")) printf("  round %d: taken %u held %u reused %u kept %u pages %u live %u\n", k, Trace("Fb_Taken"), Trace("Fb_Held"), Trace("Fb_Reused"), Trace("Fb_Kept"), Trace("Fb_KeptPages"), MmLive());
        judge("stopped");
        if (k == 3) first = MmLive();
        if (k > 3) CHECK(MmLive() <= first + 1, "round %d: %u buffers, %u at round 3", k, MmLive(), first);
        CHECK(AdapterStart() && Ad->Hdmi.Four, "round %d: start", k);
        CHECK(Ad->Hdmi.Sources == 4, "round %d: %u sources", k, Ad->Hdmi.Sources);
        judge("started again");
    }
    CHECK(go(set(15, 0)) == 0, "after the last one");
    AdapterStop(1);
    what = "";
}

static MW_ALLOCATION *pr[4][3];
static UINT W(int s) { return s ? Ad->Hdmi.X[s - 1].Width : Ad->SrcWidth; }
static UINT H(int s) { return s ? Ad->Hdmi.X[s - 1].Height : Ad->SrcHeight; }
static ULONG winOf(int out) { VM_PICTURE p; return portOf(out, &p) >= 0 ? p.Addr : 0; }
static void flips(void)
{
    TOPO t = set(15, 0);
    what = "flips";
    if (!start(BOOT_DSI_VP3, 1, 1, 1)) return;
    CHECK(go(t) == 0, "four on");
    for (int s = 0; s < 4; s++) for (int i = 0; i < 3; i++) { pr[s][i] = Primary(s, W(s), H(s)); CHECK(pr[s][i]->ScanIova, "source %d primary %d has no slot", s, i); }
    for (int i = 0; i < 9; i++)
        for (int s = 0; s < 4; s++) {
            Flip(s, pr[s][i % 3]);
            CHECK(winOf(s) == pr[s][i % 3]->ScanIova, "source %d shows %x", s, winOf(s));
        }
    judge("flips");
    /* each target its own rate: the panel 60, HDMI0 1440p, HDMI1 1080p, DP 1440p */
    memset(VsyncBy, 0, sizeof(VsyncBy));
    RunVsync(5000);
    for (int o = 0; o < 4; o++) CHECK(VsyncBy[child(o)] >= 293 && VsyncBy[child(o)] <= 302, "output %d: %u vsyncs in 5 s", o, VsyncBy[child(o)]);
    for (int s = 0; s < 4; s++) CHECK(VsyncAddr[child(s)] == (0x700000000ull + (pr[s][2] - pr[0][0]) * 0x10000000ull), "source %d: vsync address", s);
    /* a mode change of one: the others flip on */
    {
        TOPO u = t;
        u.p[2].w = 1280; u.p[2].h = 720;
        CHECK(go(u) == 0, "HDMI1 to 720p");
        for (int s = 0; s < 4; s++) if (s != 2) CHECK(winOf(s) == pr[s][2]->ScanIova, "source %d lost its picture", s);
        CHECK(go(t) == 0, "and back");
        CHECK(winOf(2) == pr[2][2]->ScanIova, "HDMI1's primary is shown again");
    }
    /* flips of every source in the middle of one's mode set and of its failure */
    for (int o = 1; o < 4; o++) {
        TOPO u = t;
        ULONG n[4], held = 0;
        u.p[o].w = 1280; u.p[o].h = 720;
        for (int s = 0; s < 4; s++) { racer[s] = pr[s][1]; n[s] = s ? Ad->Hdmi.X[s - 1].ScanFlips : Ad->ScanFlips; }
        raced = 0;
        CHECK(go(u) == 0, "output %d to 720p, flipping", o);
        CHECK(raced > 4, "output %d: nothing flipped", o);
        for (int s = 0; s < 4; s++) {
            ULONG now = (s ? Ad->Hdmi.X[s - 1].ScanFlips : Ad->ScanFlips) - n[s];
            if (s != o) { CHECK(now >= raced / 4 && winOf(s) == pr[s][1]->ScanIova, "output %d set: source %d stood still", o, s); }
            else CHECK(winOf(s) == Ad->Hdmi.X[s - 1].FbPa.LowPart, "output %d: a primary of the old size is shown", o);
        }
        (void)held;
        if (o != 3) { Bd.phyFail[o - 1] = 1; u.p[o].w = 1920; u.p[o].h = 1080;
            { TOPO w = u; for (int i = 0; i < 4; i++) w.p[i].tgt = child(i); if (o == 1) CHECK(Set(&w) < 0, "output %d fails, flipping", o); else (void)w; }
            Bd.phyFail[o - 1] = 0; judge("a failure, flipping"); }
        memset(racer, 0, sizeof(racer));
        CHECK(go(t) == 0, "output %d back", o);
        for (int s = 0; s < 4; s++) { Flip(s, pr[s][2]); CHECK(winOf(s) == pr[s][2]->ScanIova, "source %d after it", s); }
    }
    /* visibility, a source alone */
    for (int s = 0; s < 4; s++) {
        DXGKARG_SETVIDPNSOURCEVISIBILITY v = { s, FALSE };
        MwSetVidPnSourceVisibility(Ad, &v);
        CHECK(winOf(s) != pr[s][2]->ScanIova, "source %d invisible", s);
        for (int o = 0; o < 4; o++) if (o != s) CHECK(winOf(o) == pr[o][2]->ScanIova, "source %d with source %d invisible", o, s);
        v.Visible = TRUE;
        MwSetVidPnSourceVisibility(Ad, &v);
        CHECK(winOf(s) == pr[s][2]->ScanIova, "source %d visible again", s);
    }
    /* rotation: each source its own; the desktop comes turned by DWM */
    t.p[1].rot = 90; t.p[2].rot = 180;
    CHECK(go(t) == 0, "turned");
    CHECK(Ad->RotDeg == 0 && Ad->Hdmi.X[0].RotDeg == 90 && Ad->Hdmi.X[1].RotDeg == 180 && Ad->Hdmi.X[2].RotDeg == 0, "each source's rotation");
    {
        /* one that DWM did not turn is turned by the copy */
        MW_ALLOCATION *a = Primary(1, H(1), W(1));
        ULONG c = Ad->Hdmi.X[0].Copies;
        Flip(1, a);
        RunVsync(100);
        CHECK(Ad->Hdmi.X[0].Copies > c && winOf(1) == Ad->Hdmi.X[0].FbPa.LowPart, "an upright primary on a turned screen");
        Flip(1, pr[1][0]); RunVsync(50);
        CHECK(winOf(1) == pr[1][0]->ScanIova, "back to a turned one");
        Unprimary(a);
    }
    /* scan-out off (the IOMMU lost, or the GPU: software rendering): every
     * source is copied */
    {
        ULONG c[4] = { Ad->FlipCopies, Ad->Hdmi.X[0].Copies, Ad->Hdmi.X[1].Copies, Ad->Hdmi.X[2].Copies };
        MW_ESCAPE_SCANOUT_DATA d = { 0 };
        d.Mode = 0;
        MwScanSet(Ad, &d);
        for (int i = 0; i < 3; i++) { for (int s = 0; s < 4; s++) Flip(s, pr[s][i]); RunVsync(40); }
        CHECK(Ad->FlipCopies > c[0], "source 0 is copied");
        for (int s = 1; s < 4; s++) CHECK(Ad->Hdmi.X[s - 1].Copies > c[s], "source %d is copied", s);
        judge("copies");
        d.Mode = 1;
        MwScanSet(Ad, &d);
        for (int s = 0; s < 4; s++) { Flip(s, pr[s][0]); CHECK(winOf(s) == pr[s][0]->ScanIova, "source %d scanned out again", s); }
    }
    /* D3 and D0 */
    MwScanPower(Ad, FALSE);
    judge("D3");
    for (int s = 0; s < 4; s++) CHECK(winOf(s) == (s ? Ad->Hdmi.X[s - 1].FbPa.LowPart : Ad->Fb.PhysicAddress.LowPart), "source %d in D3", s);
    MwScanPower(Ad, TRUE);
    for (int s = 0; s < 4; s++) { Flip(s, pr[s][1]); CHECK(winOf(s) == pr[s][1]->ScanIova, "source %d after D0", s); }
    /* dwm lets go of a shown one */
    Unprimary(pr[3][1]); pr[3][1] = Primary(3, W(3), H(3));
    CHECK(winOf(3) == Ad->Hdmi.X[2].FbPa.LowPart, "DP after its primary went");
    /* the bugcheck screen, with source 0 on nothing */
    CHECK(go(set(2, 0)) == 0, "HDMI0 alone");
    {
        UINT w, h; D3DDDIFORMAT f; DXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS fl;
        CHECK(MwSystemDisplayEnable(Ad, child(3), &fl, &w, &h, &f) == 0 && w == 2560 && h == 1440, "the bugcheck screen %ux%u", w, h);
    }
    for (int s = 0; s < 4; s++) for (int i = 0; i < 3; i++) Unprimary(pr[s][i]);
    AdapterStop(0);
    what = "";
}

/* Dxgkrnl from a reported 2.3 on switches a source's plane off before it
 * lets go of the primary: at a stop, a mode set, a source made invisible or
 * without an owner (wddm2plan.h, Mw2HasPlaneOffDdi). */
static ULONG fbOf(int s) { return s ? Ad->Hdmi.X[s - 1].FbPa.LowPart : Ad->Fb.PhysicAddress.LowPart; }
static void planeOff(void)
{
    TOPO t = set(15, 0);
    MW_ALLOCATION *a[4], *b[4];
    what = "plane off";
    if (!start(BOOT_DSI_VP3, 1, 1, 1)) return;
    CHECK(go(t) == 0, "four on");
    for (int s = 0; s < 4; s++) { a[s] = Primary(s, W(s), H(s)); b[s] = Primary(s, W(s), H(s)); Flip(s, a[s]); }
    /* a source without its owner: its primary freed, then dwm's flips */
    for (int s = 0; s < 4; s++) {
        CHECK(PlaneOffFlip(s) == 0, "source %d: a status dxgmms2 bugchecks on", s);
        CHECK(winOf(s) == fbOf(s), "source %d still reads %x", s, winOf(s));
        for (int o = 0; o < 4; o++) if (o != s) CHECK(winOf(o) == (o < s ? b : a)[o]->ScanIova, "source %d with source %d's plane off", o, s);
        CHECK(PlaneOffFlip(s) == 0 && winOf(s) == fbOf(s), "source %d twice", s);
        RunVsync(50);
        CHECK(winOf(s) == fbOf(s), "source %d: the vsync put it back", s);
        Unprimary(a[s]);
        Flip(s, b[s]);
        CHECK(winOf(s) == b[s]->ScanIova, "source %d: the next flip", s);
        a[s] = Primary(s, W(s), H(s));
        judge("plane off");
    }
    /* a source made invisible and visible again, no flip in between */
    for (int s = 0; s < 4; s++) {
        DXGKARG_SETVIDPNSOURCEVISIBILITY v = { s, FALSE };
        CHECK(PlaneOffFlip(s) == 0, "source %d", s);
        MwSetVidPnSourceVisibility(Ad, &v);
        CHECK(PlaneOffFlip(s) == 0 && winOf(s) == fbOf(s), "source %d invisible", s);
        v.Visible = TRUE;
        MwSetVidPnSourceVisibility(Ad, &v);
        CHECK(winOf(s) == b[s]->ScanIova, "source %d visible again", s);
    }
    /* a source there is not, no plane, another layer, an enabled plane */
    CHECK(PlaneOffFlip(7) == 0, "a source there is not: a status dxgmms2 bugchecks on");
    {
        DXGK_MULTIPLANE_OVERLAY_PLANE p = { 0 };
        DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY f = { 0 };
        f.VidPnSourceId = 1;
        CHECK(MwSetVidPnSourceAddressWithMultiPlaneOverlay(Ad, &f) == 0 && winOf(1) == b[1]->ScanIova, "no plane");
        f.PlaneCount = 1; f.pPlanes = &p; p.LayerIndex = 1;
        CHECK(MwSetVidPnSourceAddressWithMultiPlaneOverlay(Ad, &f) == 0 && winOf(1) == b[1]->ScanIova, "layer 1");
        p.LayerIndex = 0; p.Enabled = 1; p.hAllocation = a[1];
        CHECK(MwSetVidPnSourceAddressWithMultiPlaneOverlay(Ad, &f) == 0 && winOf(1) == a[1]->ScanIova, "an enabled plane is a flip");
    }
    /* mode set, then the stop of the adapter, 20 times */
    CHECK(PlaneOffFlip(2) == 0 && go(set(7, 0)) == 0, "DP off");
    for (int s = 0; s < 4; s++) { Unprimary(a[s]); Unprimary(b[s]); }
    AdapterStop(0);
    for (int i = 0; i < 20; i++) {
        if (!start(BOOT_DSI_VP3, 1, 1, 1)) return;
        CHECK(go(t) == 0, "start %d", i);
        for (int s = 0; s < 4; s++) { a[s] = Primary(s, W(s), H(s)); Flip(s, a[s]); }
        for (int s = 0; s < 4; s++) { CHECK(PlaneOffFlip(s) == 0 && winOf(s) == fbOf(s), "stop %d source %d", i, s); }
        for (int s = 0; s < 4; s++) Unprimary(a[s]);
        judge("stop with the planes off");
        AdapterStop(i & 1);
        judge("stopped");
    }
    what = "";
}

static void memory(void)
{
    TOPO t = set(15, 0);
    what = "memory";
    HwOnWrite = NULL;
    for (int k = 0; k < 4; k++) {
        ULONG kb[4];
        if (!start(BOOT_DSI_VP3, 1, 1, 1)) return;
        AdapterStop(0);
        Bd.boardMb = k == 0 ? 4096 : 8192;
        Bd.ramMb = k == 1 ? 60 : k == 2 ? 20 : k == 3 ? 5 : 0;
        ForgetKept();
        {
            int ok = AdapterStart();
            for (int o = 0; o < 4; o++) kb[o] = (ULONG)(Ad->Hdmi.Out[o].FbBytes >> 10);
            printf("  %u MB board, %u MB contiguous: %u %u %u KB\n", Bd.boardMb, Bd.ramMb, kb[1], kb[2], kb[3]);
            CHECK(ok, "start");
            for (int i = 0; i < 4; i++) t.p[i].tgt = child(i);
            for (int o = 1; o < 4; o++)
                CHECK(Told[child(o)] == (kb[o] != 0), "%d: output %d told %d with %u KB", k, o, Told[child(o)], kb[o]);
            if (k == 0) CHECK(Set(&t) == 0, "4 GB: four on");
            else CHECK(Set(&(TOPO){ 1, { { 0, child(0) } } }) == 0, "the panel, whatever memory there is");
        }
        AdapterStop(0);
    }
    what = "";
}

static void swap(void)
{
    ULONG n;
    what = "swap";
    if (!start(BOOT_DSI_VP3, 1, 1, 0)) return;
    CHECK(go(set(7, 0)) == 0, "panel and both HDMI");
    n = Ad->Hdmi.Out[2].ModeSets;
    /* another monitor of the same mode while Windows looks away */
    Bd.hpd[1] = 0; hpdPins(); Pump(1); Bd.edid[1] = eOther; Bd.hpd[1] = 1; hpdPins(); Pump(12);
    CHECK(go(set(7, 0)) == 0 && Ad->Hdmi.Out[2].ModeSets == n + 1, "the new monitor got its own mode set");
    /* Duplicate is refused, the sources stay */
    { TOPO d = { 2, { { 0, child(0) }, { 0, child(1) } } }; CHECK(Supported(&d) == 0, "Duplicate"); }
    AdapterStop(0);
    what = "";
}

/* The four display firmware with Displays4 0: the picture stays where the
 * firmware put it, and no port is written. HDMI2 is on VP2 there, so hot
 * plug and mode sets work for it as ever; the others have neither. */
static void mismatch(void)
{
    static const int boots[3] = { BOOT_DSI_VP3, BOOT_F_HDMI0, BOOT_F_HDMI1 };
    for (int k = 0; k < 3; k++) {
        VM_PICTURE p, q;
        int vp = k == 0 ? 3 : k == 1 ? 0 : 2;
        what = "Displays4 0 on the four display firmware";
        if (!start(boots[k], 1, 1, 0)) return;
        AdapterStop(0);
        SetSetting("Displays4", 0);
        CHECK(VmShows(&vm, vp, &p), "it is lit");
        HwLogReset();
        free(Ad); Ad = NULL;
        CHECK(AdapterStart() && !Ad->Hdmi.Four && Ad->Hdmi.Level == (k == 2 ? 3u : 0u), "level %u", Ad->Hdmi.Level);
        CHECK(Set(&(TOPO){ 1, { { 0, 0 } } }) == 0, "the one display");
        Pump(20);
        RunVsync(100);
        for (unsigned i = 0; i < HwLogN; i++) {
            ULONG o = HwLog[i].pa - 0xFDD90000u;
            CHECK(!(o >= 0xC00 && o < 0x1000) && !(o >= 0x28 && o < 0x34) && !(o >= 0x600 && o < 0x700) &&
                  (HwLog[i].pa < 0xFD7C0000u || HwLog[i].pa >= 0xFD7D0000u), "%08x written", HwLog[i].pa);
        }
        CHECK(VmShows(&vm, vp, &q) && q.Win == p.Win && q.HTotal == p.HTotal, "the picture");
        AdapterStop(0);
    }
    what = "";
}

/* DisplayOffSignal. With Displays4 1 it is off, whatever the setting; with
 * Displays4 0 each output of the panel, HDMI and DP goes and comes back
 * alone, on the same framebuffer. */
#define VPCTRL(v) (0xFDD90C00u + 0x100u * (v))
#define STANDBY 0x80000000u
static void signalOff(void)
{
    static const ULONG vp[3] = { 2, 0, 1 };             /* the panel, HDMI, DP */
    TOPO t = { 3, { { 0, 0 }, { 1, 1 }, { 2, 2 } } };

    what = "DisplayOffSignal";
    SetSetting("DisplayOffSignal", 1);
    if (start(BOOT_DSI_VP3, 1, 1, 1)) {
        go(set(15, 0));
        CHECK(!Ad->Hdmi.SigSetting && Trace("Sig_Setting") == 0, "on with Displays4");
        HwLogReset();
        for (int o = 1; o < 4; o++) {
            CHECK(!MwHpdOutputPower(Ad, child(o), FALSE), "output %d taken", o);
            MwHpdSourceVisible(Ad, o);
        }
        CHECK(HwLogN == 0, "%u registers written", HwLogN);
        AdapterStop(0);
    }
    HwOnWrite = NULL; HwOnRead = NULL; HwOnDelay = NULL;
    ForgetKept();
    free(Ad); Ad = NULL;
    memset(&Bd, 0, sizeof(Bd));
    HwReset(BOOT_DSI_VP2);
    Bd.hpd[0] = Bd.dp = 1;
    Bd.edid[0] = Bd.dpEdid = e1440; Bd.edidBlocks[0] = 2;
    hpdPins();
    ClearSettings(); SetSetting("DisplayOffSignal", 1); SetSetting("UsbcDp", 1);
    CHECK(AdapterStart() && Ad->Hdmi.SigSetting && Ad->Hdmi.Sources == 3, "three displays without Displays4");
    CHECK(Set(&t) == 0, "extended");
    for (int o = 1; o < 3; o++) {
        MW_SRC2 *s = &Ad->Hdmi.X[o - 1];
        ULONG fb = s->FbPa.LowPart, other = HwRd(VPCTRL(vp[3 - o])), panel = HwRd(VPCTRL(2)), sets = Ad->Hdmi.Sig[o - 1].Tries;
        CHECK(!(HwRd(VPCTRL(vp[o])) & STANDBY), "child %d is on", o);
        CHECK(MwHpdOutputPower(Ad, o, FALSE), "child %d is ours", o);
        CHECK(Ad->Hdmi.Sig[o - 1].Off && (HwRd(VPCTRL(vp[o])) & STANDBY), "child %d is off", o);
        CHECK(HwRd(VPCTRL(vp[3 - o])) == other && HwRd(VPCTRL(2)) == panel, "child %d: another port written", o);
        CHECK(s->Active && s->Target == (ULONG)o, "child %d keeps its source", o);
        Pump(40);
        CHECK(Ad->Hdmi.Sig[o - 1].Off, "child %d stays off", o);
        CHECK(MwHpdOutputPower(Ad, o, TRUE), "child %d on again", o);
        CHECK(!Ad->Hdmi.Sig[o - 1].Off && sets == 0 && !(HwRd(VPCTRL(vp[o])) & STANDBY), "child %d is on again", o);
        CHECK(s->FbPa.LowPart == fb && HwRd(s->WinMst + 0xFDD90000u) == fb, "child %d on its framebuffer", o);
        CHECK(HwRd(VPCTRL(vp[3 - o])) == other && HwRd(VPCTRL(2)) == panel, "child %d: another port written at the wake", o);
    }
    AdapterStop(1);
    ClearSettings();
}

int main(void)
{
    mon(e1080, &T1080, 1, 0); mon(e1440, &T1440, 2, 0); mon(e2160, &T2160, 3, 1); mon(eOther, &T1080, 9, 0);
    subsets(BOOT_DSI_VP3, "panel on VP3");
    subsets(BOOT_DSI_VP2, "panel on VP2");
    subsets(BOOT_HDMI0, "HDMI1 boot");
    subsets(BOOT_HDMI1, "HDMI2 boot");
    subsets(BOOT_F_HDMI0, "HDMI1 boot, four display firmware");
    subsets(BOOT_F_HDMI1, "HDMI2 boot, four display firmware");
    mismatch();
    quiet(); turned(); plugOrders(); failing(); limits(); restart(); flips(); planeOff(); memory(); swap(); signalOff();
    printf("displays4-host: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
