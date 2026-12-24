/*
 * rk_hdmi_sink.h - what the display driver (maliwddm) tells an HDMI audio
 * driver (woa-rockchip csaudiork3x) about the monitor on an HDMI port,
 * through the named callback object \Callback\RkHdmiSink0. woa-rockchip
 * keeps a copy (drivers/include/rk_hdmi_sink.h); keep the two identical.
 *
 * Both sides open it with ExCreateCallback(Create TRUE, AllowMultiple
 * TRUE) and RK_HDMI_SINK_OBJ_ATTRIBUTES (OBJ_PERMANENT: see
 * rk_usbc_port.h, the name must outlive the handle ExCreateCallback
 * closes). Either side may start first. Arg1 is the code:
 *
 *   CHANGED  Arg2: const RK_HDMI_SINK_STATE *. maliwddm, from its poll
 *            thread at PASSIVE_LEVEL, after a debounced plug or unplug,
 *            a new EDID, or (RK3588) a move to the other HDMI port: one
 *            call per port whose state changed. Copy it. Version 0:
 *            the display driver stopped, back to "unknown".
 *   QUERY    Arg2: RK_HDMI_SINK_STATE * with Size and Port set by the
 *            caller, at PASSIVE_LEVEL. maliwddm fills it (Version != 0)
 *            if it runs and publishes that port; Version stays 0 if not.
 *
 * Nobody answering (an older maliwddm, HdmiHpd 0, HdmiAudioJack 0) means
 * "unknown": the audio driver keeps the endpoint connected, as before.
 *
 * Rules for both sides:
 *  - ExNotifyCallback calls at the notifier's IRQL, up to DISPATCH_LEVEL,
 *    in the notifier's thread. A callback routine and what it touches are
 *    not paged; it copies under a spin lock and leaves the rest to a work
 *    item at PASSIVE_LEVEL, held by rundown protection until the close.
 *  - Close: ExUnregisterCallback first (it waits for a call in progress),
 *    then wait for the work item, then free.
 *  - Versions: a later version only adds fields at the end and raises
 *    Size. A receiver takes anything of RK_HDMI_SINK_SIZE_V1 bytes or more
 *    and copies no more than it knows (RkHdmiSinkTake); what is shorter is
 *    not for it. Version 0 is "nobody", never a format.
 *  - An answer to QUERY can arrive after a later CHANGED: the older
 *    Generation loses (RkHdmiSinkNewer).
 *
 * Connected is the display driver's debounced HPD (what Windows was told
 * of the HDMI child). Audio: the sink can take audio, an HDMI VSDB and
 * basic audio or a short audio descriptor in the EDID's CEA blocks; TRUE
 * when the EDID could not be read (unknown is not "no audio"). The ELD is
 * built from the EDID as mainline drm_edid.c drm_edid_to_eld() builds it
 * (layout: include/drm/drm_eld.h, HDA spec section 7.3.3.34).
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#pragma once

#define RK_HDMI_SINK_CALLBACK_NAME  L"\\Callback\\RkHdmiSink0"
#define RK_HDMI_SINK_VERSION        1
#define RK_HDMI_SINK_SIZE_V1        196u    /* sizeof(RK_HDMI_SINK_STATE) of version 1 */
#define RK_HDMI_SINK_OBJ_ATTRIBUTES (OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_PERMANENT)

#define RK_HDMI_SINK_CHANGED        ((PVOID)(ULONG_PTR)1)
#define RK_HDMI_SINK_QUERY          ((PVOID)(ULONG_PTR)2)

#define RK_HDMI_SINK_PORT_HDMI0     0
#define RK_HDMI_SINK_PORT_HDMI1     1   /* RK3588 */
#define RK_HDMI_SINK_PORT_DP0       2   /* RK3588 USB-C DP: not published yet */
#define RK_HDMI_SINK_PORTS          3

#define RK_HDMI_SINK_ELD_MAX        128
#define RK_HDMI_SINK_NAME_MAX       14  /* EDID monitor name: up to 13 characters and a NUL */

typedef struct _RK_HDMI_SINK_STATE {
    ULONG Size;             /* sizeof(RK_HDMI_SINK_STATE), set by whoever fills it in */
    ULONG Version;          /* RK_HDMI_SINK_VERSION; 0: nobody answered */
    ULONG Generation;       /* +1 on every change of this port */
    ULONG Port;             /* RK_HDMI_SINK_PORT_* */
    ULONG Connected;        /* a monitor is there */
    ULONG Audio;            /* it takes audio (see above) */
    ULONG EdidValid;        /* the fields below come from an EDID */
    USHORT ManufacturerId;  /* EDID bytes 8..9, as KSJACK_SINK_INFORMATION wants it (byte 8 in bits 7:0) */
    USHORT ProductId;       /* EDID bytes 10..11, little-endian */
    ULONG Serial;           /* EDID bytes 12..15, little-endian */
    ULONG AudioLatencyMs;   /* HDMI VSDB progressive audio latency, 0 unknown */
    ULONG HdcpCapable;      /* always 0: no HDCP */
    ULONG AiCapable;        /* HDMI VSDB Supports_AI */
    ULONG EldSize;          /* bytes of Eld used */
    UCHAR Eld[RK_HDMI_SINK_ELD_MAX];
    CHAR  Name[RK_HDMI_SINK_NAME_MAX];  /* ASCII, NUL-terminated, "" none */
} RK_HDMI_SINK_STATE;

/* What a receiver does with an Arg2: FALSE, not for it (too short, another
 * port). Out is a full, bounded copy. Any IRQL; In belongs to the other
 * driver, its Size is read once. */
static __inline int RkHdmiSinkTake(const RK_HDMI_SINK_STATE *In, ULONG Port, RK_HDMI_SINK_STATE *Out)
{
    const UCHAR *s = (const UCHAR *)In;
    UCHAR *d = (UCHAR *)Out;
    ULONG size, n, i;

    if (In == 0)
        return 0;
    size = In->Size;
    if (size < RK_HDMI_SINK_SIZE_V1 || In->Port != Port)
        return 0;
    n = size < (ULONG)sizeof(*Out) ? size : (ULONG)sizeof(*Out);
    for (i = 0; i < n; i++)
        d[i] = s[i];
    for (; i < (ULONG)sizeof(*Out); i++)
        d[i] = 0;
    Out->Size = (ULONG)sizeof(*Out);
    Out->Port = Port;
    if (Out->EldSize > RK_HDMI_SINK_ELD_MAX)
        Out->EldSize = RK_HDMI_SINK_ELD_MAX;
    Out->Name[RK_HDMI_SINK_NAME_MAX - 1] = 0;
    return 1;
}

/* TRUE: New replaces Cur. "Nobody" (Version 0) on either side always
 * does: the display driver stopped, or this is the first report of its
 * next start, which counts from 1 again. */
static __inline int RkHdmiSinkNewer(const RK_HDMI_SINK_STATE *Cur, const RK_HDMI_SINK_STATE *New)
{
    if (New->Version == 0 || Cur->Version == 0)
        return 1;
    return (LONG)(New->Generation - Cur->Generation) >= 0;
}

/* The jack: plugged while nothing is known, and while a monitor that
 * takes audio is there. */
static __inline int RkHdmiSinkPlugged(const RK_HDMI_SINK_STATE *S)
{
    return S->Version == 0 || (S->Connected != 0 && S->Audio != 0);
}

/* Another monitor or another name: the endpoint is read again. */
static __inline int RkHdmiSinkOther(const RK_HDMI_SINK_STATE *A, const RK_HDMI_SINK_STATE *B)
{
    ULONG i;

    if (A->ManufacturerId != B->ManufacturerId || A->ProductId != B->ProductId || A->Serial != B->Serial)
        return 1;
    for (i = 0; i < RK_HDMI_SINK_NAME_MAX; i++)
        if (A->Name[i] != B->Name[i])
            return 1;
    return 0;
}
