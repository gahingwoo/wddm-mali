// SPDX-License-Identifier: GPL-2.0
/*
 * drivers/maliwddm/deep_calc.h (Hdmi10Bit):
 *
 *  - the sink's 10-bit and HDR words from the EDID of a real monitor (AOC
 *    Q27B3S2: DC_30, HDR10, BT.2020, 600 MHz with SCDC) and from that EDID
 *    with one thing taken away at a time;
 *  - the depth each mode gets, against drm_hdmi_compute_mode_clock's rates
 *    (pixel clock * 10 / 8) and the sink's and HDMI 2.0's limits;
 *  - that the PHY's PLL settings at the 10-bit rate give the VOP2 the
 *    mode's own pixel clock, by the formula mainline reads the PLL back
 *    with (rk_hdptx_phy_clk_calc_rate_from_pll_cfg), for every mode;
 *  - which sizes get a 10-bit source mode; the register words; the copy
 *    of a 10-bit primary into an 8-bit framebuffer.
 */
#include <stdio.h>
#include <string.h>
#include "../../drivers/maliwddm/deep_calc.h"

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

/* The monitor on the test boards, as read over DDC (tests/hdmi-host). */
static const unsigned char aoc_q27b3s2[256] = {
    0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x05, 0xe3, 0x03, 0x27, 0x04, 0x2c, 0x00, 0x00,
    0x02, 0x22, 0x01, 0x03, 0x80, 0x3c, 0x22, 0x78, 0x2e, 0x99, 0x65, 0xac, 0x4f, 0x49, 0xa6, 0x27,
    0x0f, 0x50, 0x54, 0xbf, 0xef, 0x00, 0xd1, 0xc0, 0xb3, 0x00, 0x95, 0x00, 0x81, 0x80, 0x81, 0xc0,
    0x31, 0x68, 0x45, 0x68, 0x61, 0x68, 0x6a, 0x5e, 0x00, 0xa0, 0xa0, 0xa0, 0x29, 0x50, 0x30, 0x20,
    0x35, 0x00, 0x55, 0x50, 0x21, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0xff, 0x00, 0x31, 0x41, 0x51,
    0x51, 0x31, 0x48, 0x41, 0x30, 0x31, 0x31, 0x32, 0x36, 0x38, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x51,
    0x32, 0x37, 0x42, 0x33, 0x53, 0x32, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfd,
    0x00, 0x30, 0x64, 0x1e, 0x96, 0x3c, 0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x01, 0x4f,
    0x02, 0x03, 0x3c, 0xf1, 0x4b, 0x10, 0x1f, 0x05, 0x14, 0x04, 0x13, 0x03, 0x12, 0x02, 0x11, 0x01,
    0x23, 0x09, 0x07, 0x07, 0x83, 0x01, 0x00, 0x00, 0x67, 0x03, 0x0c, 0x00, 0x10, 0x00, 0x38, 0x44,
    0x67, 0xd8, 0x5d, 0xc4, 0x01, 0x78, 0x80, 0x00, 0xe3, 0x05, 0xe3, 0x01, 0xe6, 0x06, 0x07, 0x01,
    0x62, 0x62, 0x00, 0x68, 0x1a, 0x00, 0x00, 0x01, 0x01, 0x30, 0x64, 0xe6, 0x76, 0x9b, 0x00, 0x78,
    0xa0, 0xa0, 0x2d, 0x50, 0x30, 0x20, 0x35, 0x00, 0x55, 0x50, 0x21, 0x00, 0x00, 0x1e, 0x05, 0x76,
    0x00, 0xa0, 0xa0, 0xa0, 0x29, 0x50, 0x30, 0x20, 0x98, 0x04, 0x55, 0x50, 0x21, 0x00, 0x00, 0x1a,
    0xf0, 0x3c, 0x00, 0xd0, 0x51, 0xa0, 0x35, 0x50, 0x60, 0x88, 0x3a, 0x00, 0x55, 0x50, 0x21, 0x00,
    0x00, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x9b,
};

#define VSDB_DC     (128 + 30)          /* the HDMI VSDB's deep colour byte: 0x38, DC_36 DC_30 Y444 */

static MW_TIMING cea(unsigned vic)
{
    MW_TIMING t = { 0 };
    for (unsigned i = 0; i < sizeof(MwCeaModes) / sizeof(MwCeaModes[0]); i++)
        if (MwCeaModes[i].Vic == vic)
            MwCeaTiming(&MwCeaModes[i], &t);
    CHECK(t.Clock != 0, "VIC %u in the table", vic);
    return t;
}

static void test_sink(void)
{
    unsigned char e[256];
    MW_DEEP_SINK s;

    MwDeepSink(aoc_q27b3s2, 256, &s);
    CHECK(s.Rgb30 == 1 && s.Eotf == 7 && s.HdrMeta == 1 && s.Bt2020 == 7, "AOC: %u %u %u %u", s.Rgb30, s.Eotf,
          s.HdrMeta, s.Bt2020);
    CHECK(MwDeepSinkWord(&s) == 0x7171, "Edid_Deep 0x%x", MwDeepSinkWord(&s));
    CHECK(MwDeepMaxKhz(aoc_q27b3s2, 256, 1, 1) == 600000, "with scrambling 600 MHz");
    CHECK(MwDeepMaxKhz(aoc_q27b3s2, 256, 1, 0) == 340000, "without it 340 MHz");
    CHECK(MwDeepMaxKhz(aoc_q27b3s2, 256, 2, 1) == 600000, "wire only: the same");
    /* Off, a value that is none of ours, no EDID, no extension. */
    CHECK(MwDeepMaxKhz(aoc_q27b3s2, 256, 0, 1) == 0, "off");
    CHECK(MwDeepMaxKhz(aoc_q27b3s2, 256, 3, 1) == 0 && MwDeepSetting(3) == 0 && MwDeepSetting(~0u) == 0, "3 is off");
    CHECK(MwDeepMaxKhz(0, 0, 1, 1) == 0 && MwDeepMaxKhz(aoc_q27b3s2, 128, 1, 1) == 0, "no EDID, base block only");

    memcpy(e, aoc_q27b3s2, 256);
    CHECK(e[VSDB_DC] == 0x38, "the byte the test changes, 0x%02x", e[VSDB_DC]);
    e[VSDB_DC] = 0x20;                  /* DC_36 without DC_30 */
    MwDeepSink(e, 256, &s);
    CHECK(s.Rgb30 == 0 && MwDeepMaxKhz(e, 256, 1, 1) == 0, "no DC_30: 8 bits only");
    e[VSDB_DC] = 0x10;
    CHECK(MwDeepMaxKhz(e, 256, 1, 1) == 600000, "DC_30 alone is enough");
    /* An extension whose data blocks run past its end is not read past it. */
    memcpy(e, aoc_q27b3s2, 256);
    e[128 + 2] = 127;
    memset(e + 128 + 4, 0x7F, 123);
    MwDeepSink(e, 256, &s);
    CHECK(s.Rgb30 == 0, "garbage gives nothing");
}

static void test_depth(void)
{
    static const struct { unsigned Vic, Max, Bpc, Tmds; } c[] = {
        { 16, 340000, 10, 185625 },     /* 1080p60 */
        { 63, 340000, 8, 371250 },      /* 1080p120: 371.25 MHz needs scrambling */
        { 63, 600000, 10, 371250 },
        { 95, 340000, 8, 371250 },      /* 4K30 likewise */
        { 95, 600000, 10, 371250 },
        { 97, 600000, 8, 742500 },      /* 4K60: above HDMI 2.0's TMDS */
        { 96, 600000, 8, 742500 },
        { 4, 340000, 10, 92813 },       /* 720p60, 92812.5 kHz */
        { 1, 600000, 8, 31469 },        /* 640x480: always 8 (CTA-861-G 5.4) */
        { 2, 340000, 10, 33750 },
        { 16, 185625, 10, 185625 },     /* exactly the sink's limit */
        { 16, 185000, 8, 185625 },
        { 16, 0, 8, 185625 },           /* no 10-bit sink */
    };
    MW_TIMING t;

    for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        t = cea(c[i].Vic);
        CHECK(MwDeepBpc(&t, c[i].Max) == c[i].Bpc, "VIC %u, %u kHz: %u bpc", c[i].Vic, c[i].Max, MwDeepBpc(&t, c[i].Max));
        CHECK(MwDeepTmdsKhz(t.Clock, 10) == c[i].Tmds, "VIC %u: %u kHz at 10 bpc", c[i].Vic, MwDeepTmdsKhz(t.Clock, 10));
        CHECK(MwDeepTmdsKhz(t.Clock, 8) == t.Clock && MwDeepBitRate(t.Clock, 8) == t.Clock * 10, "8 bpc: the pixel clock");
    }
    t = cea(16);
    t.Fw = 1;
    CHECK(MwDeepBpc(&t, 600000) == 8, "the firmware's timing is never set at 10");
    /* 640x480 from a detailed timing, without its VIC. */
    t = cea(1);
    t.Vic = 0;
    CHECK(MwDeepBpc(&t, 600000) == 8, "640x480 by its timing");
    /* 480 MHz * 1.25 is 600 MHz; one step more is not. */
    t = cea(97);
    t.Clock = 480000;
    CHECK(MwDeepBpc(&t, 600000) == 10, "600 MHz to the kHz");
    t.Clock = 480001;
    CHECK(MwDeepBpc(&t, 600000) == 8, "just above it");
    /* The HDMI scrambling threshold is the rate on the wire. */
    CHECK(MwDeepBitRate(272000, 10) == MW_HDMI_TMDS14_MAX_KHZ * 10 && MwDeepBitRate(272001, 10) > MW_HDMI_TMDS14_MAX_KHZ * 10,
          "340 MHz");
}

/* The pixel clock (kHz) the PLL gives the VOP2: mainline's
 * rk_hdptx_phy_clk_calc_rate_from_pll_cfg, in floating point. */
static double pixel_khz(const MW_ROPLL *c, unsigned bpc)
{
    double fout = 24000.0 * c->Mdiv, sdm;

    if (c->SdmEn) {
        sdm = 24000.0 * c->SdcDeno * c->Mdiv * c->SdmNum /
              (16.0 * c->SdmDeno * (c->SdcDeno * (c->SdcN + 3.0) - c->SdcNum));
        fout = c->SdmNumSign ? fout - sdm : fout + sdm;
    }
    return fout * 2 * 8 / ((c->Sdiv + 1.0) * 10 * bpc);
}

static void check_pll(const MW_TIMING *t, unsigned bpc)
{
    MW_ROPLL c;
    double f;

    CHECK(MwRopllFor(MwDeepBitRate(t->Clock, bpc), &c), "%u kHz at %u bpc has PLL settings", t->Clock, bpc);
    f = pixel_khz(&c, bpc);
    CHECK(f > t->Clock * 0.9995 && f < t->Clock * 1.0005, "%u kHz at %u bpc: the PLL gives %.1f", t->Clock, bpc, f);
}

static void test_pll(void)
{
    MW_TIMING m[64];
    mwh_u32 n, ten = 0;

    n = MwHdmiModesHf(aoc_q27b3s2, 256, 3840 * 2160, m, 64, 1);
    for (mwh_u32 i = 0; i < n; i++) {
        unsigned bpc = MwDeepBpc(&m[i], 600000);
        check_pll(&m[i], 8);
        if (bpc == 10) {
            check_pll(&m[i], 10);
            ten++;
        }
    }
    CHECK(ten + 4 >= n && ten > 10, "most of the AOC's %u modes at 10 bits (%u)", n, ten);
    for (unsigned i = 0; i < sizeof(MwCeaModes) / sizeof(MwCeaModes[0]); i++) {
        MwCeaTiming(&MwCeaModes[i], &m[0]);
        if (MwDeepBpc(&m[0], 600000) == 10)
            check_pll(&m[0], 10);
        m[0].Clock = (mwh_u32)(m[0].Clock * 1000ull / 1001);     /* 59.94 and 23.976 Hz */
        if (MwDeepBpc(&m[0], 600000) == 10)
            check_pll(&m[0], 10);
    }
    for (unsigned i = 0; i < sizeof(MwDmtModes) / sizeof(MwDmtModes[0]); i++) {
        MwDmtTiming(&MwDmtModes[i], &m[0]);
        if (MwDeepBpc(&m[0], 600000) == 10)
            check_pll(&m[0], 10);
    }
}

static void test_offer(void)
{
    MW_TIMING m[4];

    m[0] = cea(97);     /* 3840x2160 60: 8 bits */
    m[1] = cea(95);     /* 3840x2160 30: 10 with 600 MHz */
    m[2] = cea(16);     /* 1920x1080 60: 10 */
    m[3] = cea(1);      /* 640x480: 8 */
    CHECK(MwDeepOffer(m, 4, -1, 3840, 2160, 600000), "4K: its 30 Hz timing carries 10 bits");
    CHECK(!MwDeepOffer(m, 4, 0, 3840, 2160, 600000), "4K with 60 Hz pinned: no");
    CHECK(MwDeepOffer(m, 4, 1, 3840, 2160, 600000), "4K with 30 Hz pinned: yes");
    CHECK(!MwDeepOffer(m, 4, -1, 3840, 2160, 340000), "4K without scrambling: no");
    CHECK(MwDeepOffer(m, 4, -1, 1920, 1080, 340000), "1080p");
    CHECK(!MwDeepOffer(m, 4, 2, 3840, 2160, 600000), "a pinned timing of another size");
    CHECK(!MwDeepOffer(m, 4, -1, 640, 480, 600000), "640x480");
    CHECK(!MwDeepOffer(m, 4, -1, 1920, 1080, 0) && !MwDeepOffer(m, 0, -1, 1920, 1080, 600000), "none");
}

static void test_words(void)
{
    MW_VP_REGS r;
    MW_TIMING t = cea(16);
    mwh_u32 row[3] = { 0x3FFu, 0x3FFu << 10, 0x3FFu << 20 }, out[3];

    CHECK(MwDeepPcgSel(8) == 0 && MwDeepPcgSel(10) == 2, "PLL_PCG_CLK_SEL in 3:1");
    CHECK(MwDeepGrf(8) == 0 && MwDeepGrf(10) == 0x60 && MwDeepGrf(10) << 4 == 0x600, "10BPC: CON3 7:4, SOC_CON8 11:8");
    /* 8 bits with the setting off or wire-only: the port's word untouched. */
    MwVpRegs(&t, 0, &r);
    CHECK(MwDeepDspCtrl(r.DspCtrl, 8, 0) == r.DspCtrl && MwDeepDspCtrl(0x3000F, 8, 0) == 0x3000F, "unchanged");
    CHECK(MwDeepDspCtrl(r.DspCtrl, 8, 1) == (r.DspCtrl | 0x10000), "8 on the wire, 10 in memory: dithered");
    CHECK(MwDeepDspCtrl(0x3000F, 10, 0) == 0xF && MwDeepDspCtrl(0x1000F, 10, 1) == 0xF, "10 on the wire: never");
    CHECK(MwDeepWinCtrl(0) == 1, "ARGB8888, as MwEsmartEnable");
    CHECK(MwDeepWinCtrl(1) == 0x4007, "XRGB101010, red and blue swapped: 0x%x", MwDeepWinCtrl(1));

    MwDeepRow(out, row, 3);
    CHECK(out[0] == 0xFFFF0000u && out[1] == 0xFF00FF00u && out[2] == 0xFF0000FFu, "red, green, blue: %08x %08x %08x",
          out[0], out[1], out[2]);
    CHECK(MwDeepTo8(0) == 0xFF000000u && MwDeepTo8(0xC0000000u | 512u << 20 | 512u << 10 | 512u) == 0xFF808080u, "grey");
}

int main(void)
{
    test_sink();
    test_depth();
    test_pll();
    test_offer();
    test_words();
    printf("%d checks, %d failures\n", checks, fails);
    return fails != 0;
}
