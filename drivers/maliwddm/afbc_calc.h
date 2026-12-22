/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Compressed scan-out (AfbcScanOut, docs/SCANOUT.md), the arithmetic: how
 * large an AFBC primary is, which Cluster window can show it on the RK3588,
 * and the register values. No register is touched here. Plain C with no WDK
 * header, for tests/afbc-host.
 *
 * Sources:
 *   mainline Linux rockchip_drm_vop2.c  vop2_plane_atomic_update (what a
 *                            Cluster window with AFBC is written),
 *                            vop2_afbc_transform_offset, vop2_scale_factor,
 *                            rk3588_vop2_power_domain_enable_all, vop2_enable
 *                            (auto gating)
 *   mainline Linux rockchip_vop2_reg.c  rk3588_vop_win_data (bases, layer
 *                            ids, AXI bus and read ids),
 *                            rk3568_vop_cluster_regs (the fields),
 *                            format_modifiers_afbc, vop2_setup_cluster_alpha
 *   Mesa pan_mod.c           pan_mod_afbc_init_slice_layout
 *   Mesa pan_afbc.h          pan_afbc_header_align (128 bytes from v6 on),
 *                            pan_afbc_renderblock_size (rows in 16s)
 */
#pragma once
#include "vop2x_calc.h"

/* ---- the buffer ---- */

typedef struct _MW_AFBC_LAYOUT {
    mwh_u32 HeaderStride;       /* bytes of headers in a row of superblocks */
    mwh_u32 HeaderBytes;
    mwh_u32 BodyOffset;
    mwh_u32 Bytes;              /* all of it: headers, then sparse payloads */
    mwh_u32 Pitch;              /* what a linear picture as wide would have */
} MW_AFBC_LAYOUT;

/* 32 bits a pixel, sparse, one level, headers not tiled, superblocks of
 * BlockW x BlockH: 16 x 16 (RK3566, RK3588) or 32 x 8 (RK3576). 0 for a
 * size this does not do. */
MW_HC_INLINE int MwAfbcLayout(unsigned W, unsigned H, unsigned BlockW, unsigned BlockH, MW_AFBC_LAYOUT *L)
{
    mwh_u32 aw, ah;

    if (!((BlockW == 16 && BlockH == 16) || (BlockW == 32 && BlockH == 8)))
        return 0;
    if (W < BlockW || H < 16 || W > 8192 || H > 8192)
        return 0;
    aw = (W + BlockW - 1) & ~(BlockW - 1);
    ah = (H + 15) & ~15u;
    L->HeaderStride = aw / BlockW * 16;
    L->HeaderBytes = L->HeaderStride * (ah / BlockH);
    L->BodyOffset = (L->HeaderBytes + 127) & ~127u;
    L->Bytes = L->BodyOffset + aw * ah * 4;
    L->Pitch = aw * 4;
    return 1;
}

/* A primary the RK3588 can show compressed: 16 x 16 blocks, a width of
 * whole blocks (the KMD's size checks compare the pitch with the
 * framebuffer's), one Cluster window (4096 wide), no more than the port. */
MW_HC_INLINE int MwAfbcSizeOk(unsigned W, unsigned H, unsigned Pitch, MW_AFBC_LAYOUT *L)
{
    return (W & 15) == 0 && W <= 4096 && H <= 2304 && MwAfbcLayout(W, H, 16, 16, L) && L->Pitch == Pitch;
}

/* Room for the AFBC form of any primary whose linear form is at most Bytes
 * and that MwAfbcSizeOk takes: headers are 1/64 of the body, the height is
 * rounded up by 15 rows of 4096 pixels at most, the headers to 128. */
MW_HC_INLINE mwh_u32 MwAfbcBound(mwh_u32 Bytes)
{
    mwh_u32 body = Bytes + 15u * 4096u * 4u;

    return body + body / 64 + 256;
}

/* ---- the window ----
 *
 * edk2-rk3588 gives VP2 four layers, bottom first: Cluster2, Cluster3,
 * Esmart2 (the firmware's window), Esmart3 (OVL_PORT_SEL 0xA5A47738,
 * OVL_LAYER_SEL 0x76543210), and switches every VOP2 power domain on. So a
 * Cluster window is already on the port, under the window that shows the
 * desktop today. Nothing of the overlay moves: a compressed primary goes in
 * the Cluster window with the Esmart off, anything else in the Esmart,
 * which covers the Cluster. */

#define MW_AFBC_OK              0u
#define MW_AFBC_NO_PORT         1u      /* the Esmart is not on a port's layers */
#define MW_AFBC_NO_CLUSTER      2u      /* no Cluster window of the port under it */
#define MW_AFBC_PD_OFF          3u      /* that Cluster's power domain is off */

#define R88A_CLUSTER(n)         (0x1000u + (n) * 0x200u)
/* From R88A_CLUSTER(n) (RK3568_CLUSTER_WIN_*, RK3568_CLUSTER_CTRL). */
#define R88A_CTRL0              0x00u
#define R88A_CTRL1              0x04u
#define R88A_CTRL2              0x08u
#define R88A_YRGB_MST           0x10u
#define R88A_VIR                0x18u
#define R88A_ACT_INFO           0x20u
#define R88A_DSP_INFO           0x24u
#define R88A_DSP_ST             0x28u
#define R88A_SCL_FACTOR         0x30u
#define R88A_TRANSFORM_OFFSET   0x3Cu
#define R88A_AFBC_OUTPUT_CTRL   0x50u
#define R88A_AFBC_ROTATE_MODE   0x54u
#define R88A_AFBC_HDR_PTR       0x58u
#define R88A_AFBC_VIR_WIDTH     0x5Cu
#define R88A_AFBC_PIC_SIZE      0x60u
#define R88A_AFBC_PIC_OFFSET    0x64u
#define R88A_AFBC_DSP_OFFSET    0x68u
#define R88A_AFBC_CTRL          0x6Cu
#define R88A_CLUSTER_CTRL       0x100u

#define R88A_CLUSTER_MIX(n)     (0x610u + (n) * 0x10u)  /* RK3568_CLUSTER0_MIX_SRC_COLOR_CTRL */
#define R88A_LAYER_MIX(l)       (MW_R88_MIX0 + ((l) - 1) * 0x10u)
#define R88A_AUTO_GATING        0x008u                  /* RK3568_SYS_AUTO_GATING_CTRL, bit 31 */

/* The Cluster window under Esmart Esm: its number, and the layers of both
 * (0 the bottom of all ports). */
MW_HC_INLINE unsigned MwAfbcPlace(mwh_u32 PortSel, mwh_u32 LayerSel, mwh_u32 PdCtrl, unsigned Esm,
                                  unsigned *Cluster, unsigned *LayerC, unsigned *LayerE)
{
    static const mwh_u8 clusterOf[8] = { 0, 1, 0xFF, 0xFF, 2, 3, 0xFF, 0xFF };  /* by layer_sel_id */
    unsigned vp, first = 0, last, l, le = 8, off = 0;

    if (Esm > 3)
        return MW_AFBC_NO_PORT;
    vp = (PortSel >> R88H_PORT_SEL_ESMART_SHIFT(Esm)) & 3;
    for (unsigned p = 0; p < vp; p++) {
        unsigned mux = (PortSel >> (4 * p)) & 0xF;
        if (mux < 8 && mux + 1 > first)
            first = mux + 1;
    }
    last = (PortSel >> (4 * vp)) & 0xF;
    if (last > 7)
        return MW_AFBC_NO_PORT;
    for (l = first; l <= last; l++)
        if (((LayerSel >> (4 * l)) & 0xF) == MwR88EsmartLayerId(Esm))
            le = l;
    if (le == 8)
        return MW_AFBC_NO_PORT;
    for (l = first; l < le; l++) {
        unsigned id = (LayerSel >> (4 * l)) & 0xF, c = id < 8 ? clusterOf[id] : 0xFF;
        if (c == 0xFF || ((PortSel >> (16 + 2 * c)) & 3) != vp)
            continue;
        /* VOP2_PD_CLUSTERn, 1 off; Cluster0's is the parent of the others. */
        if (PdCtrl & (1u << c | 1u)) {
            off = 1;
            continue;
        }
        *Cluster = c;
        *LayerC = l;
        *LayerE = le;
        return MW_AFBC_OK;
    }
    return off ? MW_AFBC_PD_OFF : MW_AFBC_NO_CLUSTER;
}

/* What Cluster window C reads now, for the registers of which only some
 * fields are ours. */
typedef struct _MW_AFBC_NOW {
    mwh_u32 Ctrl1, Ctrl2, OutputCtrl, ClusterCtrl;
} MW_AFBC_NOW;

/* The window on a W x H AFBC picture (16 x 16, YTR, sparse, ARGB8888 with
 * blue first) at Addr: unscaled, at the origin, one window of the Cluster.
 * vop2_plane_atomic_update for this case, register by register. */
#define MW_AFBC_WIN_WRITES      18u
MW_HC_INLINE unsigned MwAfbcWinWrites(unsigned C, unsigned W, unsigned H, mwh_u32 Addr, const MW_AFBC_NOW *Now,
                                      MW_REGW *Out)
{
    static const mwh_u8 bus[4] = { 0, 0, 1, 1 };
    static const mwh_u8 yrid[4] = { 2, 6, 2, 6 };
    static const mwh_u8 uvrid[4] = { 3, 7, 3, 7 };
    mwh_u32 b = R88A_CLUSTER(C & 3), size = ((mwh_u32)H - 1) << 16 | (((mwh_u32)W - 1) & 0xFFFF);
    unsigned n = 0;

    C &= 3;
    /* No scaling: the modes 15:12 and the GT2, GT4 pre-scale 29:28 off. */
    Out[n].Off = b + R88A_CTRL1;            Out[n++].Val = Now->Ctrl1 & ~(0xFu << 12 | 3u << 28);
    Out[n].Off = b + R88A_CTRL2;
    Out[n++].Val = (Now->Ctrl2 & ~(0xFu | 0xFu << 5)) | yrid[C] | (mwh_u32)uvrid[C] << 5;
    Out[n].Off = b + R88A_SCL_FACTOR;       Out[n++].Val = 0;
    /* The gating disable bit (RK3588 and later; the RK3568's is the enable). */
    Out[n].Off = b + R88A_AFBC_OUTPUT_CTRL; Out[n++].Val = Now->OutputCtrl | 1u << 4;
    Out[n].Off = b + R88A_AFBC_ROTATE_MODE; Out[n++].Val = 0;
    Out[n].Off = b + R88A_TRANSFORM_OFFSET; Out[n++].Val = 0;
    Out[n].Off = b + R88A_AFBC_HDR_PTR;     Out[n++].Val = Addr;
    /* Superblocks across in the high half, bytes of headers a row below. */
    Out[n].Off = b + R88A_AFBC_VIR_WIDTH;   Out[n++].Val = (mwh_u32)((W + 15) / 16) << 16 | (W + 15) / 16 * 16;
    Out[n].Off = b + R88A_AFBC_PIC_SIZE;    Out[n++].Val = size;
    Out[n].Off = b + R88A_AFBC_PIC_OFFSET;  Out[n++].Val = 0;
    Out[n].Off = b + R88A_AFBC_DSP_OFFSET;  Out[n++].Val = 0;
    /* Format 6:2 = ARGB8888 (5) with the colour transform (0x10), half
     * block mode 7 (every mode but 90 and 270 degrees), split 8 off. */
    Out[n].Off = b + R88A_AFBC_CTRL;        Out[n++].Val = (5u | 0x10u) << 2 | 1u << 7;
    Out[n].Off = b + R88A_YRGB_MST;         Out[n++].Val = Addr;
    Out[n].Off = b + R88A_ACT_INFO;         Out[n++].Val = size;
    Out[n].Off = b + R88A_DSP_INFO;         Out[n++].Val = size;
    Out[n].Off = b + R88A_DSP_ST;           Out[n++].Val = 0;
    Out[n].Off = b + R88A_CTRL0;            Out[n++].Val = 1;       /* WIN0_EN, format 5:1 = ARGB8888 */
    /* Enable 0, AFBC 1, line buffer mode 7:4 = one 4096 window, bus 13. */
    Out[n].Off = b + R88A_CLUSTER_CTRL;
    Out[n++].Val = (Now->ClusterCtrl & ~(0xFu << 4 | 1u << 13)) | 3u | (mwh_u32)bus[C] << 13;
    return n;
}

/* The next compressed frame. */
#define MW_AFBC_FLIP_WRITES     2u
MW_HC_INLINE unsigned MwAfbcFlipWrites(unsigned C, mwh_u32 Addr, MW_REGW *Out)
{
    Out[0].Off = R88A_CLUSTER(C & 3) + R88A_AFBC_HDR_PTR;  Out[0].Val = Addr;
    Out[1].Off = R88A_CLUSTER(C & 3) + R88A_YRGB_MST;      Out[1].Val = Addr;
    return MW_AFBC_FLIP_WRITES;
}

/* The window off again. */
#define MW_AFBC_OFF_WRITES      2u
MW_HC_INLINE unsigned MwAfbcOffWrites(unsigned C, const MW_AFBC_NOW *Now, MW_REGW *Out)
{
    Out[0].Off = R88A_CLUSTER(C & 3) + R88A_CTRL0;         Out[0].Val = 0;
    Out[1].Off = R88A_CLUSTER(C & 3) + R88A_CLUSTER_CTRL;  Out[1].Val = Now->ClusterCtrl & ~3u;
    return MW_AFBC_OFF_WRITES;
}

/* The mixer inside a Cluster with only its window 0 on
 * (vop2_setup_cluster_alpha: window 1 is an all zero source on top). */
MW_HC_INLINE MW_VOP_ALPHA MwAfbcClusterAlpha(void)
{
    MW_VOP_ALPHA a = MwVopAlpha(0, 0, 0);

    a.SrcColor &= ~(0xFFu << 16);       /* the source's global alpha: 0 */
    return a;
}
