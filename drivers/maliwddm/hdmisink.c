/*
 * hdmisink.c - HdmiAudioJack: tell the HDMI audio driver (woa-rockchip
 * csaudiork3x) whether a monitor is on HDMI, whether it takes audio, and
 * its name and ELD, through the callback object \Callback\RkHdmiSink0
 * (rk_hdmi_sink.h). Windows then shows the HDMI audio endpoint unplugged
 * while nothing is there and names it after the monitor (Microsoft Learn:
 * KSPROPERTY_JACK_DESCRIPTION, KSPROPERTY_JACK_SINK_INFO).
 *
 * The ELD is mainline drm_edid.c drm_edid_to_eld() (sink_calc.h). The
 * state is built in the poll thread (MwSinkPoll, every poll: a cheap
 * comparison, a notify only on a change) and sent from there at
 * PASSIVE_LEVEL with no lock held. The QUERY answer is a copy under a
 * spin lock.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "maliwddm.h"

static CALLBACK_FUNCTION SinkCallback;

static VOID SinkCallback(_In_opt_ PVOID Context, _In_opt_ PVOID Code, _In_opt_ PVOID Arg)
{
    MW_ADAPTER *A = (MW_ADAPTER *)Context;
    RK_HDMI_SINK_STATE *q = (RK_HDMI_SINK_STATE *)Arg;
    RK_HDMI_SINK_STATE s;
    MW_HDMI *H;
    ULONG port, size;
    KIRQL irql;

    /* Up to DISPATCH_LEVEL, in the caller's thread (Microsoft Learn,
     * ExNotifyCallback): a spin lock and a copy, nothing else. CHANGED is
     * our own. q is the other driver's memory: Port and Size are read
     * once, and an asker of a later version (a longer struct) gets the
     * part this version knows. */
    if (A == NULL || Code != RK_HDMI_SINK_QUERY || q == NULL)
        return;
    H = &A->Hdmi;
    size = q->Size;
    port = q->Port;
    if (size < RK_HDMI_SINK_SIZE_V1 || port >= ARRAYSIZE(H->SinkPub))
        return;
    KeAcquireSpinLock(&H->SinkLock, &irql);
    s = H->SinkPub[port];
    KeReleaseSpinLock(&H->SinkLock, irql);
    if (s.Version != 0) {
        s.Size = sizeof(s);
        s.Port = port;
        RtlCopyMemory(q, &s, sizeof(s));
    }
    InterlockedIncrement((volatile LONG *)&H->SinkQueries);
}

/* From MwHpdStart, before the poll thread. HdmiAudioJack (default 0
 * until it has run on a board): 0 publishes nothing, and the audio endpoint
 * stays connected as before. csaudiork3x's HdmiJack must be 1 too. */
void MwSinkOpen(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    NTSTATUS st;

    /* A second start without a stop: the registration of the first
     * stays, a second one would never be taken back. */
    if (H->SinkObj != NULL)
        return;
    H->SinkOn = FALSE;
    if (H->R68 || MwSetting(A, L"HdmiAudioJack", 0) == 0) {
        MwLog(A, L"Sink_On", 0);
        return;
    }
    KeInitializeSpinLock(&H->SinkLock);
    RtlZeroMemory(H->SinkPub, sizeof(H->SinkPub));
    H->SinkEdidGen = 0xFFFFFFFFu;               /* the first poll publishes */
    H->SinkPort = 0;
    H->SinkConn = FALSE;
    RtlInitUnicodeString(&name, RK_HDMI_SINK_CALLBACK_NAME);
    InitializeObjectAttributes(&oa, &name, RK_HDMI_SINK_OBJ_ATTRIBUTES, NULL, NULL);
    st = ExCreateCallback(&H->SinkObj, &oa, TRUE, TRUE);
    MwLog(A, L"Sink_Open", (ULONG)st);
    if (!NT_SUCCESS(st)) {
        H->SinkObj = NULL;
        return;
    }
    H->SinkReg = ExRegisterCallback(H->SinkObj, SinkCallback, A);
    if (H->SinkReg == NULL)
        MwLog(A, L"Sink_Open", (ULONG)STATUS_INSUFFICIENT_RESOURCES);   /* CHANGED still goes out, QUERY has no answer */
    H->SinkOn = TRUE;
    MwLog(A, L"Sink_On", 1);
}

void MwSinkClose(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    RK_HDMI_SINK_STATE s;

    if (H->SinkObj == NULL)
        return;
    /* Gone: the audio driver goes back to "unknown" (connected). */
    if (H->SinkReg != NULL) {
        ExUnregisterCallback(H->SinkReg);
        H->SinkReg = NULL;
    }
    RtlZeroMemory(&s, sizeof(s));
    s.Size = sizeof(s);
    for (ULONG p = 0; p < ARRAYSIZE(H->SinkPub); p++) {
        s.Port = p;
        ExNotifyCallback(H->SinkObj, RK_HDMI_SINK_CHANGED, &s);     /* Version 0 */
    }
    ObDereferenceObject(H->SinkObj);
    H->SinkObj = NULL;
    H->SinkOn = FALSE;
}

/* The state of Port from the EDID (StateLock) and Connected. */
static void Build(MW_ADAPTER *A, ULONG Port, BOOLEAN Connected, RK_HDMI_SINK_STATE *S)
{
    MW_HDMI *H = &A->Hdmi;
    /* Displays4: each port has its own (hdmiport.c). */
    const UCHAR *edid = H->Four ? H->Port[Port].Edid : H->Edid;
    const ULONG *size = H->Four ? &H->Port[Port].EdidSize : &H->EdidSize;
    MW_ELD_INFO in;
    UCHAR eld[MW_ELD_MAX];

    RtlZeroMemory(S, sizeof(*S));
    S->Size = sizeof(*S);
    S->Version = RK_HDMI_SINK_VERSION;
    S->Port = Port;
    S->Connected = Connected;
    if (!Connected)
        return;
    KeWaitForSingleObject(&H->StateLock, Executive, KernelMode, FALSE, NULL);
    if (*size >= 128) {
        const UCHAR *e = edid;
        S->EdidValid = 1;
        S->ManufacturerId = (USHORT)(e[8] | e[9] << 8);
        S->ProductId = (USHORT)(e[10] | e[11] << 8);
        S->Serial = (ULONG)e[12] | (ULONG)e[13] << 8 | (ULONG)e[14] << 16 | (ULONG)e[15] << 24;
        S->EldSize = MwEldFromEdid(e, *size, 0, eld, &in);
        RtlCopyMemory(S->Eld, eld, sizeof(S->Eld));
        RtlCopyMemory(S->Name, in.Name, min(sizeof(S->Name), sizeof(in.Name)));
        S->Name[sizeof(S->Name) - 1] = 0;
        S->Audio = MwEldAudio(&in) ? 1 : 0;
        S->AiCapable = in.Ai;
        S->AudioLatencyMs = in.AudioLatencyMs;
    } else {
        S->Audio = 1;                           /* no EDID: unknown, keep the endpoint */
    }
    KeReleaseMutex(&H->StateLock, FALSE);
}

static void Publish(MW_ADAPTER *A, const RK_HDMI_SINK_STATE *In)
{
    MW_HDMI *H = &A->Hdmi;
    RK_HDMI_SINK_STATE s = *In;
    KIRQL irql;

    KeAcquireSpinLock(&H->SinkLock, &irql);
    s.Generation = H->SinkPub[s.Port].Generation + 1;
    H->SinkPub[s.Port] = s;
    KeReleaseSpinLock(&H->SinkLock, irql);
    ExNotifyCallback(H->SinkObj, RK_HDMI_SINK_CHANGED, &s);
    H->SinkNotifies++;
    /* Sink_State: port | connected << 4 | audio << 5 | EDID << 6 | SADs
     * << 8 | ELD bytes << 16. */
    MwLog(A, L"Sink_State", s.Port | s.Connected << 4 | s.Audio << 5 | s.EdidValid << 6 |
                                ((s.Eld[5] >> 4) & 0xF) << 8 | s.EldSize << 16);
    MwLog(A, L"Sink_Id", (ULONG)s.ManufacturerId << 16 | s.ProductId);
    MwLog(A, L"Sink_Notifies", H->SinkNotifies);
    MwLog(A, L"Sink_Queries", H->SinkQueries);
}

/* The poll thread, every poll, after the HPD handling. */
void MwSinkPoll(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    RK_HDMI_SINK_STATE s;
    ULONG port = H->R88 ? H->R88Port : 0;
    BOOLEAN conn = H->Connected;

    if (!H->SinkOn || H->SinkObj == NULL)
        return;
    if (H->Four) {
        for (ULONG p = 0; p < 2; p++) {
            MW_HDMI_PORT *P = &H->Port[p];
            ULONG gen = P->EdidGen;

            conn = P->Started && P->Plug.Told;
            if (conn == P->SinkConn && gen == P->SinkEdidGen)
                continue;
            P->SinkConn = conn;
            P->SinkEdidGen = gen;
            Build(A, p, conn, &s);
            Publish(A, &s);
        }
        return;
    }
    if (port >= ARRAYSIZE(H->SinkPub))
        return;
    if (conn == H->SinkConn && port == H->SinkPort && H->EdidGen == H->SinkEdidGen)
        return;
    /* RK3588: the driver moved to the other HDMI port, the old one has
     * nothing now. */
    if (port != H->SinkPort && H->SinkPort < ARRAYSIZE(H->SinkPub) && H->SinkPub[H->SinkPort].Connected) {
        Build(A, H->SinkPort, FALSE, &s);
        Publish(A, &s);
    }
    H->SinkConn = conn;
    H->SinkPort = port;
    H->SinkEdidGen = H->EdidGen;
    Build(A, port, conn, &s);
    Publish(A, &s);
}
