/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Can the display controller be touched? Read before the first access to
 * the VOP2 or its IOMMU at a start (display.c VopReach): with its power
 * domain off, its bus interface idle, a bus clock gated or a reset held an
 * access is an abort, or never ends and takes the whole SoC with it.
 *
 * Only the PMU and the CRU are read, which always answer. Nothing is
 * written: the firmware has the display on, or this driver stays away.
 *
 * Sources, mainline Linux:
 *   pm-domains.c     RK3588_PD_VOP: repair status bit 16 (0x290), idle bits
 *                    13 and 14 (0x120); RK3576_PD_VOP: repair status bit 11
 *                    (0x570)
 *   clk-rk3588.c     GATE_CON52: aclk_vop_root 0, hclk_vop_root 2,
 *                    hclk_vop 8, aclk_vop 9; clk-rk3576.c the same bits of
 *                    GATE_CON61
 *   rst-rk3588.c     SOFTRST_CON52: SRST_A_VOP_BIU 4, SRST_H_VOP_BIU 6,
 *                    SRST_H_VOP 8, SRST_A_VOP 9; rst-rk3576.c the same bits
 *                    of SOFTRST_CON61
 * The RK3576's idle bits are not used: mainline lists two for PD_VOP that
 * its sub-domains share, and which of them says what is not documented.
 */
#pragma once

typedef struct _MW_VOP_GATE {
    unsigned PmuPa, PowerOff, PowerMask;    /* powered: every bit set */
    unsigned IdleOff, IdleMask;             /* 0: not read; reachable: every bit clear */
    unsigned CruPa, GateOff, GateMask;      /* running: every bit clear */
    unsigned RstOff, RstMask;               /* out of reset: every bit clear */
} MW_VOP_GATE;

static const MW_VOP_GATE MwVopGate3588 = { 0xFD8D8000u, 0x290u, 1u << 16, 0x120u, 3u << 13,
                                           0xFD7C0000u, 0x800u + 52 * 4, 0x305u, 0xA00u + 52 * 4, 0x350u };
static const MW_VOP_GATE MwVopGate3576 = { 0x27380000u, 0x570u, 1u << 11, 0, 0,
                                           0x27200000u, 0x800u + 61 * 4, 0x305u, 0xA00u + 61 * 4, 0x350u };

#define MW_VOP_REACHABLE    0u
#define MW_VOP_NO_MAP       1u      /* the PMU or the CRU could not be mapped: not known */
#define MW_VOP_POWER_OFF    2u
#define MW_VOP_BUS_IDLE     3u
#define MW_VOP_CLOCK_OFF    4u
#define MW_VOP_IN_RESET     5u

static __inline unsigned MwVopGateWhy(const MW_VOP_GATE *G, unsigned Power, unsigned Idle, unsigned Gate, unsigned Rst)
{
    if ((Power & G->PowerMask) != G->PowerMask)
        return MW_VOP_POWER_OFF;
    if (Idle & G->IdleMask)
        return MW_VOP_BUS_IDLE;
    if (Gate & G->GateMask)
        return MW_VOP_CLOCK_OFF;
    if (Rst & G->RstMask)
        return MW_VOP_IN_RESET;
    return MW_VOP_REACHABLE;
}
