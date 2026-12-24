/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * hdmiport_calc.h - Displays4: hot plug of one HDMI port, as a decision on
 * plain values. Plain C, no WDK: hdmiport.c uses it, tests/four-host checks
 * it.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 */
#pragma once

typedef struct _MW_PLUG {
    unsigned char Level;        /* the last level read */
    unsigned char Told;         /* what Windows was told */
    unsigned char Blip;         /* told connected, and the level went away since the EDID was read */
    unsigned Edges, Changes;
    unsigned long long LastEdge;        /* 100 ns */
} MW_PLUG;

#define MW_PLUG_NONE    0u
#define MW_PLUG_OUT     1u      /* the monitor is gone: tell Windows */
#define MW_PLUG_IN      2u      /* there is one: read its EDID, then tell Windows */
#define MW_PLUG_CHECK   3u      /* gone and back within the debounce: is it still the same one */

/* One look at the port. Pulse: the level went away and came back between
 * two looks (the latched interrupt). The answer stays the same until
 * MwPlugDone says it was dealt with. */
static __inline unsigned MwPlugStep(MW_PLUG *P, int Level, int Pulse, unsigned long long Now, unsigned DebounceMs)
{
    unsigned char l = Level ? 1 : 0;

    if (l != P->Level || Pulse) {
        P->Level = l;
        P->LastEdge = Now;
        P->Edges++;
        if (P->Told)
            P->Blip = 1;
        return MW_PLUG_NONE;
    }
    if (Now - P->LastEdge < (unsigned long long)DebounceMs * 10000u)
        return MW_PLUG_NONE;
    if (l != P->Told)
        return l ? MW_PLUG_IN : MW_PLUG_OUT;
    return P->Told && P->Blip ? MW_PLUG_CHECK : MW_PLUG_NONE;
}

static __inline void MwPlugDone(MW_PLUG *P, int Told)
{
    if (P->Told != (Told ? 1 : 0))
        P->Changes++;
    P->Told = Told ? 1 : 0;
    P->Blip = 0;
}

/* SYS_GRF SOC_CON2 and SOC_STATUS1 (dw_hdmi_qp-rockchip.c): each port's
 * hot plug interrupt, HPD_INT_MSK bits 13 and 15, HPD_INT_CLR bits 12 and
 * 14, OHPD_INT bits 17 and 25. Hiword-masked. */
#define MW_HPD_OHPD(p)  ((p) ? (1u << 25) : (1u << 17))
#define MW_HPD_MASK(p)  ((0x10001u << 13) << ((p) ? 2 : 0))
/* cleared and masked in one write */
#define MW_HPD_QUIET(p) ((0x30003u << 12) << ((p) ? 2 : 0))
/* dw_hdmi_qp_rk3588_unmask_hpd: cleared and unmasked in one write */
#define MW_HPD_ARM(p)   (((3u << 28) | (1u << 12)) << ((p) ? 2 : 0))
