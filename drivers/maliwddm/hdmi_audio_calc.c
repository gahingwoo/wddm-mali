// SPDX-License-Identifier: GPL-2.0
/* See hdmi_audio_calc.h. The N values are the HDMI 1.4b table 7-1..7-3
 * recommendations, as mainline dw-hdmi.c hdmi_compute_n has them. */
#include "hdmi_audio_calc.h"

typedef struct { unsigned long long Tmds; unsigned int N32, N44, N48; } MW_HA_N;

/* The TMDS clocks whose N is not the 4096/6272/6144 base. */
static const MW_HA_N MwHaN[] = {
    {  25175000ull,  4576,  7007,  6864 },
    {  74176000ull, 11648, 17836, 11648 },
    { 148352000ull, 11648,  8918,  5824 },
    { 296703000ull,  5824,  4459,  5824 },
    { 297000000ull,  3072,  4704,  5120 },
    { 593407000ull,  5824,  8918,  5824 },
    { 594000000ull,  3072,  9408,  6144 },
};

unsigned int MwHdmiAudioN(unsigned int Fs, unsigned long long TmdsHz)
{
    unsigned int mult = 1, n32 = 4096, n44 = 6272, n48 = 6144, i;

    if (Fs == 0)
        return 0;
    while (Fs > 48000) {
        mult *= 2;
        Fs /= 2;
    }
    for (i = 0; i < sizeof(MwHaN) / sizeof(MwHaN[0]); i++) {
        if (MwHaN[i].Tmds == TmdsHz) {
            n32 = MwHaN[i].N32;
            n44 = MwHaN[i].N44;
            n48 = MwHaN[i].N48;
            break;
        }
    }
    switch (Fs) {
    case 32000: return n32 * mult;
    case 44100: return n44 * mult;
    case 48000: return n48 * mult;
    default:    return 0;
    }
}

unsigned int MwHdmiAudioCts(unsigned int N, unsigned int Fs, unsigned long long TmdsHz)
{
    unsigned long long d = 128ull * Fs;

    if (d == 0 || N == 0)
        return 0;
    return (unsigned int)(TmdsHz * N / d);
}

unsigned int MwHdmiAudioCsRate(unsigned int Fs)
{
    switch (Fs) {
    case 32000:  return 0x3;
    case 44100:  return 0x0;
    case 48000:  return 0x2;
    case 88200:  return 0x8;
    case 96000:  return 0xA;
    case 176400: return 0xC;
    case 192000: return 0xE;
    default:     return 0x1;
    }
}

unsigned int MwHdmiAudioCsOrigRate(unsigned int Fs)
{
    switch (Fs) {
    case 32000:  return 0xC;
    case 44100:  return 0xF;
    case 48000:  return 0xD;
    case 88200:  return 0x7;
    case 96000:  return 0x5;
    case 176400: return 0x3;
    case 192000: return 0x1;
    default:     return 0x0;
    }
}

unsigned int MwHdmiAudioCsWordLen(unsigned int Bits)
{
    switch (Bits) {
    case 16: return 0x2;    /* max 20 bits, 16 used */
    case 20: return 0x3;    /* max 24 bits, 20 used */
    case 24: return 0xB;    /* max 24 bits, 24 used */
    default: return 0x0;
    }
}
