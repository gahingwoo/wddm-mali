/* SPDX-License-Identifier: GPL-2.0 */
/* The pretend TaishanPi 4M with its displays, every register state judged by
 * tests/four-model: for test.c and dup.c. */
#pragma once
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
static TOPO set(unsigned on, int perm)
{
    TOPO t = { 0 };
    ULONG s = 0;
    for (int k = 0; k < 4; k++) { int o = perm ? 3 - k : k; if (on & (1u << o)) { t.p[t.n].src = s++; t.p[t.n++].tgt = o; } }
    return t;
}

/* The same with source n for output n, so that one more or less moves no other. */
static TOPO own(unsigned on) { TOPO t = set(on, 0); for (int i = 0; i < t.n; i++) t.p[i].src = t.p[i].tgt; return t; }
