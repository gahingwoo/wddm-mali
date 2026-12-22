// SPDX-License-Identifier: GPL-2.0
/*
 * drivers/maliwddm/afbc_calc.h (compressed scan-out, docs/SCANOUT.md):
 *
 *  - the modifier the UMD is told is the DRM encoding of 16 x 16, YTR,
 *    sparse;
 *  - the buffer's size against Mesa's own steps, written out again here,
 *    and the room a scan-out slot gets for it at every source mode;
 *  - the Cluster window on the TaishanPi 4M's overlay as the firmware
 *    leaves it, after HdmiExtend's change, and where there is none;
 *  - every register of the window against the values mainline's
 *    vop2_plane_atomic_update comes to, worked out by hand;
 *  - off undoes on.
 */
#include <stdio.h>
#include <string.h>
#include "../../drivers/maliwddm/afbc_calc.h"
#include "../../include/maliwddm_abi.h"

static int fails, checks;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        checks++;                                                              \
        if (!(cond)) {                                                         \
            fails++;                                                           \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
        }                                                                      \
    } while (0)

/* The 4M's overlay (edk2-rk3588 Vop2Dxe, VpsConfigModeID 1). */
#define FW_PORT_SEL     0xA5A47738u
#define FW_LAYER_SEL    0x76543210u

static void test_modifier(void)
{
    /* drm_fourcc.h: vendor ARM 0x08 in 63:56, type AFBC 0 in 55:52,
     * BLOCK_SIZE_16x16 1, YTR 1 << 4, SPARSE 1 << 6 */
    CHECK(MW_AFBC_MODIFIER == (0x08ull << 56 | 0ull << 52 | 1 | 1 << 4 | 1 << 6), "modifier");
}

/* pan_mod_afbc_init_slice_layout for one level without tiled headers. */
static unsigned long long mesa_bytes(unsigned w, unsigned h, unsigned bw, unsigned bh)
{
    unsigned rh = bh < 16 ? 16 : bh;            /* pan_afbc_renderblock_size */
    unsigned aw = (w + bw - 1) / bw * bw, ah = (h + rh - 1) / rh * rh;
    unsigned long long stride_sb = aw / bw, hdr = stride_sb * (ah / bh) * 16;
    unsigned long long body = (hdr + 127) / 128 * 128;
    return body + stride_sb * (ah / bh) * bw * bh * 4;
}

static void test_layout(void)
{
    static const unsigned m[][2] = { {800, 1280}, {1024, 768}, {1280, 720}, {1920, 1080}, {1920, 1200},
                                     {2560, 1440}, {2560, 1600}, {3840, 2160}, {4096, 2160}, {4096, 2304} };
    MW_AFBC_LAYOUT l;

    for (unsigned i = 0; i < sizeof(m) / sizeof(m[0]); i++) {
        unsigned w = m[i][0], h = m[i][1];
        CHECK(MwAfbcLayout(w, h, 16, 16, &l) && l.Bytes == mesa_bytes(w, h, 16, 16), "%ux%u 16x16", w, h);
        CHECK(l.Pitch == w * 4 && MwAfbcSizeOk(w, h, w * 4, &l), "%ux%u ok", w, h);
        CHECK(l.Bytes >= w * h * 4 && l.Bytes <= MwAfbcBound(w * h * 4), "%ux%u bound %u > %u", w, h, l.Bytes,
              MwAfbcBound(w * h * 4));
        CHECK(MwAfbcLayout(w, h, 32, 8, &l) && l.Bytes == mesa_bytes(w, h, 32, 8), "%ux%u 32x8", w, h);
    }
    /* 1080p by hand: 120 x 68 blocks, 130560 bytes of headers (already a
     * multiple of 128), 1920 x 1088 x 4 of body; more than the 8 MB slot
     * its linear form has. */
    CHECK(MwAfbcLayout(1920, 1080, 16, 16, &l) && l.HeaderStride == 1920 && l.HeaderBytes == 130560 &&
              l.BodyOffset == 130560 && l.Bytes == 8486400 && l.Bytes > 0x800000,
          "1080p %u %u %u", l.HeaderBytes, l.BodyOffset, l.Bytes);
    CHECK(!MwAfbcSizeOk(1366, 768, 1376 * 4, &l), "1366 is not whole blocks");
    CHECK(!MwAfbcSizeOk(1920, 1080, 1920 * 4 + 64, &l), "another pitch");
    CHECK(!MwAfbcSizeOk(5120, 1440, 5120 * 4, &l), "wider than a Cluster window");
    CHECK(!MwAfbcSizeOk(3840, 2400, 3840 * 4, &l), "higher than the port");
    CHECK(!MwAfbcSizeOk(0, 0, 0, &l) && !MwAfbcSizeOk(1920, 8, 7680, &l), "nothing");
    CHECK(!MwAfbcLayout(1920, 1080, 64, 4, &l), "64x4 is not done");
    CHECK(!MwAfbcSizeOk(0xFFFFFFF0u, 1080, 0xFFFFFFC0u, &l), "a caller's nonsense");
}

static void test_place(void)
{
    unsigned c = 9, lc = 9, le = 9;
    mwh_u32 ps, ls;
    unsigned win;

    CHECK(MwAfbcPlace(FW_PORT_SEL, FW_LAYER_SEL, 0, 2, &c, &lc, &le) == MW_AFBC_OK && c == 2 && lc == 4 && le == 6,
          "4M: Cluster%u layer %u under layer %u", c, lc, le);
    /* HdmiExtend takes an Esmart of VP1's for VP0: VP2 is as it was. */
    CHECK(MwR88DualMix(FW_PORT_SEL, FW_LAYER_SEL, 2, &win, &ps, &ls) == MW_R88_DUAL_OK, "dual mix");
    CHECK(MwAfbcPlace(ps, ls, 0, 2, &c, &lc, &le) == MW_AFBC_OK && c == 2 && lc == 4 && le == 6, "4M, HdmiExtend");
    /* HDMI's Esmart on VP0 is alone there. */
    CHECK(MwAfbcPlace(ps, ls, 0, win, &c, &lc, &le) == MW_AFBC_NO_CLUSTER, "VP0");
    /* Power domains: Cluster2's off leaves Cluster3; the parent's, none. */
    CHECK(MwAfbcPlace(FW_PORT_SEL, FW_LAYER_SEL, 1u << 2, 2, &c, &lc, &le) == MW_AFBC_OK && c == 3 && lc == 5, "PD 2");
    CHECK(MwAfbcPlace(FW_PORT_SEL, FW_LAYER_SEL, 1u, 2, &c, &lc, &le) == MW_AFBC_PD_OFF, "PD 0");
    CHECK(MwAfbcPlace(FW_PORT_SEL, FW_LAYER_SEL, 0xFu, 2, &c, &lc, &le) == MW_AFBC_PD_OFF, "PD all");
    /* The Esmart below both Clusters: they would cover it. Between them. */
    CHECK(MwAfbcPlace(FW_PORT_SEL, 0x75463210u, 0, 2, &c, &lc, &le) == MW_AFBC_NO_CLUSTER, "below both");
    CHECK(MwAfbcPlace(FW_PORT_SEL, 0x75643210u, 0, 2, &c, &lc, &le) == MW_AFBC_OK && c == 2 && lc == 4 && le == 5,
          "between them");
    CHECK(MwAfbcPlace(FW_PORT_SEL, 0x75543216u, 0, 2, &c, &lc, &le) == MW_AFBC_NO_PORT, "not on its port's layers");
    CHECK(MwAfbcPlace((FW_PORT_SEL & ~0xF00u) | 0x800u, FW_LAYER_SEL, 0, 2, &c, &lc, &le) == MW_AFBC_NO_PORT,
          "a port with no layers");
    CHECK(MwAfbcPlace(FW_PORT_SEL, FW_LAYER_SEL, 0, 4, &c, &lc, &le) == MW_AFBC_NO_PORT, "no Esmart");
}

static mwh_u32 reg[0x2000 / 4];

static void put(const MW_REGW *w, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        CHECK((w[i].Off & 3) == 0 && w[i].Off < sizeof(reg), "offset %x", w[i].Off);
        reg[(w[i].Off & 0x1FFC) / 4] = w[i].Val;
    }
}

#define REG(o) reg[(o) / 4]

static void test_window(void)
{
    MW_AFBC_NOW now = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFEFu, 0xFFFFFFFFu };
    MW_AFBC_NOW rst = { 0, 0, 0, 0 };
    MW_REGW w[MW_AFBC_WIN_WRITES];
    unsigned n;

    /* Cluster2 of the 4M, 2560x1440 at IO address 0x20000000. */
    n = MwAfbcWinWrites(2, 2560, 1440, 0x20000000u, &rst, w);
    CHECK(n == MW_AFBC_WIN_WRITES, "%u writes", n);
    memset(reg, 0xEE, sizeof(reg));
    put(w, n);
    CHECK(REG(0x1400) == 0x00000001u, "CTRL0 %08x", REG(0x1400));
    CHECK(REG(0x1404) == 0, "CTRL1 %08x", REG(0x1404));
    CHECK(REG(0x1408) == 0x00000062u, "CTRL2 %08x", REG(0x1408));              /* ids 2 and 3 */
    CHECK(REG(0x1410) == 0x20000000u, "YRGB_MST");
    CHECK(REG(0x1420) == 0x059F09FFu, "ACT_INFO %08x", REG(0x1420));
    CHECK(REG(0x1424) == 0x059F09FFu, "DSP_INFO");
    CHECK(REG(0x1428) == 0, "DSP_ST");
    CHECK(REG(0x1430) == 0, "SCL_FACTOR");
    CHECK(REG(0x143C) == 0, "TRANSFORM_OFFSET");
    CHECK(REG(0x1450) == 0x10, "OUTPUT_CTRL");
    CHECK(REG(0x1454) == 0, "ROTATE_MODE");
    CHECK(REG(0x1458) == 0x20000000u, "HDR_PTR");
    CHECK(REG(0x145C) == 0x00A00A00u, "VIR_WIDTH %08x", REG(0x145C));          /* 160 blocks, 2560 bytes */
    CHECK(REG(0x1460) == 0x059F09FFu, "PIC_SIZE");
    CHECK(REG(0x1464) == 0 && REG(0x1468) == 0, "offsets");
    CHECK(REG(0x146C) == 0x000000D4u, "AFBCD_CTRL %08x", REG(0x146C));
    CHECK(REG(0x1500) == 0x00002003u, "CLUSTER_CTRL %08x", REG(0x1500));       /* on, AFBC, AXI1 */
    CHECK(REG(0x1418) == 0xEEEEEEEEu, "VIR is not written (mainline does not for AFBC)");

    /* The fields that are not ours stay, the others go to their values. */
    memset(reg, 0, sizeof(reg));
    put(w, MwAfbcWinWrites(0, 1920, 1080, 0x10000000u, &now, w));
    CHECK(REG(0x1004) == 0xCFFF0FFFu, "CTRL1 keeps %08x", REG(0x1004));
    CHECK(REG(0x1008) == 0xFFFFFE72u, "CTRL2 keeps %08x", REG(0x1008));
    CHECK(REG(0x1050) == 0xFFFFFFFFu, "OUTPUT_CTRL keeps %08x", REG(0x1050));
    CHECK(REG(0x1100) == 0xFFFFDF0Fu, "CLUSTER_CTRL keeps %08x", REG(0x1100));
    CHECK(REG(0x105C) == 0x00780780u, "1080p VIR_WIDTH %08x", REG(0x105C));
    CHECK(REG(0x1060) == 0x0437077Fu, "1080p: the picture, not the 1088 rows stored");

    /* A flip is both addresses; off is the window and the Cluster. */
    CHECK(MwAfbcFlipWrites(2, 0x21000000u, w) == 2 && w[0].Off == 0x1458 && w[1].Off == 0x1410 &&
              w[0].Val == 0x21000000u && w[1].Val == 0x21000000u, "flip");
    CHECK(MwAfbcOffWrites(2, &rst, w) == 2 && w[0].Off == 0x1400 && w[0].Val == 0 && w[1].Off == 0x1500 &&
              w[1].Val == 0, "off");
    CHECK(MwAfbcOffWrites(1, &now, w) == 2 && w[1].Off == 0x1300 && w[1].Val == 0xFFFFFFFCu, "off keeps the rest");
}

static void test_mix(void)
{
    MW_VOP_ALPHA a = MwAfbcClusterAlpha();

    /* vop2_setup_cluster_alpha, one window: source global alpha 0, not
     * premultiplied; destination global 0xFF, its pixel alpha passed on. */
    CHECK(a.SrcColor == 0x000001A1u && a.DstColor == 0x00FF0061u && a.SrcAlpha == 0x20u && a.DstAlpha == 0x74u,
          "cluster mix %08x %08x %08x %08x", a.SrcColor, a.DstColor, a.SrcAlpha, a.DstAlpha);
    CHECK(R88A_CLUSTER_MIX(2) == 0x630u, "Cluster2's mix");
    CHECK(R88A_LAYER_MIX(5) == 0x690u && R88A_LAYER_MIX(6) == 0x6A0u, "layers 5 and 6");
    /* None of them reaches the HDR mix at 0x6C0. */
    CHECK(R88A_LAYER_MIX(7) + 12 < R88H_HDR0_SRC_COLOR_CTRL, "past the mixers");
}

int main(void)
{
    test_modifier();
    test_layout();
    test_place();
    test_window();
    test_mix();
    printf("afbc-host: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
