/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Compressed scan-out on the RK3576, the first step: which Cluster window
 * can take the primary of the video port in use. The RK3576 counterpart of
 * MwAfbcPlace (afbc_calc.h). No register is touched here. Plain C with no
 * WDK header, for tests/afbc76-host. afbc.c only reads with it (Afbc76Probe).
 *
 * Every offset and field is from mainline Linux (linux-next), read only:
 *   rockchip_drm_vop2.h:460   RK3576_OVL_LAYER_SEL(vp) 0x604 + vp * 0x100,
 *                             one register a port
 *   rockchip_drm_vop2.h:750   RK3568_OVL_LAYER_SEL__LAYER: 4 bits a layer,
 *                             layer 0 (zpos 0, the bottom) in bits 3:0
 *   rockchip_vop2_reg.c:2389  rk3576_vop2_setup_layer_mixer starts from
 *                             0xffff: four layers, 0xf a layer that is off
 *   rockchip_vop2_reg.c:852   rk3576_vop_win_data: bases, possible_vp_mask
 *                             and layer_sel_id by port (lines 856 to 943)
 *   rockchip_vop2_reg.c:435   VOP2_WIN_VP_SEL of a Cluster: bits 1:0 of
 *                             RK3576_CLUSTER_PORT_SEL_IMD
 *   rockchip_drm_vop2.h:567   RK3576_CLUSTER_PORT_SEL_IMD 0x1F4 from the
 *                             Cluster's base
 *   rockchip_vop2_reg.c:809   VP0 and VP1 can use Cluster0/1, VP2 Esmarts
 *                             only
 *
 * Not here, because Linux does not say: the power domains. Linux names the
 * register (rockchip_drm_vop2.h:413 RK3576_SYS_CLUSTER_PD_CTRL_IMD 0x030)
 * and never reads or writes it, and gives no field of it, so this file
 * takes no power-domain value and cannot answer "the Cluster's power domain
 * is off". The caller has to settle that another way before it writes a
 * Cluster window.
 */
#pragma once
#include "vop2x_calc.h"

#define MW_AFBC76_OK            0u
#define MW_AFBC76_NO_PORT       1u      /* the Esmart is not on a layer of the port */
#define MW_AFBC76_NO_CLUSTER    2u      /* no Cluster window of the port under it */
#define MW_AFBC76_NO_VP         3u      /* the port has no Cluster window at all (VP2) */

#define R76A_CLUSTER(n)         (0x1000u + (n) * 0x200u)    /* rockchip_vop2_reg.c:856, 873 */
#define R76A_CLUSTER_PORT_SEL   0x1F4u                      /* from R76A_CLUSTER(n), bits 1:0 the port */
#define R76A_OVL_LAYER_SEL(vp)  (0x604u + (vp) * 0x100u)
#define R76A_CLUSTER_PD_CTRL    0x030u                      /* the offset only: no field of it is known */
#define R76A_LAYERS             4u
#define R76A_LAYER_OFF          0xFu

/* layer_sel_id of Esmart Esm on port Vp, 0xF where the port cannot have it
 * (rockchip_vop2_reg.c:895, 911, 927, 943). */
MW_HC_INLINE unsigned MwAfbc76EsmartLayerId(unsigned Vp, unsigned Esm)
{
    static const mwh_u8 id[3][4] = {
        { 2, 0xF, 3, 0xF },
        { 0xF, 2, 0xF, 3 },
        { 0, 1, 2, 3 },
    };

    return Vp < 3 && Esm < 4 ? id[Vp][Esm] : 0xFu;
}

/* The Cluster window under Esmart Esm on port Vp: its number, and the layers
 * of both (0 the bottom of the port). LayerSel is RK3576_OVL_LAYER_SEL(Vp);
 * PortSel0 and PortSel1 are RK3576_CLUSTER_PORT_SEL_IMD of Cluster0 and
 * Cluster1. On VP0 and VP1 the layer_sel_id of Cluster n is n
 * (rockchip_vop2_reg.c:861, 878). Nothing of the overlay moves, as on the
 * RK3588: a Cluster that is not already on a layer under the Esmart is not
 * taken. */
MW_HC_INLINE unsigned MwAfbc76Place(unsigned Vp, mwh_u32 LayerSel, mwh_u32 PortSel0, mwh_u32 PortSel1, unsigned Esm,
                                    unsigned *Cluster, unsigned *LayerC, unsigned *LayerE)
{
    unsigned eid = MwAfbc76EsmartLayerId(Vp, Esm), l, le = R76A_LAYERS;

    if (eid == 0xFu)
        return MW_AFBC76_NO_PORT;
    for (l = 0; l < R76A_LAYERS; l++)
        if (((LayerSel >> (4 * l)) & 0xF) == eid)
            le = l;
    if (le == R76A_LAYERS)
        return MW_AFBC76_NO_PORT;
    if (Vp > 1)
        return MW_AFBC76_NO_VP;
    for (l = 0; l < le; l++) {
        unsigned id = (LayerSel >> (4 * l)) & 0xF;

        if (id > 1 || ((id ? PortSel1 : PortSel0) & 3) != Vp)
            continue;
        *Cluster = id;
        *LayerC = l;
        *LayerE = le;
        return MW_AFBC76_OK;
    }
    return MW_AFBC76_NO_CLUSTER;
}
