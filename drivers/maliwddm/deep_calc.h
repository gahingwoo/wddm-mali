/* SPDX-License-Identifier: GPL-2.0 */
/*
 * 10-bit output (Hdmi10Bit, docs/HDR10.md), the arithmetic: what the sink
 * takes, which modes go out at 10 bits a component, the TMDS rate that
 * needs, and the values the PHY, the GRF, the port and the window get. No
 * register is touched here. Plain C with no WDK header, for
 * tests/deep-host.
 *
 * Sources (mainline Linux):
 *   drm_edid.c               drm_parse_hdmi_deep_color_info: the HDMI
 *                            VSDB's DC_30bit; drm_parse_hdr_metadata_block:
 *                            the HDR static metadata block's EOTFs
 *   drm_hdmi_helper.c        drm_hdmi_compute_mode_clock: TMDS character
 *                            rate = pixel clock * bpc / 8, VIC 1 always 8 bpc
 *   drm_hdmi_state_helper.c  hdmi_compute_format_bpc: the highest depth the
 *                            sink lists whose rate it takes, else 8;
 *                            sink_supports_format_bpc
 *   phy-rockchip-samsung-hdptx.c   PLL_PCG_CLK_SEL = (bpc - 8) / 2: the
 *                            pixel clock output is the TMDS rate * 8 / bpc
 *   dw_hdmi_qp-rockchip.c    RK3576_10BPC in VO0_GRF_SOC_CON8 11:8,
 *                            RK3588_10BPC in VO1_GRF_CON3/CON6 7:4
 *   rockchip_drm_vop2.c      vop2_convert_format, vop2_win_rb_swap,
 *                            vop2_dither_setup, rockchip_vop2_mod_supported
 *                            ("10bpc formats on 3588 are AFBC-only")
 *   rockchip_vop2_reg.c      formats_rk3576_esmart has the 2101010 formats,
 *                            formats_esmart (RK3588) does not;
 *                            rk3576_vop_smart_regs: FORMAT 5:1, RB_SWAP 14
 */
#pragma once

#include "hdmi_calc.h"

/* Hdmi10Bit. Any other value is 0. */
#define MW_DEEP_OFF             0u
#define MW_DEEP_ON              1u      /* 10-bit HDMI, and 10-bit primaries where the SoC scans them out */
#define MW_DEEP_WIRE            2u      /* 10-bit HDMI only */

MW_HC_INLINE mwh_u32 MwDeepSetting(mwh_u32 Setting)
{
    return Setting <= MW_DEEP_WIRE ? Setting : MW_DEEP_OFF;
}

/* ---- the sink ---- */

typedef struct _MW_DEEP_SINK {
    mwh_u8 Rgb30;               /* the HDMI VSDB's DC_30bit: 10 bpc RGB */
    mwh_u8 Eotf;                /* HDR static metadata block, EOTFs: bit 0 SDR, 1 HDR gamma, 2 PQ, 3 HLG */
    mwh_u8 HdrMeta;             /* its descriptor types: bit 0 static metadata type 1 */
    mwh_u8 Bt2020;              /* colorimetry block, bits 7:5: BT2020 RGB, YCC, cYCC as 4, 2, 1 */
} MW_DEEP_SINK;

MW_HC_INLINE void MwDeepSink(const mwh_u8 *E, mwh_u32 Len, MW_DEEP_SINK *S)
{
    S->Rgb30 = S->Eotf = S->HdrMeta = S->Bt2020 = 0;
    if (E == 0)
        return;
    for (mwh_u32 b = 1; (b + 1) * 128 <= Len && b <= 4; b++) {
        const mwh_u8 *x = E + b * 128;
        mwh_u32 end = x[2];

        if (x[0] != 0x02 || x[1] < 3 || end > 127)
            continue;
        for (mwh_u32 off = 4; off < end;) {
            const mwh_u8 *d = x + off;
            mwh_u32 len = 1u + (d[0] & 0x1F), tag = d[0] >> 5;

            if (off + len > end)
                break;
            /* The VSDB's payload is 6 bytes or more when it has the byte. */
            if (tag == 3 && len >= 7 && d[1] == 0x03 && d[2] == 0x0C && d[3] == 0x00 && (d[6] & 0x10))
                S->Rgb30 = 1;
            if (tag == 7 && len >= 4 && d[1] == 0x06) {
                S->Eotf = (mwh_u8)(d[2] & 0x0F);
                S->HdrMeta = (mwh_u8)(d[3] & 0x01);
            }
            if (tag == 7 && len >= 3 && d[1] == 0x05)
                S->Bt2020 = (mwh_u8)(d[2] >> 5);
            off += len;
        }
    }
}

/* Edid_Deep: Rgb30 | Eotf << 4 | HdrMeta << 8 | Bt2020 << 12. */
MW_HC_INLINE mwh_u32 MwDeepSinkWord(const MW_DEEP_SINK *S)
{
    return (mwh_u32)S->Rgb30 | (mwh_u32)S->Eotf << 4 | (mwh_u32)S->HdrMeta << 8 | (mwh_u32)S->Bt2020 << 12;
}

/* The highest TMDS character rate (kHz) this sink takes at 10 bpc RGB, 0
 * when it takes none: the limit its 8-bit modes have (MwEdidLimitsHf), so
 * above 340 MHz only with scrambling and an HF block that allows it. */
MW_HC_INLINE mwh_u32 MwDeepMaxKhz(const mwh_u8 *E, mwh_u32 Len, mwh_u32 Setting, int Hf)
{
    MW_DEEP_SINK s;
    MW_EDID_LIMITS l;

    if (MwDeepSetting(Setting) == MW_DEEP_OFF || E == 0 || Len < 256)
        return 0;
    MwDeepSink(E, Len, &s);
    if (!s.Rgb30)
        return 0;
    MwEdidLimitsHf(E, Len, &l, Hf);
    return l.MaxClock;
}

/* ---- the rate and the depth of a mode ---- */

/* The TMDS bit rate a lane carries, in kbps (character rate * 10): what
 * the PHY's PLL is set to. At 8 bpc the pixel clock * 10, as ever. */
MW_HC_INLINE mwh_u32 MwDeepBitRate(mwh_u32 ClockKhz, mwh_u32 Bpc)
{
    return (mwh_u32)(((unsigned long long)ClockKhz * 10u * Bpc + 4u) / 8u);
}

/* The TMDS character rate in kHz. */
MW_HC_INLINE mwh_u32 MwDeepTmdsKhz(mwh_u32 ClockKhz, mwh_u32 Bpc)
{
    return (MwDeepBitRate(ClockKhz, Bpc) + 5u) / 10u;
}

/* The depth a mode goes out at: 10 where the sink takes 10 bpc RGB
 * (MaxKhz, MwDeepMaxKhz), the rate fits the sink and 600 MHz, and the PHY
 * makes it; else 8. A firmware timing (Fw) is never programmed: 8. */
MW_HC_INLINE mwh_u32 MwDeepBpc(const MW_TIMING *T, mwh_u32 MaxKhz)
{
    mwh_u32 rate = MwDeepBitRate(T->Clock, 10);

    if (MaxKhz == 0 || T->Fw || T->Clock == 0 || T->Clock > MW_HDMI_MAX_CLOCK_KHZ)
        return 8;
    if (T->Vic == 1 || MwCeaVic(T) == 1)        /* CTA-861-G 5.4: 640x480 is always 8 */
        return 8;
    /* In kbps, so that nothing over the limit rounds down to it. */
    if (rate > MaxKhz * 10u || rate > MW_HDMI_MAX_CLOCK_KHZ * 10u || !MwHdptxCanDo(rate))
        return 8;
    return 10;
}

/* Is a 10-bit source mode of W x H offered on this HDMI output: some
 * timing of that size goes out at 10 bits; with Only >= 0 (the target's
 * timing is pinned) that timing itself. */
MW_HC_INLINE int MwDeepOffer(const MW_TIMING *M, mwh_u32 N, int Only, mwh_u32 W, mwh_u32 H, mwh_u32 MaxKhz)
{
    for (mwh_u32 i = 0; i < N; i++) {
        if (Only >= 0 && (mwh_u32)Only != i)
            continue;
        if (M[i].HDisplay == W && M[i].VDisplay == H && MwDeepBpc(&M[i], MaxKhz) == 10)
            return 1;
    }
    return 0;
}

/* ---- register values ---- */

/* CMN_REG(0086) 3:1, PLL_PCG_CLK_SEL, in place. */
MW_HC_INLINE mwh_u32 MwDeepPcgSel(mwh_u32 Bpc)
{
    return ((Bpc - 8) >> 1) << 1;
}

/* The colour format (RGB, 0) and depth (10BPC, 6) for a write with mask
 * 0xFF at the field pair's shift: VO1_GRF_CON3/CON6 7:0 on the RK3588,
 * VO0_GRF_SOC_CON8 11:4 on the RK3576. */
MW_HC_INLINE mwh_u32 MwDeepGrf(mwh_u32 Bpc)
{
    return Bpc == 10 ? 0x60u : 0u;
}

#define MW_DSP_PRE_DITHER_DOWN  (1u << 16)      /* RK3568_VP_DSP_CTRL__PRE_DITHER_DOWN_EN: 10 to 8 bits */
#define MW_DSP_DITHER_DOWN      (1u << 17)      /* RK3568_VP_DSP_CTRL__DITHER_DOWN_EN */

/* VP_DSP_CTRL (OUT_MODE AAAA, which carries 10 bits) for the depth on the
 * wire. 10: no dithering, whatever the firmware's value had. 8: as it
 * was; with 10-bit primaries possible, dithered down to 8. */
MW_HC_INLINE mwh_u32 MwDeepDspCtrl(mwh_u32 Ctrl, mwh_u32 Bpc, int Primaries)
{
    if (Bpc == 10)
        return Ctrl & ~(MW_DSP_PRE_DITHER_DOWN | MW_DSP_DITHER_DOWN);
    return Primaries ? Ctrl | MW_DSP_PRE_DITHER_DOWN : Ctrl;
}

/* An RK3576 Esmart window's REGION0_CTRL, enabled. 8 bits: ARGB8888, 1,
 * as MwEsmartEnable has it. 10 bits: VOP2_FMT_XRGB101010 (3) in 5:1, and
 * RB_SWAP (14), since DXGI_FORMAT_R10G10B10A2 has red in the low bits
 * (DRM_FORMAT_ABGR2101010). */
MW_HC_INLINE mwh_u32 MwDeepWinCtrl(int Ten)
{
    return Ten ? 1u | 3u << 1 | 1u << 14 : 1u;
}

/* ---- a 10-bit primary in an 8-bit framebuffer (the CPU copy) ---- */

/* R10G10B10A2 (red in 9:0) as A8R8G8B8, opaque. */
MW_HC_INLINE mwh_u32 MwDeepTo8(mwh_u32 P)
{
    return 0xFF000000u | ((P >> 2) & 0xFF) << 16 | ((P >> 12) & 0xFF) << 8 | ((P >> 22) & 0xFF);
}

MW_HC_INLINE void MwDeepRow(mwh_u32 *Dst, const mwh_u32 *Src, mwh_u32 N)
{
    for (mwh_u32 i = 0; i < N; i++)
        Dst[i] = MwDeepTo8(Src[i]);
}
