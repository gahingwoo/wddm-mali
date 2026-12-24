// SPDX-License-Identifier: GPL-2.0
/*
 * A start with the display controller out of reach (vopgate_calc.h): on a
 * board an access to it is an abort or never ends. The pretend board counts
 * every read and write of the VOP2 and its IOMMU instead. The start has to
 * be refused, with the reason, and none may have happened.
 */
#include "host.h"
#include "edid.h"
#include "vopgate_calc.h"

static ULONG vop;                       /* the VOP2's registers and IOMMU */
static unsigned touched, wrote;
static char what[120];

static ULONG onRead(ULONG pa, ULONG v) { if (pa - vop < 0x8000u) touched++; return v; }
static void onWrite(ULONG pa, ULONG v) { if (pa - vop < 0x8000u) touched++; wrote++; }

static void board(int boot, int level)
{
    HwOnRead = NULL; HwOnWrite = NULL;
    ForgetKept();
    if (Ad) { memset(Ad, 0, sizeof(*Ad)); free(Ad); Ad = NULL; }
    memset(&Bd, 0, sizeof(Bd));
    HwReset(boot);
    vop = boot == BOOT_R76_DSI ? 0x27D00000u : 0xFDD90000u;
    ClearSettings();
    if (level >= 0) SetSetting("HdmiHpd", level);
}

static void refused(int boot, int level, ULONG pa, ULONG set, ULONG clear, unsigned why)
{
    board(boot, level);
    HwPut(pa, (HwRd(pa) | set) & ~clear);
    touched = wrote = 0;
    HwOnRead = onRead; HwOnWrite = onWrite;
    CHECK(AdapterStart() == 0, "%s: started", what);
    CHECK(Trace("VopReach") == why, "%s: reason %x, not %u", what, Trace("VopReach"), why);
    CHECK(touched == 0 && wrote == 0, "%s: %u accesses to the display, %u writes", what, touched, wrote);
    HwOnRead = NULL; HwOnWrite = NULL;
}

static void chip(const char *name, int boot, const MW_VOP_GATE *g)
{
    for (int level = -1; level < 4; level++) {
        snprintf(what, sizeof(what), "%s, HdmiHpd %d, no power", name, level);
        refused(boot, level, g->PmuPa + g->PowerOff, 0, g->PowerMask, MW_VOP_POWER_OFF);
        for (unsigned b = 0; b < 32; b++) {
            snprintf(what, sizeof(what), "%s, HdmiHpd %d, idle, gate or reset bit %u", name, level, b);
            if (g->IdleMask & (1u << b)) refused(boot, level, g->PmuPa + g->IdleOff, 1u << b, 0, MW_VOP_BUS_IDLE);
            if (g->GateMask & (1u << b)) refused(boot, level, g->CruPa + g->GateOff, 1u << b, 0, MW_VOP_CLOCK_OFF);
            if (g->RstMask & (1u << b)) refused(boot, level, g->CruPa + g->RstOff, 1u << b, 0, MW_VOP_IN_RESET);
        }
        /* With everything there it starts, and does look at the display; the
         * other bits of the same words do not matter. */
        snprintf(what, sizeof(what), "%s, HdmiHpd %d, all on", name, level);
        board(boot, level);
        HwPut(g->CruPa + g->GateOff, ~g->GateMask);
        HwPut(g->CruPa + g->RstOff, ~g->RstMask);
        touched = 0;
        HwOnRead = onRead;
        CHECK(AdapterStart() == 1 && Trace("VopReach") == MW_VOP_REACHABLE, "%s: refused (%x)", what, Trace("VopReach"));
        CHECK(touched != 0, "%s: the test does not see the display's registers", what);
        AdapterStop(0);
        HwOnRead = NULL;
    }
    /* VopCheck 0: starts whatever the check says. */
    snprintf(what, sizeof(what), "%s, VopCheck 0", name);
    board(boot, -1);
    SetSetting("VopCheck", 0);
    HwPut(g->PmuPa + g->PowerOff, HwRd(g->PmuPa + g->PowerOff) & ~g->PowerMask);
    CHECK(AdapterStart() == 1 && Trace("VopReach") == MW_VOP_POWER_OFF, "%s: refused all the same", what);
    AdapterStop(0);
    ClearSettings();
}

int main(void)
{
    chip("RK3588 HDMI", BOOT_HDMI0, &MwVopGate3588);
    chip("RK3588 panel", BOOT_DSI_VP2, &MwVopGate3588);
    chip("RK3576 panel", BOOT_R76_DSI, &MwVopGate3576);
    printf("start: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
