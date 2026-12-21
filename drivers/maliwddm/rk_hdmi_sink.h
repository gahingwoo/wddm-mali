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
