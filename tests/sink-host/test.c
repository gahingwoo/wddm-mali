// SPDX-License-Identifier: GPL-2.0
/*
 * drivers/maliwddm/sink_calc.h:
 *  - the ELD of a synthetic HDMI monitor with a name, two short audio
 *    descriptors, a speaker allocation block and an HDMI VSDB with
 *    Supports_AI and latency fields, byte for byte as mainline
 *    drm_edid_to_eld() lays it out (include/drm/drm_eld.h);
 *  - a DVI monitor (no CEA block): no audio, header and name only;
 *  - DDC/CI address filter and reply length (Microsoft Learn
 *    DXGKDDI_I2C_RECEIVE_DATA_FROM_DISPLAY), checksum of a VCP reply;
 *  - the DDC pin mux registers against pinctrl-rockchip.c's layout.
 */
#include <stdio.h>
#include <string.h>
#include "../../drivers/maliwddm/sink_calc.h"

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

static void base_block(unsigned char *e, const char *name)
{
    static const unsigned char hdr[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
    memset(e, 0, 128);
    memcpy(e, hdr, 8);
    e[8] = 0x10;    /* "DEL" */
    e[9] = 0xAC;
    e[10] = 0x34;
    e[11] = 0x12;
    e[12] = 0x78;
    e[15] = 0x01;
    e[18] = 1;
    e[19] = 4;
    /* descriptor 1: a detailed timing (non-zero clock), left as noise */
    e[54] = 0x02;
    e[55] = 0x3A;
    if (name) {
        unsigned char *d = e + 72;
        size_t n = strlen(name);
        d[3] = 0xFC;
        memset(d + 5, ' ', 13);
        memcpy(d + 5, name, n);
        if (n < 13)
            d[5 + n] = 0x0A;
    }
}

static void test_eld_hdmi(void)
{
    unsigned char e[256], eld[MW_ELD_MAX];
    MW_ELD_INFO in;
    unsigned char *x = e + 128;
    unsigned o = 4;

    base_block(e, "DELL U2720Q");
    e[126] = 1;
    memset(x, 0, 128);
    x[0] = 0x02;
    x[1] = 0x03;
    x[3] = 0x40 | 0x01;                         /* basic audio */
    /* audio data block: LPCM 2 ch 32/44.1/48 kHz 16/20/24 bit, AC-3 6 ch */
    x[o++] = (1 << 5) | 6;
    x[o++] = 0x09; x[o++] = 0x07; x[o++] = 0x07;
    x[o++] = 0x15; x[o++] = 0x07; x[o++] = 0x50;
    /* speaker allocation: FL/FR */
    x[o++] = (4 << 5) | 3;
    x[o++] = 0x01; x[o++] = 0; x[o++] = 0;
    /* HDMI VSDB: OUI, CEC address, byte 6 Supports_AI, 7 max TMDS,
     * 8 latency present, 9 video latency, 10 audio latency 11 (20 ms) */
    x[o++] = (3 << 5) | 10;
    x[o++] = 0x03; x[o++] = 0x0C; x[o++] = 0x00;
    x[o++] = 0x10; x[o++] = 0x00;
    x[o++] = 0x80; x[o++] = 0x3C; x[o++] = 0x80; x[o++] = 0x15; x[o++] = 0x0B;
    x[2] = (unsigned char)o;

    unsigned n = MwEldFromEdid(e, 256, 0, eld, &in);
    CHECK(n == 40, "size %u", n);
    CHECK(in.NameLen == 11 && strcmp(in.Name, "DELL U2720Q") == 0, "name '%s' %u", in.Name, in.NameLen);
    CHECK(in.Sads == 2, "sads %u", in.Sads);
    CHECK(in.IsHdmi && in.BasicAudio && in.Ai, "hdmi %u audio %u ai %u", in.IsHdmi, in.BasicAudio, in.Ai);
    CHECK(in.AudioLatencyMs == 20, "latency %u", in.AudioLatencyMs);
    CHECK(MwEldAudio(&in), "audio");
    CHECK(eld[0] == 0x10, "ver 0x%02x", eld[0]);
    CHECK(eld[2] == 9, "baseline %u", eld[2]);
    CHECK(eld[4] == 0x6B, "cea_rev|mnl 0x%02x", eld[4]);
    CHECK(eld[5] == 0x22, "sad|conn|ai 0x%02x", eld[5]);
    CHECK(eld[7] == 0x01, "speaker 0x%02x", eld[7]);
    CHECK(eld[16] == 0x10 && eld[17] == 0xAC && eld[18] == 0x34 && eld[19] == 0x12, "ids");
    CHECK(memcmp(eld + 20, "DELL U2720Q", 11) == 0, "eld name");
    CHECK(eld[31] == 0x09 && eld[33] == 0x07 && eld[34] == 0x15 && eld[36] == 0x50, "sads bytes");
    CHECK(eld[37] == 0 && eld[39] == 0, "padding");

    /* The same as DisplayPort: connection type 1. */
    MwEldFromEdid(e, 256, 1, eld, &in);
    CHECK(eld[5] == 0x26, "dp 0x%02x", eld[5]);

    /* Only the base block of it: no CEA, so no audio. */
    MwEldFromEdid(e, 128, 0, eld, &in);
    CHECK(!MwEldAudio(&in) && in.Sads == 0, "base only");
}

static void test_eld_dvi(void)
{
    unsigned char e[128], eld[MW_ELD_MAX];
    MW_ELD_INFO in;
    char name[16];

    base_block(e, "PANEL 1234567");             /* 13 characters, no 0x0A */
    unsigned n = MwEldFromEdid(e, 128, 0, eld, &in);
    CHECK(in.NameLen == 13 && strcmp(in.Name, "PANEL 1234567") == 0, "13 chars '%s'", in.Name);
    CHECK(n == 4 + 4 * ((16 + 13 + 3) / 4), "size %u", n);
    CHECK(!MwEldAudio(&in), "dvi audio");

    base_block(e, "AB");
    e[72 + 5 + 2] = ' ';                        /* spaces instead of 0x0A */
    CHECK(MwEdidMonitorName(e, 128, name) == 2 && strcmp(name, "AB") == 0, "trailing '%s'", name);

    base_block(e, NULL);
    CHECK(MwEdidMonitorName(e, 128, name) == 0 && name[0] == 0, "no name");
    MwEldFromEdid(e, 128, 0, eld, &in);
    CHECK(eld[2] == 4 && eld[4] == 0, "no name eld %u 0x%02x", eld[2], eld[4]);
    CHECK(MwEldFromEdid(e, 100, 0, eld, &in) == 0, "short edid");
}

static void test_ddcci(void)
{
    CHECK(MwDdcCiAddr(0x37) == 0x37, "0x37");
    CHECK(MwDdcCiAddr(0x6E) == 0x37 && MwDdcCiAddr(0x6F) == 0x37, "0x6E/0x6F");
    CHECK(MwDdcCiAddr(0x50) == 0 && MwDdcCiAddr(0xA0) == 0 && MwDdcCiAddr(0x30) == 0, "edid refused");
    CHECK(MwDdcCiAddr(0x54) == 0 && MwDdcCiAddr(0x3A) == 0 && MwDdcCiAddr(0x74) == 0, "scdc/hdcp refused");
    /* Get VCP Feature reply: 6E 88 02 00 10 00 00 64 00 32 chk */
    {
        unsigned char r[11] = { 0x6E, 0x88, 0x02, 0x00, 0x10, 0x00, 0x00, 0x64, 0x00, 0x32, 0 };
        r[10] = MwDdcCiXor(0x50, r, 10);
        CHECK(MwDdcCiReplyLen(r[1]) == 11, "reply len %u", MwDdcCiReplyLen(r[1]));
        CHECK(MwDdcCiXor(0x50, r, 11) == 0, "checksum");
    }
    /* Set VCP request as Windows sends it: 51 84 03 10 00 32 chk, checked
     * against 0x6E. */
    {
        unsigned char w[7] = { 0x51, 0x84, 0x03, 0x10, 0x00, 0x32, 0 };
        w[6] = MwDdcCiXor(0x6E, w, 6);
        CHECK(w[6] == (0x6E ^ 0x51 ^ 0x84 ^ 0x03 ^ 0x10 ^ 0x32), "set vcp chk 0x%02x", w[6]);
    }
    CHECK(MwDdcCiReplyLen(0x80) == 3 && MwDdcCiReplyLen(0xFF) == 130, "len extremes");
}

static void test_pins(void)
{
    MW_DDC_PINS p[8];
    unsigned n = MwDdcPinTable(0, p, 8);
    CHECK(n == 1 && p[0].Func == 9, "rk3576 %u", n);
    CHECK(p[0].Scl.IomuxPa == 0x2604A390u && p[0].Scl.IomuxShift == 8 && p[0].Sda.IomuxShift == 12, "rk3576 iomux");
    CHECK(p[0].Scl.Bit == 18 && p[0].Sda.Bit == 19 && p[0].Scl.GpioPa == 0x2AE40000u, "rk3576 gpio");

    n = MwDdcPinTable(1, p, 8);
    CHECK(n == 5, "rk3588 %u", n);
    /* hdmim0_tx0: GPIO4_B7 at BUS_IOC GPIO4B_IOMUX_SEL_H (0x8C) bits 15:12,
     * GPIO4_C0 at GPIO4C_IOMUX_SEL_L (0x90) bits 3:0. */
    CHECK(p[0].Port == 0 && p[0].Func == 5, "m0 tx0");
    CHECK(p[0].Scl.IomuxPa == 0xFD5F808Cu && p[0].Scl.IomuxShift == 12, "4B7 0x%08x %u", p[0].Scl.IomuxPa, p[0].Scl.IomuxShift);
    CHECK(p[0].Sda.IomuxPa == 0xFD5F8090u && p[0].Sda.IomuxShift == 0, "4C0 0x%08x", p[0].Sda.IomuxPa);
    CHECK(p[0].Scl.GpioPa == 0xFEC50000u && p[0].Scl.Bit == 15 && p[0].Sda.Bit == 16, "gpio4");
    /* hdmim1_tx1 (the TaishanPi 4M's HDMI1): GPIO3_C6, GPIO3_C5 at
     * GPIO3C_IOMUX_SEL_H (0x74) bits 11:8 and 7:4. */
    CHECK(p[3].Port == 1 && p[3].Scl.IomuxPa == 0xFD5F8074u && p[3].Scl.IomuxShift == 8 &&
          p[3].Sda.IomuxShift == 4 && p[3].Scl.GpioPa == 0xFEC40000u && p[3].Scl.Bit == 22, "m1 tx1");
    /* hdmim0_tx1: GPIO2_B5, function 4. */
    CHECK(p[2].Func == 4 && p[2].Scl.IomuxPa == 0xFD5F804Cu && p[2].Scl.IomuxShift == 4, "m0 tx1");
    /* hdmim2_tx1: GPIO1_A4 in A_IOMUX_SEL_H, GPIO1_A3 in _L. */
    CHECK(p[4].Scl.IomuxPa == 0xFD5F8024u && p[4].Scl.IomuxShift == 0 && p[4].Sda.IomuxPa == 0xFD5F8020u &&
          p[4].Sda.IomuxShift == 12, "m2 tx1");

    CHECK(MwGpioHalf(0x100, 18) == 0x104 && MwGpioHalf(0x100, 15) == 0x100, "half");
    CHECK(MwGpioWord(18, 1) == 0x00040004u && MwGpioWord(18, 0) == 0x00040000u, "word 0x%08x", MwGpioWord(18, 1));
    CHECK(MwIomuxWord(8, 9) == 0x0F000900u, "iomux 0x%08x", MwIomuxWord(8, 9));
}

int main(void)
{
    test_eld_hdmi();
    test_eld_dvi();
    test_ddcci();
    test_pins();
    printf("%d checks, %d failures\n", checks, fails);
    return fails != 0;
}
