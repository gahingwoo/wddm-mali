/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The monitor as an audio sink, and DDC/CI on the HDMI DDC pins: the
 * arithmetic, no register is touched here (hdmisink.c and ddcci.c do).
 *
 *   ELD        mainline drivers/gpu/drm/drm_edid.c drm_edid_to_eld(),
 *              get_monitor_name(), drm_parse_hdmi_vsdb_audio(); layout
 *              include/drm/drm_eld.h (HDA spec section 7.3.3.34)
 *   DDC/CI     VESA DDC/CI: the monitor at 7-bit address 0x37 (0x6E write,
 *              0x6F read); Microsoft Learn DXGKDDI_I2C_RECEIVE_DATA_FROM_DISPLAY
 *              (I2C_DEVICE_TRANSMITS_DATA_LENGTH: the low 7 bits of the
 *              second byte, plus one, are the bytes that follow it)
 *   pins       mainline rk3576-pinctrl.dtsi (hdmi_tx_scl/sda), rk3588-base-
 *              pinctrl.dtsi and rk3588-extra-pinctrl.dtsi (hdmim*_tx*_scl/sda),
 *              pinctrl-rockchip.c (iomux registers: rk3576_pin_banks, and
 *              for the RK3588 4-bit muxes from offset 0 by bank, BUS_IOC at
 *              ioc + 0x8000)
 *
 * tests/sink-host checks it. Plain C with no WDK header.
 */
#pragma once

#include "hdmi_calc.h"

#define MW_ELD_MAX      128
#define MW_ELD_NAME_MAX 13

typedef struct _MW_ELD_INFO {
    mwh_u32 Size;           /* bytes of the ELD (header + baseline), 0 none */
    mwh_u32 Sads;           /* short audio descriptors copied */
    mwh_u32 BasicAudio;     /* CEA byte 3 bit 6 */
    mwh_u32 IsHdmi;         /* HDMI VSDB */
    mwh_u32 Ai;             /* VSDB Supports_AI */
    mwh_u32 AudioLatencyMs; /* VSDB progressive audio latency, 0 unknown or none */
    mwh_u32 NameLen;
    char Name[MW_ELD_NAME_MAX + 1];
} MW_ELD_INFO;

/* get_monitor_name: the last monitor name descriptor (tag 0xFC) of the
 * base block, up to 13 characters, ended by 0x0A. */
MW_HC_INLINE mwh_u32 MwEdidMonitorName(const mwh_u8 *E, mwh_u32 Len, char *Name)
{
    const mwh_u8 *s = 0;
    mwh_u32 n;

    Name[0] = 0;
    if (Len < 128)
        return 0;
    for (mwh_u32 i = 0; i < 4; i++) {
        const mwh_u8 *d = E + 54 + 18 * i;
        if (d[0] == 0 && d[1] == 0 && d[2] == 0 && d[3] == 0xFC)
            s = d + 5;
    }
    for (n = 0; s != 0 && n < MW_ELD_NAME_MAX; n++) {
        if (s[n] == 0x0A)
            break;
        /* Printable ASCII only: it becomes a Windows endpoint name. */
        Name[n] = (s[n] >= 0x20 && s[n] < 0x7F) ? (char)s[n] : ' ';
    }
    /* Trailing spaces (padding some monitors use instead of 0x0A). */
    while (n > 0 && Name[n - 1] == ' ')
        n--;
    Name[n] = 0;
    return n;
}

/* drm_edid_to_eld, for an HDMI (Dp 0) or DisplayPort (Dp 1) sink. Eld is
 * MW_ELD_MAX bytes and is cleared first. Returns Info->Size. */
MW_HC_INLINE mwh_u32 MwEldFromEdid(const mwh_u8 *E, mwh_u32 Len, int Dp, mwh_u8 *Eld, MW_ELD_INFO *Info)
{
    mwh_u32 mnl, sads = 0, cea_rev = 0, base;
    char name[MW_ELD_NAME_MAX + 1];

    for (mwh_u32 i = 0; i < MW_ELD_MAX; i++)
        Eld[i] = 0;
    for (mwh_u32 i = 0; i < sizeof(*Info); i++)
        ((mwh_u8 *)Info)[i] = 0;
    if (Len < 128)
        return 0;

    mnl = MwEdidMonitorName(E, Len, name);
    for (mwh_u32 i = 0; i <= mnl; i++)
        Info->Name[i] = name[i];
    Info->NameLen = mnl;
    for (mwh_u32 i = 0; i < mnl; i++)
        Eld[20 + i] = (mwh_u8)name[i];

    for (mwh_u32 b = 1; (b + 1) * 128 <= Len && b <= 4; b++) {
        const mwh_u8 *x = E + b * 128;
        mwh_u32 end = x[2], off;
        if (x[0] != 0x02)
            continue;
        if (cea_rev == 0)
            cea_rev = x[1];
        if (x[1] >= 2 && (x[3] & 0x40))
            Info->BasicAudio = 1;
        if (x[1] < 3 || end > 127)
            continue;
        for (off = 4; off < end;) {
            const mwh_u8 *d = x + off;
            mwh_u32 len = d[0] & 0x1F, tag = d[0] >> 5;     /* len: the payload */
            if (off + 1 + len > end)
                break;
            if (tag == 1) {                                 /* audio data block */
                mwh_u32 n = len / 3;
                if (n > 15 - sads)
                    n = 15 - sads;
                for (mwh_u32 i = 0; i < n * 3; i++)
                    Eld[20 + mnl + sads * 3 + i] = d[1 + i];
                sads += n;
            } else if (tag == 4) {                          /* speaker allocation */
                if (len >= 1)
                    Eld[7] = d[1];
            } else if (tag == 3 && len >= 3 && d[1] == 0x03 && d[2] == 0x0C && d[3] == 0x00) {
                Info->IsHdmi = 1;
                if (len >= 6 && (d[6] & 0x80)) {
                    Eld[5] |= 1u << 1;                      /* DRM_ELD_SUPPORTS_AI */
                    Info->Ai = 1;
                }
                /* hdmi_vsdb_latency_present: byte 8 bit 7; the audio
                 * latency in byte 10, (value - 1) * 2 ms, 0 unknown, 255
                 * no audio output. */
                if (len >= 10 && (d[8] & 0x80) && d[10] >= 1 && d[10] <= 251)
                    Info->AudioLatencyMs = ((mwh_u32)d[10] - 1) * 2;
            }
            off += 1 + len;
        }
    }

    Eld[0] = 2u << 3;                                       /* DRM_ELD_VER_CEA861D */
    Eld[4] = (mwh_u8)(((cea_rev > 7 ? 7 : cea_rev) << 5) | mnl);
    Eld[5] |= (mwh_u8)(sads << 4 | (Dp ? 1u << 2 : 0));
    Eld[16] = E[8];
    Eld[17] = E[9];
    Eld[18] = E[10];
    Eld[19] = E[11];
    base = 20 - 4 + mnl + sads * 3;                         /* drm_eld_calc_baseline_block_size */
    Eld[2] = (mwh_u8)((base + 3) / 4);
    Info->Sads = sads;
    Info->Size = 4 + Eld[2] * 4u;
    return Info->Size;
}

/* Does the sink take audio: an HDMI sink with basic audio or at least one
 * short audio descriptor (a DVI monitor gets no audio packets). */
MW_HC_INLINE int MwEldAudio(const MW_ELD_INFO *I)
{
    return I->IsHdmi && (I->BasicAudio || I->Sads != 0);
}

/* ---- DDC/CI ---- */

#define MW_DDCCI_ADDR       0x37    /* 7-bit; 0x6E / 0x6F on the wire */
#define MW_DDCCI_MAX_WRITE  64      /* DxgkDdiI2CTransmitDataToDisplay: 1..64 */
#define MW_DDCCI_MAX_READ   131     /* 0x6E, length byte, 127 + checksum */

/* The address Windows passes is documented as seven bits, but the same
 * page asks for "0x6E" / "0x6F": take both. Everything else (EDID 0x50,
 * segment 0x30, SCDC 0x54, HDCP 0x3A) is refused. 0 refused. */
MW_HC_INLINE mwh_u32 MwDdcCiAddr(mwh_u32 Addr)
{
    if (Addr == 0x6E || Addr == 0x6F)
        Addr >>= 1;
    return Addr == MW_DDCCI_ADDR ? Addr : 0;
}

/* I2C_DEVICE_TRANSMITS_DATA_LENGTH: after the two first bytes, the low
 * seven bits of the second plus one more (the checksum). */
MW_HC_INLINE mwh_u32 MwDdcCiReplyLen(mwh_u8 Second)
{
    return 2u + (Second & 0x7Fu) + 1u;
}

/* The DDC/CI checksum of a message: XOR of the address byte as on the wire
 * and every byte after it. Valid when the XOR including the checksum is 0.
 * For a reply the address byte is the 0x50 of the host's virtual address
 * (the standard's "0x50 for replies"). */
MW_HC_INLINE mwh_u8 MwDdcCiXor(mwh_u8 Start, const mwh_u8 *B, mwh_u32 N)
{
    mwh_u8 x = Start;
    for (mwh_u32 i = 0; i < N; i++)
        x ^= B[i];
    return x;
}

/* ---- the DDC pins, to drive them as GPIOs ----
 *
 * One candidate per pin mux an HDMI port can use. Iomux: the 32-bit
 * register (physical) and the field's low bit, 4 bits wide, written with
 * the hiword mask. Gpio: the bank's base; Bit the pin within the bank (0..31).
 * The driver uses the candidate whose two muxes read back as Func now,
 * i.e. the one the firmware set up, and none if no candidate matches. */
typedef struct _MW_DDC_PIN {
    mwh_u32 IomuxPa, IomuxShift;
    mwh_u32 GpioPa, Bit;
} MW_DDC_PIN;

typedef struct _MW_DDC_PINS {
    mwh_u32 Port;           /* 0 HDMI0, 1 HDMI1 */
    mwh_u32 Func;
    MW_DDC_PIN Scl, Sda;
} MW_DDC_PINS;

#define MW_RK3576_IOC       0x26040000u
#define MW_RK3588_BUS_IOC   0xFD5F8000u

MW_HC_INLINE mwh_u32 MwRk3588Gpio(mwh_u32 Bank)
{
    static const mwh_u32 base[5] = { 0xFD8A0000u, 0xFEC20000u, 0xFEC30000u, 0xFEC40000u, 0xFEC50000u };
    return Bank < 5 ? base[Bank] : 0;
}

/* pinctrl-rockchip.c rockchip_set_mux for the RK3588, banks 1..4 (bank 0
 * lives in PMU2_IOC and is not used here): 4-bit muxes, 8 bytes per group
 * of 8 pins, a group's upper 4 pins in the second register, BUS_IOC. */
MW_HC_INLINE MW_DDC_PIN MwRk3588Pin(mwh_u32 Bank, mwh_u32 Pin)
{
    MW_DDC_PIN p;
    p.IomuxPa = MW_RK3588_BUS_IOC + Bank * 0x20u + (Pin / 8) * 8u + ((Pin % 8) >= 4 ? 4u : 0u);
    p.IomuxShift = (Pin % 4) * 4;
    p.GpioPa = MwRk3588Gpio(Bank);
    p.Bit = Pin;
    return p;
}

#define MW_PIN(g, n) ((g) * 8u + (n))     /* RK_PA0 .. RK_PD7: group A..D, pin 0..7 */

/* The candidates for an SoC (0 RK3576, 1 RK3588); returns how many. */
MW_HC_INLINE mwh_u32 MwDdcPinTable(int Rk3588, MW_DDC_PINS *Out, mwh_u32 Max)
{
    mwh_u32 n = 0;
    if (!Rk3588) {
        /* hdmi_tx_scl GPIO4_C2, hdmi_tx_sda GPIO4_C3, function 9;
         * rk3576_pin_banks gpio4 group C at ioc + 0xA390. */
        if (n < Max) {
            Out[n].Port = 0;
            Out[n].Func = 9;
            Out[n].Scl.IomuxPa = MW_RK3576_IOC + 0xA390u;
            Out[n].Scl.IomuxShift = 8;
            Out[n].Scl.GpioPa = 0x2AE40000u;
            Out[n].Scl.Bit = MW_PIN(2, 2);
            Out[n].Sda.IomuxPa = MW_RK3576_IOC + 0xA390u;
            Out[n].Sda.IomuxShift = 12;
            Out[n].Sda.GpioPa = 0x2AE40000u;
            Out[n].Sda.Bit = MW_PIN(2, 3);
            n++;
        }
        return n;
    }
    {
        static const mwh_u8 t[][6] = {
            /* port, func, scl bank, scl pin, sda bank, sda pin */
            { 0, 5, 4, MW_PIN(1, 7), 4, MW_PIN(2, 0) },     /* hdmim0_tx0: GPIO4_B7, GPIO4_C0 */
            { 0, 5, 3, MW_PIN(2, 7), 3, MW_PIN(3, 0) },     /* hdmim2_tx0: GPIO3_C7, GPIO3_D0 */
            { 1, 4, 2, MW_PIN(1, 5), 2, MW_PIN(1, 4) },     /* hdmim0_tx1: GPIO2_B5, GPIO2_B4 */
            { 1, 5, 3, MW_PIN(2, 6), 3, MW_PIN(2, 5) },     /* hdmim1_tx1: GPIO3_C6, GPIO3_C5 */
            { 1, 5, 1, MW_PIN(0, 4), 1, MW_PIN(0, 3) },     /* hdmim2_tx1: GPIO1_A4, GPIO1_A3 */
        };
        for (mwh_u32 i = 0; i < sizeof(t) / sizeof(t[0]) && n < Max; i++, n++) {
            Out[n].Port = t[i][0];
            Out[n].Func = t[i][1];
            Out[n].Scl = MwRk3588Pin(t[i][2], t[i][3]);
            Out[n].Sda = MwRk3588Pin(t[i][4], t[i][5]);
        }
    }
    return n;
}

/* Rockchip GPIO v2 (gpio-rockchip.c): DR and DDR as low/high halves with
 * the hiword write mask, EXT_PORT the input of all 32 pins. */
#define MW_GPIO_DR_L    0x00u
#define MW_GPIO_DDR_L   0x08u
#define MW_GPIO_EXT     0x70u

MW_HC_INLINE mwh_u32 MwGpioHalf(mwh_u32 Base, mwh_u32 Bit)
{
    return Base + (Bit >= 16 ? 4u : 0u);
}

/* The hiword-masked word that sets Bit (0..31) of a DR/DDR pair to V. */
MW_HC_INLINE mwh_u32 MwGpioWord(mwh_u32 Bit, mwh_u32 V)
{
    mwh_u32 b = Bit % 16;
    return (1u << (b + 16)) | ((V ? 1u : 0u) << b);
}

MW_HC_INLINE mwh_u32 MwIomuxWord(mwh_u32 Shift, mwh_u32 Func)
{
    return (0xFu << (Shift + 16)) | ((Func & 0xFu) << Shift);
}
