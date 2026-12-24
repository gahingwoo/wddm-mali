/* SPDX-License-Identifier: GPL-2.0 */
/*
 * HDMI audio clock regeneration (N, CTS) and IEC 60958 channel status
 * codes for the DW HDMI 2.0 TX (RK3566/RK3568). Pure C, no Windows
 * headers: tests/hdmi-audio-host builds it with cc.
 *
 * Follows mainline drivers/gpu/drm/bridge/synopsys/dw-hdmi.c:
 *   hdmi_compute_n            line 568
 *   hdmi_compute_cts          line 
 *   hdmi_set_cts_n            line 543
 *   hdmi_set_clk_regenerator  line 650
 *   hdmi_enable_audio_clk     line 776
 * and dw-hdmi-i2s-audio.c dw_hdmi_i2s_hw_params line 37.
 */
#ifndef MW_HDMI_AUDIO_CALC_H
#define MW_HDMI_AUDIO_CALC_H

/* N for a sample rate (Hz) at a TMDS clock (Hz); 0 = rate not supported. */
unsigned int MwHdmiAudioN(unsigned int Fs, unsigned long long TmdsHz);
/* CTS = TmdsHz * N / (128 * Fs), 64 bit. 0 when Fs or N is 0. */
unsigned int MwHdmiAudioCts(unsigned int N, unsigned int Fs, unsigned long long TmdsHz);
/* IEC 60958 channel status byte 3 low nibble (FC_AUDSCHNLS7); 0x1 = not indicated. */
unsigned int MwHdmiAudioCsRate(unsigned int Fs);
/* Byte 4 high nibble, the original sampling frequency; 0 = not indicated. */
unsigned int MwHdmiAudioCsOrigRate(unsigned int Fs);
/* Byte 4 low nibble, the word length (16, 20 or 24 bits); 0 = not indicated. */
unsigned int MwHdmiAudioCsWordLen(unsigned int Bits);

#endif
