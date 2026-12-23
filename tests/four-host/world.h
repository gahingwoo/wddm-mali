/* SPDX-License-Identifier: GPL-2.0 */
/*
 * A display block for hdmi.c on the host: every register by its physical
 * address, the two (RK3576: one) DW-HDMI-QP I2C masters with a monitor
 * behind each, the HDPTX status and hot plug. Every access, delay and trace
 * value goes into a log in the order the driver made it.
 */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "../../drivers/maliwddm/maliwddm.h"

#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef STATUS_DEVICE_NOT_CONNECTED
#define STATUS_DEVICE_NOT_CONNECTED ((NTSTATUS)0xC000009D)
#define STATUS_DEVICE_PROTOCOL_ERROR ((NTSTATUS)0xC0000186)
#define STATUS_DEVICE_POWERED_OFF ((NTSTATUS)0x8000000B)
#define STATUS_DATA_ERROR ((NTSTATUS)0xC000003E)
#endif
#ifndef MW_TAG
#define MW_TAG 0
#endif

#define NEED(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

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

/* ---- the log ---- */
typedef struct { char Op; ULONG Pa, Val; char Name[28]; } OP;
#define OPS 400000
static OP op[OPS];
static int nop;

static void put(char Op, ULONG Pa, ULONG Val, PCWSTR Name)
{
    OP *o;

    NEED(nop < OPS);
    o = &op[nop++];
    memset(o, 0, sizeof(*o));
    o->Op = Op;
    o->Pa = Pa;
    o->Val = Val;
    for (int i = 0; Name && Name[i] && i < 27; i++)
        o->Name[i] = (char)Name[i];
}

/* ---- the blocks ---- */
#define HIWORD 1
#define BLOCKS 32
static struct block { ULONG Pa, Len, Kind; ULONG *Va; } blk[BLOCKS];
static int nblk;

static struct block *block_pa(ULONG Pa)
{
    for (int i = 0; i < nblk; i++)
        if (Pa >= blk[i].Pa && Pa < blk[i].Pa + blk[i].Len)
            return &blk[i];
    return NULL;
}

static ULONG *reg(ULONG Pa)
{
    struct block *b = block_pa(Pa);
    NEED(b != NULL);
    return &b->Va[(Pa - b->Pa) / 4];
}

static struct block *block_va(volatile ULONG *P)
{
    for (int i = 0; i < nblk; i++)
        if (P >= blk[i].Va && P < blk[i].Va + blk[i].Len / 4)
            return &blk[i];
    NEED(!"a register outside every block");
    return NULL;
}

static int hiword(ULONG Pa)
{
    static const ULONG h[] = { 0x27200000, 0x27220000, 0x2601A000, 0x26032000, 0x2604A000,
                               0xFD58C000, 0xFD5A4000, 0xFD5A8000, 0xFD7C0000, 0xFD7F0000, 0xFD5E0000, 0xFD5E4000 };
    for (unsigned i = 0; i < sizeof(h) / sizeof(h[0]); i++)
        if (h[i] == Pa)
            return HIWORD;
    return 0;
}

/* ---- the ports ---- */
typedef struct {
    ULONG Ctl, Phy, PhyGrf;
    int Plugged, NoPll, NoLanes, NoPll10, Silent;
    const UCHAR *Edid;
    ULONG EdidBytes;
    UCHAR Scdc[256];
    ULONG Seg;
    int Ohpd;                   /* the latched hot plug interrupt (RK3588) */
    ULONG EdidReads;            /* bytes */
} WPORT;
static WPORT port[2];
static int soc88;
static int vp_silent[4];        /* no DSP_HOLD_VALID from this port */
static ULONG64 now = 1000000ull * 10000;
static void (*tick)(void);      /* what another thread does while this one waits */
static int in_tick;

static void pass(ULONG64 t)
{
    now += t;
    if (tick && !in_tick) {
        in_tick = 1;
        tick();
        in_tick = 0;
    }
}

static WPORT *port_of(ULONG Base, int What)
{
    for (int p = 0; p < 2; p++)
        if ((What == 0 ? port[p].Ctl : What == 1 ? port[p].PhyGrf : port[p].Phy) == Base && Base)
            return &port[p];
    return NULL;
}

static void i2c(WPORT *P, ULONG V)
{
    ULONG addr = (V >> 5) & 0x7F, r = (V >> 12) & 0xFF;
    ULONG *st = reg(P->Ctl + 0x3020);

    if (!(V & 0x1E))
        return;
    if (P->Silent)
        return;
    if (!P->Plugged) {
        *st |= 1u << 2;
        return;
    }
    if (V & (1u << 1)) {
        if (addr == 0x54)
            P->Scdc[r] = (UCHAR)*reg(P->Ctl + 0xFC);
        *st |= 1;
        return;
    }
    {
        ULONG off = r + ((V & (1u << 4)) ? 256u * ((*reg(P->Ctl + 0xF8) >> 7) & 0xFF) : 0);
        *reg(P->Ctl + 0x10C) = addr == 0x54 ? P->Scdc[r] : off < P->EdidBytes ? P->Edid[off] : 0;
        if (addr == 0x50)
            P->EdidReads++;
        *st |= 1;
    }
}

static ULONG w_rd(volatile ULONG *P)
{
    struct block *b = block_va(P);
    ULONG off = (ULONG)((P - b->Va) * 4), v = *P;
    WPORT *w;

    if ((w = port_of(b->Pa, 1)) != NULL && off == 0x80) {
        int run = (*reg(w->PhyGrf) >> 7) & 1;
        int ten = ((*reg(w->Phy + 0x86 * 4) >> 1) & 7) != 0;
        v = !run || w->NoPll || (w->NoPll10 && ten) ? 0 : w->NoLanes ? 0xC : 0xE;
    }
    if (soc88 && b->Pa == 0xFD58C000 && off == 0x384)
        v = (port[0].Plugged ? 0xDu << 16 : 0) | (port[1].Plugged ? 0xDu << 24 : 0) | (port[0].Ohpd ? 1u << 17 : 0) |
            (port[1].Ohpd ? 1u << 25 : 0);
    if (!soc88 && b->Pa == 0x2604A000 && off == 0x440)
        v = port[0].Plugged ? 0x48 : 0;
    if (!soc88 && b->Pa == 0x2AE40000 && off == 0x70)
        v = port[0].Plugged ? 1u << 17 : 0;
    if ((b->Pa == 0xFDD90000 || b->Pa == 0x27D00000) && off >= 0xA0 && off < 0xE0 && (off & 0xF) == 0xC)
        v = vp_silent[(off - 0xAC) / 0x10] ? 0 : 1u << 6;
    put('R', b->Pa + off, v, NULL);
    return v;
}

static void (*on_write)(ULONG Pa, ULONG Val);

static void w_wr(volatile ULONG *P, ULONG V)
{
    struct block *b = block_va(P);
    ULONG off = (ULONG)((P - b->Va) * 4);
    WPORT *w;

    put('W', b->Pa + off, V, NULL);
    if (b->Kind == HIWORD)
        *P = (*P & ~(V >> 16)) | (V & (V >> 16));
    else
        *P = V;
    if ((w = port_of(b->Pa, 0)) != NULL) {
        if (off == 0x3028)
            *reg(w->Ctl + 0x3020) &= ~V;
        if (off == 0xF4)
            i2c(w, V);
    }
    if (soc88 && b->Pa == 0xFD58C000 && off == 0x308) {
        if (V & (V >> 16) & (1u << 12))
            port[0].Ohpd = 0;
        if (V & (V >> 16) & (1u << 14))
            port[1].Ohpd = 0;
    }
    if (on_write)
        on_write(b->Pa + off, V);
}

PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS pa, SIZE_T n, ULONG prot)
{
    ULONG a = (ULONG)pa.QuadPart;

    for (int i = 0; i < nblk; i++)
        if (blk[i].Pa == a) {
            NEED(n <= blk[i].Len);
            return blk[i].Va;
        }
    NEED(nblk < BLOCKS);
    blk[nblk].Pa = a;
    blk[nblk].Len = (ULONG)n;
    blk[nblk].Kind = hiword(a);
    blk[nblk].Va = calloc(1, n);
    return blk[nblk++].Va;
}
void MmUnmapIoSpace(PVOID va, SIZE_T n) { }

static void w_us(ULONG us) { put('U', 0, us, NULL); pass(us * 10ull); }
NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN al, PLARGE_INTEGER t)
{
    put('M', 0, (ULONG)(-t->QuadPart / 10000), NULL);
    pass((ULONG64)-t->QuadPart);
    return STATUS_SUCCESS;
}
ULONG64 KeQueryInterruptTime(void) { return now; }
void MwLog(MW_ADAPTER *A, PCWSTR Name, ULONG Value) { put('L', 0, Value, Name); }

/* Pre-mapped, with what the firmware left there. */
static void block_add(ULONG Pa, ULONG Len)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = Pa;
    (void)MmMapIoSpaceEx(p, Len, 0);
}

static void world(int rk3588)
{
    static const struct { ULONG Pa, Len; } b76[] = {
        { 0x2604A000, 0x1000 }, { 0x2AE40000, 0x1000 }, { 0x2601A000, 0x1000 }, { 0x26032000, 0x1000 },
        { 0x2B000000, 0x2000 }, { 0x27DA0000, 0x4000 }, { 0x27200000, 0x1000 }, { 0x27220000, 0x1000 },
        { 0x27380000, 0x1000 }, { 0x27D00000, 0x2000 } };
    static const struct { ULONG Pa, Len; } b88[] = {
        { 0xFD58C000, 0x1000 }, { 0xFD5A8000, 0x1000 }, { 0xFD5A4000, 0x1000 }, { 0xFD7C0000, 0x1000 },
        { 0xFD7F0000, 0x1000 }, { 0xFD8D8000, 0x1000 }, { 0xFDD90000, 0x2000 }, { 0xFDE80000, 0x4000 },
        { 0xFDEA0000, 0x4000 }, { 0xFED60000, 0x2000 }, { 0xFED70000, 0x2000 }, { 0xFD5E0000, 0x1000 },
        { 0xFD5E4000, 0x1000 } };

    for (int i = 0; i < nblk; i++)
        free(blk[i].Va);
    nblk = 0;
    nop = 0;
    soc88 = rk3588;
    memset(port, 0, sizeof(port));
    memset(vp_silent, 0, sizeof(vp_silent));
    if (rk3588) {
        for (unsigned i = 0; i < sizeof(b88) / sizeof(b88[0]); i++)
            block_add(b88[i].Pa, b88[i].Len);
        *reg(0xFD8D8000 + 0x290) = (1u << 16) | (1u << 18);
        for (int p = 0; p < 2; p++) {
            port[p].Ctl = p ? 0xFDEA0000 : 0xFDE80000;
            port[p].Phy = p ? 0xFED70000 : 0xFED60000;
            port[p].PhyGrf = p ? 0xFD5E4000 : 0xFD5E0000;
        }
    } else {
        for (unsigned i = 0; i < sizeof(b76) / sizeof(b76[0]); i++)
            block_add(b76[i].Pa, b76[i].Len);
        *reg(0x27380000 + 0x570) = (1u << 11) | (1u << 15);
        *reg(0x27200000 + 0x280) = 1u << 2 | 1u << 8;   /* GPLL and CPLL in normal mode */
        *reg(0x27200000 + 0x1C0) = 198;                 /* GPLL 1188 MHz */
        *reg(0x27200000 + 0x1C4) = 1u << 6 | 2;
        *reg(0x27200000 + 0x1A0) = 250;                 /* CPLL 1000 MHz */
        *reg(0x27200000 + 0x1A4) = 1u << 6 | 3;
        port[0].Ctl = 0x27DA0000;
        port[0].Phy = 0x2B000000;
        port[0].PhyGrf = 0x26032000;
    }
}

/* ---- monitors ---- */
static void edid_sum(UCHAR *B)
{
    UCHAR s = 0;

    for (int i = 0; i < 127; i++)
        s = (UCHAR)(s + B[i]);
    B[127] = (UCHAR)-s;
}

/* 1920x1080 at 60 Hz; Hf: a CEA block with a 600 MHz HF-VSDB, deep colour
 * and 2560x1440 at 100 Hz (a DTD). Serial tells two of a kind apart. */
static ULONG edid_make(UCHAR *E, UCHAR Serial, int Hf)
{
    static const UCHAR head[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
    static const UCHAR dtd1080[18] = { 0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40, 0x58, 0x2C, 0x45, 0x00,
                                       0x58, 0x54, 0x21, 0x00, 0x00, 0x1E };
    UCHAR *c = E + 128;

    memset(E, 0, 256);
    memcpy(E, head, 8);
    E[8] = 0x05; E[9] = 0xE3; E[10] = 0x03; E[11] = 0x27;
    E[12] = Serial;
    E[16] = 1; E[17] = 33; E[18] = 1; E[19] = 3; E[20] = 0x80; E[21] = 60; E[22] = 34; E[23] = 120; E[24] = 0x2A;
    memcpy(E + 54, dtd1080, 18);
    for (int i = 72; i < 126; i += 18)
        E[i + 3] = 0x10;
    E[126] = 1;
    c[0] = 2;
    c[1] = 3;
    c[3] = 0x40;                                        /* basic audio */
    {
        int n = 4;
        static const UCHAR vsdb[] = { 0x67, 0x03, 0x0C, 0x00, 0x10, 0x00, 0x30, 0x3C };  /* 10, 12 bits, 300 MHz */
        static const UCHAR hf[] = { 0x67, 0xD8, 0x5D, 0xC4, 0x01, 0x78, 0x80, 0x00 };    /* 600 MHz, SCDC */
        static const UCHAR vics[] = { 0x43, 0x10, 0x04, 0x61 };                         /* 16, 4, 97 (2160p60) */
        memcpy(c + n, vics, sizeof(vics)); n += sizeof(vics);
        memcpy(c + n, vsdb, sizeof(vsdb)); n += sizeof(vsdb);
        if (Hf) {
            memcpy(c + n, hf, sizeof(hf));
            n += sizeof(hf);
        }
        c[2] = (UCHAR)n;
    }
    edid_sum(E);
    edid_sum(c);
    return 256;
}

static MW_TIMING timing(int w, int h, int khz, int hfp, int hs, int ht, int vfp, int vs, int vt, int vic)
{
    MW_TIMING t;

    memset(&t, 0, sizeof(t));
    t.Clock = khz;
    t.HDisplay = w; t.HSyncStart = w + hfp; t.HSyncEnd = w + hfp + hs; t.HTotal = ht;
    t.VDisplay = h; t.VSyncStart = h + vfp; t.VSyncEnd = h + vfp + vs; t.VTotal = vt;
    t.PHSync = t.PVSync = 1;
    t.Vic = vic;
    return t;
}
#define T1080  timing(1920, 1080, 148500, 88, 44, 2200, 4, 5, 1125, 16)
#define T720   timing(1280, 720, 74250, 110, 40, 1650, 5, 5, 750, 4)
#define T2160  timing(3840, 2160, 594000, 176, 88, 4400, 8, 10, 2250, 97)
#define T2160L timing(3840, 2160, 297000, 176, 88, 4400, 8, 10, 2250, 95)

SIZE_T RtlCompareMemory(const void *a, const void *b, SIZE_T n)
{
    SIZE_T i = 0;

    while (i < n && ((const UCHAR *)a)[i] == ((const UCHAR *)b)[i])
        i++;
    return i;
}

/* Two forms are used: "%ws_%ws" and "H%u_%ws". */
void RtlInitEmptyUnicodeString(PUNICODE_STRING s, WCHAR *b, USHORT n)
{
    s->Buffer = b;
    s->Length = 0;
    s->MaximumLength = n;
}
#include <stdarg.h>
NTSTATUS RtlUnicodeStringPrintf(PUNICODE_STRING s, PCWSTR f, ...)
{
    va_list ap;
    int n = 0, max = s->MaximumLength / sizeof(WCHAR) - 1;

    va_start(ap, f);
    for (; *f && n < max; f++) {
        if (f[0] == '%' && f[1] == 'w' && f[2] == 's') {
            PCWSTR a = va_arg(ap, PCWSTR);
            while (*a && n < max)
                s->Buffer[n++] = *a++;
            f += 2;
        } else if (f[0] == '%' && f[1] == 'u') {
            s->Buffer[n++] = (WCHAR)('0' + va_arg(ap, ULONG) % 10);
            f++;
        } else {
            s->Buffer[n++] = *f;
        }
    }
    s->Buffer[n] = 0;
    va_end(ap);
    return STATUS_SUCCESS;
}

#define READ_REGISTER_ULONG w_rd
#define WRITE_REGISTER_ULONG w_wr
#define KeStallExecutionProcessor w_us
