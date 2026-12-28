/* SPDX-License-Identifier: GPL-2.0 */
/* Monitors: an EDID with one detailed timing, a list of CEA modes and the
 * HDMI blocks. */
#pragma once
static const MW_TIMING T1080 = { .Clock = 148500, .HDisplay = 1920, .HSyncStart = 2008, .HSyncEnd = 2052, .HTotal = 2200,
    .VDisplay = 1080, .VSyncStart = 1084, .VSyncEnd = 1089, .VTotal = 1125, .PHSync = 1, .PVSync = 1 };
static const MW_TIMING T1440 = { .Clock = 241500, .HDisplay = 2560, .HSyncStart = 2608, .HSyncEnd = 2640, .HTotal = 2720,
    .VDisplay = 1440, .VSyncStart = 1443, .VSyncEnd = 1448, .VTotal = 1481, .PHSync = 1, .PVSync = 0 };
static const MW_TIMING T2160 = { .Clock = 594000, .HDisplay = 3840, .HSyncStart = 4016, .HSyncEnd = 4104, .HTotal = 4400,
    .VDisplay = 2160, .VSyncStart = 2168, .VSyncEnd = 2178, .VTotal = 2250, .PHSync = 1, .PVSync = 1 };
/* Portable monitors' own sizes, reduced blanking at 60 Hz. */
static const MW_TIMING T1366 = { .Clock = 72250, .HDisplay = 1366, .HSyncStart = 1414, .HSyncEnd = 1446, .HTotal = 1526,
    .VDisplay = 768, .VSyncStart = 771, .VSyncEnd = 776, .VTotal = 790, .PHSync = 1, .PVSync = 0 };
static const MW_TIMING T1080P = { .Clock = 146750, .HDisplay = 1080, .HSyncStart = 1128, .HSyncEnd = 1160, .HTotal = 1240,
    .VDisplay = 1920, .VSyncStart = 1923, .VSyncEnd = 1928, .VTotal = 1973, .PHSync = 1, .PVSync = 0 };
static void sum(UCHAR *b) { UCHAR s = 0; for (int i = 0; i < 127; i++) s += b[i]; b[127] = (UCHAR)-s; }
/* serial makes two monitors of one model; four: up to 3840x2160 at 60 Hz. */
static void mon(UCHAR e[256], const MW_TIMING *t, UCHAR serial, int four)
{
    UCHAR *c = e + 128;
    int n = 4;
    memset(e, 0, 256);
    MwPanelEdid(e, t->Clock > 600000 ? &T1080 : t, 600, 340);
    e[8] = 0x05; e[9] = 0xE3; e[12] = serial; e[126] = 1;
    sum(e);
    c[0] = 2; c[1] = 3; c[3] = 0x40;
    c[n++] = 0x40 | (four ? 5 : 3);                     /* video: 1080p60, 720p60, 1080p30 */
    c[n++] = 16; c[n++] = 4; c[n++] = 34;
    if (four) { c[n++] = 97; c[n++] = 95; }             /* 3840x2160 at 60 and 30 */
    c[n++] = 0x23; c[n++] = 9; c[n++] = 7; c[n++] = 7;  /* audio */
    c[n++] = 0x67; c[n++] = 3; c[n++] = 12; c[n++] = 0; c[n++] = 0x10; c[n++] = 0; c[n++] = 0; c[n++] = 60;   /* HDMI, 300 MHz */
    if (four) { c[n++] = 0x67; c[n++] = 0xD8; c[n++] = 0x5D; c[n++] = 0xC4; c[n++] = 1; c[n++] = 120; c[n++] = 0x80; c[n++] = 0; }
    c[2] = (UCHAR)n;
    sum(c);
}
