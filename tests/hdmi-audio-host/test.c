// SPDX-License-Identifier: GPL-2.0
/* Host test of drivers/maliwddm/hdmi_audio_calc.c. `make run`. */
#include <stdio.h>
#include "../../drivers/maliwddm/hdmi_audio_calc.h"

static int Fail;

static void Chk(unsigned int Fs, unsigned long long Tmds, unsigned int N, unsigned int Cts)
{
    unsigned int n = MwHdmiAudioN(Fs, Tmds), c = MwHdmiAudioCts(n, Fs, Tmds);

    if (n != N || c != Cts) {
        printf("FAIL fs %u tmds %llu: N %u CTS %u, want %u %u\n", Fs, Tmds, n, c, N, Cts);
        Fail++;
    }
}

static void Eq(const char *What, unsigned int Got, unsigned int Want)
{
    if (Got != Want) {
        printf("FAIL %s: 0x%x, want 0x%x\n", What, Got, Want);
        Fail++;
    }
}

int main(void)
{
    Chk(48000, 148500000ull, 6144, 148500);
    Chk(48000, 74250000ull, 6144, 74250);
    Chk(48000, 25175000ull, 6864, 28125);
    Chk(48000, 297000000ull, 5120, 247500);
    Chk(44100, 148500000ull, 6272, 165000);
    Chk(44100, 74250000ull, 6272, 82500);
    Chk(44100, 297000000ull, 4704, 247500);
    Chk(32000, 148500000ull, 4096, 148500);
    Chk(96000, 148500000ull, 12288, 148500);
    Chk(48000, 594000000ull, 6144, 594000);
    Chk(12345, 148500000ull, 0, 0);
    Eq("rate 48k", MwHdmiAudioCsRate(48000), 0x2);
    Eq("rate 44k1", MwHdmiAudioCsRate(44100), 0x0);
    Eq("rate 32k", MwHdmiAudioCsRate(32000), 0x3);
    Eq("orig 48k", MwHdmiAudioCsOrigRate(48000), 0xD);
    Eq("orig 44k1", MwHdmiAudioCsOrigRate(44100), 0xF);
    Eq("len 16", MwHdmiAudioCsWordLen(16), 0x2);
    Eq("len 24", MwHdmiAudioCsWordLen(24), 0xB);
    printf(Fail ? "hdmi-audio-host: %d FAILED\n" : "hdmi-audio-host: all passed\n", Fail);
    return Fail != 0;
}
