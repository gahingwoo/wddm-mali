/* SPDX-License-Identifier: GPL-2.0 */
/* The pretend board as today's firmware leaves it with any set of outputs
 * lit on VP2, judged by tests/four-model: for late.c and starts.c. */
#pragma once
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
static int dpThere;                     /* a monitor on USB-C the firmware did not light */
static int tspi4m, usbcpd;
static ULONG ramMb;                     /* contiguous memory there is, 0 plenty */

static void onWrite(ULONG pa, ULONG v)
{
    if (pa >= 0xFDD90000u && pa < 0xFDD97E00u) vopWrites++;
    VmWrPa(&vm, pa, v);
    for (int p = 0; p < 2; p++)
        if (pa == (p ? 0xFD5E4000u : 0xFD5E0000u) && (v & (1u << 23)))
            vm.PhyKhz[p] = (v & (1u << 7)) ? Trace(!Ad->Hdmi.Four ? "Mset_Clock" : p ? "H1_Mset_Clock" : "H0_Mset_Clock") : 0;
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
    else if (lit == F_DP0)                      /* else GPLL / 8 */
        VmWrPa(&vm, 0xFD7C0000u + 0x300 + 112 * 4, 0x1FFFu << 16 | 7);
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
    Bd.edid[0] = e1440; Bd.edid[1] = e1080; Bd.edidBlocks[0] = Bd.edidBlocks[1] = 2; Bd.dp = (lit & F_DP0) != 0 || dpThere;
    Bd.ramMb = ramMb;
    Bd.tspi4m = tspi4m; Bd.usbcpd = usbcpd;
    pins(mon);
    vm.Issues = 0;
    HwOnWrite = onWrite; HwOnRead = onRead; HwOnDelay = onDelay;
    vopWrites = 0;
    return AdapterStart();
}
