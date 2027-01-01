/*
 * ddcci.c - DdcCi: DDC/CI to an HDMI monitor, so that the Windows monitor
 * configuration API (dxva2 GetMonitorBrightness / SetMonitorBrightness,
 * SetVCPFeature) reaches it. Microsoft Learn: DXGK_I2C_INTERFACE,
 * DXGKDDI_I2C_TRANSMIT_DATA_TO_DISPLAY, DXGKDDI_I2C_RECEIVE_DATA_FROM_DISPLAY;
 * the VESA DDC/CI standard; the I2C-bus specification (UM10204) for the
 * timing.
 *
 * Why the pins and not the controller: the DW-HDMI-QP I2C master (mainline
 * dw-hdmi-qp.c dw_hdmi_qp_i2c_read/_write, and the RK3576 TRM's
 * I2CM_INTERFACE_CONTROL0) always sends a register address after the
 * slave address, one register per operation. DDC/CI needs a plain write of
 * up to 64 bytes and a plain read of up to 131 in one transaction, which
 * that master cannot produce. So the two DDC pins are switched to GPIO for
 * the transaction and driven open-drain (output low, or input and the
 * monitor's pull-up), at about 100 kHz with clock stretching, and then
 * switched back to the HDMI function and the controller's I2C master reset.
 *
 * Which pins: the candidate (sink_calc.h MwDdcPinTable, from mainline's
 * pinctrl dtsi) whose two muxes read back as the HDMI DDC function now,
 * i.e. what the firmware set. None: the interface answers
 * STATUS_GRAPHICS_I2C_NOT_SUPPORTED and nothing is written.
 *
 * Everything runs under HwLock, the lock the EDID and SCDC reads and the
 * mode sets take, so the controller never uses the bus while it is ours.
 * Only address 0x37 (0x6E/0x6F) is allowed: never EDID, segment, SCDC or
 * HDCP.
 *
 * DdcCi (default 0): 0 the interface is refused as before; 1 it is
 * offered on the RK3576 and RK3588 HDMI outputs. Trace: Ddc_Pins
 * (candidate | port << 8, 0xFF none), Ddc_Xfers, Ddc_Fails, Ddc_Last
 * (NTSTATUS), Ddc_StretchMaxUs.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "maliwddm.h"

/* GUID_DEVINTERFACE_I2C {2564AA4F-DDDB-4495-B497-6AD4A84163D7} (dispmprt.h),
 * a copy so that no INITGUID is needed. */
static const GUID DdcI2cGuid = { 0x2564AA4F, 0xDDDB, 0x4495, { 0xB4, 0x97, 0x6A, 0xD4, 0xA8, 0x41, 0x63, 0xD7 } };

#define DDC_HALF_US         5       /* 100 kHz: tLOW 4.7 us, tHIGH 4.0 us */
#define DDC_STRETCH_US      10000   /* a monitor may hold SCL low this long */
#define DDC_MAX_PINS        8

typedef struct _DDC_BUS {
    MW_ADAPTER *A;
    PUCHAR MuxScl, MuxSda, GpScl, GpSda;     /* mapped pages, NULL none */
    ULONG OffMuxScl, OffMuxSda, OffGpScl, OffGpSda;
    MW_DDC_PINS P;
    ULONG SaveDrScl, SaveDrSda, SaveDdrScl, SaveDdrSda;
    BOOLEAN Muxed;
    ULONG StretchMax;
} DDC_BUS;

static __inline ULONG Rd(PUCHAR B, ULONG Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(B + Off));
}

static __inline void Wr(PUCHAR B, ULONG Off, ULONG V)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(B + Off), V);
}

static PUCHAR MapPage(ULONG Pa, ULONG *Off)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = Pa & ~(ULONG)(PAGE_SIZE - 1);
    *Off = Pa & (PAGE_SIZE - 1);
    return (PUCHAR)MmMapIoSpaceEx(p, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
}

static void Unmap(PUCHAR *Va)
{
    if (*Va != NULL) {
        MmUnmapIoSpace(*Va, PAGE_SIZE);
        *Va = NULL;
    }
}

static void BusUnmap(DDC_BUS *B)
{
    Unmap(&B->MuxScl);
    Unmap(&B->MuxSda);
    Unmap(&B->GpScl);
    Unmap(&B->GpSda);
}

static BOOLEAN BusMap(DDC_BUS *B, const MW_DDC_PINS *P)
{
    B->P = *P;
    B->MuxScl = MapPage(P->Scl.IomuxPa, &B->OffMuxScl);
    B->MuxSda = MapPage(P->Sda.IomuxPa, &B->OffMuxSda);
    B->GpScl = MapPage(P->Scl.GpioPa, &B->OffGpScl);
    B->GpSda = MapPage(P->Sda.GpioPa, &B->OffGpSda);
    if (B->MuxScl == NULL || B->MuxSda == NULL || B->GpScl == NULL || B->GpSda == NULL) {
        BusUnmap(B);
        return FALSE;
    }
    return TRUE;
}

static ULONG MuxOf(PUCHAR Va, ULONG Off, ULONG Shift)
{
    return (Rd(Va, Off) >> Shift) & 0xF;
}

/* A GPIO bank answers (gpio-rockchip.c: GPIO_TYPE_V2 has its version at
 * 0x78): its clock is on. */
static BOOLEAN BankAlive(PUCHAR Va, ULONG Off)
{
    ULONG v = Rd(Va, (Off & ~0xFFFu) + 0x78);
    return v != 0 && v != 0xFFFFFFFFu;
}

/* The candidate for Port whose muxes are the HDMI function now. */
static BOOLEAN FindPins(MW_ADAPTER *A, ULONG Port, DDC_BUS *B)
{
    MW_DDC_PINS t[DDC_MAX_PINS];
    ULONG n = MwDdcPinTable(A->Hdmi.R88 ? 1 : 0, t, DDC_MAX_PINS);

    for (ULONG i = 0; i < n; i++) {
        if (t[i].Port != Port)
            continue;
        if (!BusMap(B, &t[i]))
            continue;
        if (MuxOf(B->MuxScl, B->OffMuxScl, t[i].Scl.IomuxShift) == t[i].Func &&
            MuxOf(B->MuxSda, B->OffMuxSda, t[i].Sda.IomuxShift) == t[i].Func &&
            BankAlive(B->GpScl, B->OffGpScl) && BankAlive(B->GpSda, B->OffGpSda)) {
            if (!A->Hdmi.DdcProbed || A->Hdmi.DdcPinIdx != (LONG)(i | Port << 8)) {
                A->Hdmi.DdcProbed = TRUE;
                A->Hdmi.DdcPinIdx = (LONG)(i | Port << 8);
                MwLog(A, L"Ddc_Pins", i | Port << 8);
            }
            return TRUE;
        }
        BusUnmap(B);
    }
    if (!A->Hdmi.DdcProbed || A->Hdmi.DdcPinIdx != (LONG)(0xFF | Port << 8)) {
        A->Hdmi.DdcProbed = TRUE;
        A->Hdmi.DdcPinIdx = (LONG)(0xFF | Port << 8);
        MwLog(A, L"Ddc_Pins", 0xFF | Port << 8);
    }
    return FALSE;
}

/* ---- the pins ---- */

static ULONG GpBit(PUCHAR Va, ULONG Off, ULONG Reg, ULONG Bit)
{
    return (Rd(Va, MwGpioHalf((Off & ~0xFFFu) + Reg, Bit)) >> (Bit % 16)) & 1;
}

static void GpSet(PUCHAR Va, ULONG Off, ULONG Reg, ULONG Bit, ULONG V)
{
    Wr(Va, MwGpioHalf((Off & ~0xFFFu) + Reg, Bit), MwGpioWord(Bit, V));
}

static __inline void SclLow(DDC_BUS *B)  { GpSet(B->GpScl, B->OffGpScl, MW_GPIO_DDR_L, B->P.Scl.Bit, 1); }
static __inline void SdaLow(DDC_BUS *B)  { GpSet(B->GpSda, B->OffGpSda, MW_GPIO_DDR_L, B->P.Sda.Bit, 1); }
static __inline void SdaRel(DDC_BUS *B)  { GpSet(B->GpSda, B->OffGpSda, MW_GPIO_DDR_L, B->P.Sda.Bit, 0); }

static __inline ULONG SclIn(DDC_BUS *B)
{
    return (Rd(B->GpScl, (B->OffGpScl & ~0xFFFu) + MW_GPIO_EXT) >> B->P.Scl.Bit) & 1;
}

static __inline ULONG SdaIn(DDC_BUS *B)
{
    return (Rd(B->GpSda, (B->OffGpSda & ~0xFFFu) + MW_GPIO_EXT) >> B->P.Sda.Bit) & 1;
}

static __inline void Half(void)
{
    KeStallExecutionProcessor(DDC_HALF_US);
}

/* Release SCL and wait while the monitor stretches the clock. */
static BOOLEAN SclRel(DDC_BUS *B)
{
    ULONG us = 0;

    GpSet(B->GpScl, B->OffGpScl, MW_GPIO_DDR_L, B->P.Scl.Bit, 0);
    while (!SclIn(B)) {
        if (us >= DDC_STRETCH_US)
            return FALSE;
        KeStallExecutionProcessor(2);
        us += 2;
    }
    if (us > B->StretchMax)
        B->StretchMax = us;
    return TRUE;
}

/* Take the pins: both inputs with DR 0 (so that "output" means low), then
 * the mux to GPIO (function 0). Nothing is driven yet. */
static void BusEnter(DDC_BUS *B)
{
    B->SaveDrScl = GpBit(B->GpScl, B->OffGpScl, MW_GPIO_DR_L, B->P.Scl.Bit);
    B->SaveDrSda = GpBit(B->GpSda, B->OffGpSda, MW_GPIO_DR_L, B->P.Sda.Bit);
    B->SaveDdrScl = GpBit(B->GpScl, B->OffGpScl, MW_GPIO_DDR_L, B->P.Scl.Bit);
    B->SaveDdrSda = GpBit(B->GpSda, B->OffGpSda, MW_GPIO_DDR_L, B->P.Sda.Bit);
    GpSet(B->GpScl, B->OffGpScl, MW_GPIO_DDR_L, B->P.Scl.Bit, 0);
    GpSet(B->GpSda, B->OffGpSda, MW_GPIO_DDR_L, B->P.Sda.Bit, 0);
    GpSet(B->GpScl, B->OffGpScl, MW_GPIO_DR_L, B->P.Scl.Bit, 0);
    GpSet(B->GpSda, B->OffGpSda, MW_GPIO_DR_L, B->P.Sda.Bit, 0);
    Wr(B->MuxScl, B->OffMuxScl, MwIomuxWord(B->P.Scl.IomuxShift, 0));
    Wr(B->MuxSda, B->OffMuxSda, MwIomuxWord(B->P.Sda.IomuxShift, 0));
    B->Muxed = TRUE;
    Half();
}

/* Give them back: released, the HDMI function, GPIO registers as found. */
static void BusLeave(DDC_BUS *B)
{
    if (!B->Muxed)
        return;
    GpSet(B->GpScl, B->OffGpScl, MW_GPIO_DDR_L, B->P.Scl.Bit, 0);
    GpSet(B->GpSda, B->OffGpSda, MW_GPIO_DDR_L, B->P.Sda.Bit, 0);
    Half();
    Wr(B->MuxScl, B->OffMuxScl, MwIomuxWord(B->P.Scl.IomuxShift, B->P.Func));
    Wr(B->MuxSda, B->OffMuxSda, MwIomuxWord(B->P.Sda.IomuxShift, B->P.Func));
    GpSet(B->GpScl, B->OffGpScl, MW_GPIO_DR_L, B->P.Scl.Bit, B->SaveDrScl);
    GpSet(B->GpSda, B->OffGpSda, MW_GPIO_DR_L, B->P.Sda.Bit, B->SaveDrSda);
    GpSet(B->GpScl, B->OffGpScl, MW_GPIO_DDR_L, B->P.Scl.Bit, B->SaveDdrScl);
    GpSet(B->GpSda, B->OffGpSda, MW_GPIO_DDR_L, B->P.Sda.Bit, B->SaveDdrSda);
    B->Muxed = FALSE;
}

/* A slave holding SDA low (a transfer cut short): up to nine clocks until
 * it lets go (UM10204 3.1.16). */
static BOOLEAN BusClear(DDC_BUS *B)
{
    if (!SclRel(B))
        return FALSE;
    for (ULONG i = 0; i < 9 && !SdaIn(B); i++) {
        SclLow(B);
        Half();
        if (!SclRel(B))
            return FALSE;
        Half();
    }
    return SdaIn(B) != 0;
}

static BOOLEAN Start(DDC_BUS *B)
{
    SdaRel(B);
    if (!SclRel(B))
        return FALSE;
    Half();
    if (!SdaIn(B))
        return FALSE;
    SdaLow(B);
    Half();
    SclLow(B);
    Half();
    return TRUE;
}

static void Stop(DDC_BUS *B)
{
    SdaLow(B);
    Half();
    (void)SclRel(B);
    Half();
    SdaRel(B);
    Half();
}

/* 1: ACK, 0: NACK, -1: SCL stuck. */
static int WriteByte(DDC_BUS *B, UCHAR V)
{
    int ack;

    for (int i = 7; i >= 0; i--) {
        if ((V >> i) & 1)
            SdaRel(B);
        else
            SdaLow(B);
        Half();
        if (!SclRel(B))
            return -1;
        Half();
        SclLow(B);
    }
    SdaRel(B);
    Half();
    if (!SclRel(B))
        return -1;
    Half();
    ack = SdaIn(B) ? 0 : 1;
    SclLow(B);
    return ack;
}

static BOOLEAN ReadByte(DDC_BUS *B, UCHAR *V, BOOLEAN Ack)
{
    UCHAR v = 0;

    SdaRel(B);
    for (int i = 0; i < 8; i++) {
        Half();
        if (!SclRel(B))
            return FALSE;
        Half();
        v = (UCHAR)(v << 1 | SdaIn(B));
        SclLow(B);
    }
    if (Ack)
        SdaLow(B);
    Half();
    if (!SclRel(B))
        return FALSE;
    Half();
    SclLow(B);
    SdaRel(B);
    *V = v;
    return TRUE;
}

/* ---- the DDIs ---- */

/* The HDMI port behind a target, or FALSE (the panel, DP). */
static NTSTATUS Target(MW_ADAPTER *A, D3DDDI_VIDEO_PRESENT_TARGET_ID Tgt, ULONG Addr, ULONG *Port)
{
    MW_HDMI *H = &A->Hdmi;

    /* Displays4: a target per port (hdmiport.c). */
    if (H->Four && H->DdcCiOn) {
        for (ULONG p = 0; p < 2; p++)
            if (H->Port[p].Started && H->Port[p].Child == Tgt) {
                if (MwDdcCiAddr(Addr) == 0)
                    return STATUS_INVALID_PARAMETER;
                *Port = p;
                return H->Port[p].Plug.Told ? STATUS_SUCCESS : STATUS_GRAPHICS_MONITOR_NOT_CONNECTED;
            }
        return STATUS_GRAPHICS_I2C_NOT_SUPPORTED;
    }
    if (!H->DdcCiOn || !H->Started || !H->Expose || H->R68 || MwOutOfChild(A, Tgt) != MW_OUT_HDMI0)
        return STATUS_GRAPHICS_I2C_NOT_SUPPORTED;
    if (MwDdcCiAddr(Addr) == 0)
        return STATUS_INVALID_PARAMETER;
    if (!H->Connected)
        return STATUS_GRAPHICS_MONITOR_NOT_CONNECTED;
    *Port = H->R88 ? H->R88Port : 0;
    return STATUS_SUCCESS;
}

/* Whole transaction under HwLock (Displays4: the port's Lock): Read FALSE writes Len bytes from Buf;
 * Read TRUE reads into Buf, Len bytes or, with LenFromDevice, as many as
 * the second byte says (STATUS_BUFFER_TOO_SMALL above Len). */
static NTSTATUS Xfer(MW_ADAPTER *A, ULONG Port, BOOLEAN Read, BOOLEAN LenFromDevice, UCHAR *Buf, ULONG Len)
{
    MW_HDMI *H = &A->Hdmi;
    PKMUTEX lock = H->Four ? &H->Port[Port].Lock : &H->HwLock;
    DDC_BUS b;
    NTSTATUS st = STATUS_SUCCESS;
    int r;

    RtlZeroMemory(&b, sizeof(b));
    b.A = A;
    KeWaitForSingleObject(lock, Executive, KernelMode, FALSE, NULL);
    if (!H->Four && (H->Busy || (H->R88 && H->R88Port != Port))) {
        st = STATUS_GRAPHICS_I2C_NOT_SUPPORTED;
        goto done;
    }
    if (!FindPins(A, Port, &b)) {
        st = STATUS_GRAPHICS_I2C_NOT_SUPPORTED;
        goto done;
    }
    BusEnter(&b);
    if (!BusClear(&b) || !Start(&b)) {
        st = STATUS_GRAPHICS_I2C_DEVICE_DOES_NOT_EXIST;
        goto unmux;
    }
    r = WriteByte(&b, (UCHAR)(MW_DDCCI_ADDR << 1 | (Read ? 1 : 0)));
    if (r != 1) {
        st = STATUS_GRAPHICS_I2C_DEVICE_DOES_NOT_EXIST;
        goto stop_bus;
    }
    if (!Read) {
        for (ULONG i = 0; i < Len; i++) {
            if (WriteByte(&b, Buf[i]) != 1) {
                st = STATUS_GRAPHICS_I2C_ERROR_TRANSMITTING_DATA;
                break;
            }
        }
    } else {
        ULONG total = Len;
        for (ULONG i = 0; i < total; i++) {
            BOOLEAN more;
            UCHAR dummy;
            if (LenFromDevice && i == 2) {
                total = MwDdcCiReplyLen(Buf[1]);
                if (total > Len) {
                    (void)ReadByte(&b, &dummy, FALSE);
                    st = STATUS_BUFFER_TOO_SMALL;
                    break;
                }
            }
            more = (i + 1 < total) || (LenFromDevice && i < 2);
            if (!ReadByte(&b, &Buf[i], more)) {
                st = STATUS_GRAPHICS_I2C_ERROR_RECEIVING_DATA;
                break;
            }
        }
    }
stop_bus:
    Stop(&b);
unmux:
    BusLeave(&b);
    if (H->Four)
        MwHdmiPortDdcReset(A, Port);
    else
        MwHdmiDdcReset(A);
done:
    BusUnmap(&b);
    if (b.StretchMax > H->DdcStretchMax)
        H->DdcStretchMax = b.StretchMax;
    KeReleaseMutex(lock, FALSE);
    return st;
}

static void Count(MW_ADAPTER *A, NTSTATUS St)
{
    MW_HDMI *H = &A->Hdmi;

    H->DdcXfers++;
    if (!NT_SUCCESS(St))
        H->DdcFails++;
    MwLog(A, L"Ddc_Xfers", H->DdcXfers);
    MwLog(A, L"Ddc_Fails", H->DdcFails);
    if ((ULONG)St != H->DdcLastStatus) {
        H->DdcLastStatus = (ULONG)St;
        MwLog(A, L"Ddc_Last", (ULONG)St);
    }
    MwLog(A, L"Ddc_StretchMaxUs", H->DdcStretchMax);
}

static NTSTATUS APIENTRY DdcTransmit(PVOID Context, D3DDDI_VIDEO_PRESENT_TARGET_ID Tgt, ULONG Addr, ULONG Len,
                                     CONST VOID *Data)
{
    MW_ADAPTER *A = (MW_ADAPTER *)Context;
    UCHAR buf[MW_DDCCI_MAX_WRITE];
    ULONG port;
    NTSTATUS st;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Data == NULL || Len == 0 || Len > sizeof(buf))
        return STATUS_INVALID_PARAMETER;
    st = Target(A, Tgt, Addr, &port);
    if (!NT_SUCCESS(st))
        return st;
    RtlCopyMemory(buf, Data, Len);
    st = Xfer(A, port, FALSE, FALSE, buf, Len);
    Count(A, st);
    return st;
}

static NTSTATUS APIENTRY DdcReceive(PVOID Context, D3DDDI_VIDEO_PRESENT_TARGET_ID Tgt, ULONG Addr, ULONG Flags,
                                    ULONG Len, PVOID Data)
{
    MW_ADAPTER *A = (MW_ADAPTER *)Context;
    UCHAR buf[256];
    BOOLEAN fromDev = (Flags & DXGKMDT_I2C_DEVICE_TRANSMITS_DATA_LENGTH) != 0;
    ULONG n, port;
    NTSTATUS st;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Data == NULL || Len == 0)
        return STATUS_INVALID_PARAMETER;
    if (fromDev && Len < 3)
        return STATUS_BUFFER_TOO_SMALL;
    st = Target(A, Tgt, Addr, &port);
    if (!NT_SUCCESS(st))
        return st;
    n = min(Len, (ULONG)sizeof(buf));
    RtlZeroMemory(buf, sizeof(buf));
    st = Xfer(A, port, TRUE, fromDev, buf, n);
    if (NT_SUCCESS(st))
        RtlCopyMemory(Data, buf, n);
    Count(A, st);
    return st;
}

static VOID DdcReference(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
}

/* GUID_DEVINTERFACE_I2C, version 1, when DdcCi is set. Version 2 (one
 * call for a write and its read) is not offered: dxgkrnl falls back to
 * version 1. */
NTSTATUS MwDdcCiQueryInterface(MW_ADAPTER *A, PQUERY_INTERFACE Qi)
{
    MW_HDMI *H = &A->Hdmi;
    DXGK_I2C_INTERFACE *i;

    if (Qi == NULL || Qi->InterfaceType == NULL || Qi->Interface == NULL ||
        RtlCompareMemory(Qi->InterfaceType, &DdcI2cGuid, sizeof(GUID)) != sizeof(GUID))
        return STATUS_NOT_SUPPORTED;
    /* dxgkrnl asks once, before the adapter starts: Level and R68 are not known
     * yet. Target() looks at the outputs at each transfer. */
    H->DdcCiOn = MwSetting(A, L"DdcCi", 0) != 0;
    MwLog(A, L"Ddc_On", H->DdcCiOn);
    if (!H->DdcCiOn)
        return STATUS_NOT_SUPPORTED;
    if (Qi->Version < DXGK_I2C_INTERFACE_VERSION_1 || Qi->Size < sizeof(*i))
        return STATUS_NOT_SUPPORTED;
    i = (DXGK_I2C_INTERFACE *)Qi->Interface;
    RtlZeroMemory(i, sizeof(*i));
    i->Size = sizeof(*i);
    i->Version = DXGK_I2C_INTERFACE_VERSION_1;
    i->Context = A;
    i->InterfaceReference = DdcReference;
    i->InterfaceDereference = DdcReference;
    i->DxgkDdiI2CTransmitDataToDisplay = DdcTransmit;
    i->DxgkDdiI2CReceiveDataFromDisplay = DdcReceive;
    MwLog(A, L"Ddc_Interface", 1);
    return STATUS_SUCCESS;
}
