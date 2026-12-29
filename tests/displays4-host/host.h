/* SPDX-License-Identifier: GPL-2.0 */
/* The world the display half of maliwddm runs in here: host.c. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include KMD_H
#include KMD_H2

/* ---- the board ---- */
#define PORTS 2
typedef struct {
    int hpd[PORTS];             /* a monitor on HDMI0, HDMI1 */
    const UCHAR *edid[PORTS];
    int edidBlocks[PORTS];
    int phyFail[PORTS];         /* the PHY does not lock */
    int dp;                     /* a DP sink answers */
    const UCHAR *dpEdid;
    int dpTrainFail;
    int usbcpd;                 /* rkusbcpd runs the USB-C port */
    ULONG ramMb;                /* contiguous memory there is */
    ULONG boardMb;              /* the board's memory */
    int tspi4m;                 /* the board's name */
    int allocFail;              /* fail that many large allocations, then succeed */
} BOARD;
extern BOARD Bd;
#define BOOT_DSI_VP2    0       /* today's firmware, the panel */
#define BOOT_HDMI0      1       /* today's firmware, HDMI0 on VP2 */
#define BOOT_DSI_VP3    2       /* the four display firmware, the panel on VP3 */
#define BOOT_HDMI1      3
#define BOOT_F_HDMI0    4       /* the four display firmware without a panel: HDMI0 on VP0 */
#define BOOT_F_HDMI1    5       /* HDMI1 on VP2 through Esmart3 */
#define BOOT_R76_HDMI   7       /* the RK3576 without a panel, HDMI lit by the firmware */
#define BOOT_R76_DSI    6       /* the RK3576 with the TaishanPi 3M's panel */
void HwReset(int boot);         /* what the firmware left */
void HwScreen(UINT w, UINT h);  /* the size of the firmware's framebuffer, after HwReset */
ULONG HwRd(ULONG pa);
void HwPut(ULONG pa, ULONG v);  /* behind the driver's back */
extern int HwBoot;

/* ---- what the driver wrote ---- */
typedef struct { ULONG pa, v; } HWW;
extern HWW *HwLog;
extern unsigned HwLogN;
extern int HwQuiet;             /* registers of the PHYs and controllers out of the printout */
void HwLogReset(void);
extern void (*HwOnWrite)(ULONG pa, ULONG v);
extern ULONG (*HwOnRead)(ULONG pa, ULONG v);
extern void (*HwOnDelay)(void);
unsigned MmLive(void);
int Owned(ULONG64 pa, ULONG64 n);
extern DXGK_DISPLAY_INFORMATION post;          /* what dxgkrnl gives the next start */
void RunVsync(ULONG Ms);
extern int SteadyClock;         /* RunVsync's threads take no time */
void ForgetKept(void);
void UsbC(int in);
int UsbcPrepare(void);          /* rkusbcpd asks for the PHY: 1 if it gets it */
extern int DpDirty;             /* RK3576: the PHY was reset under a running stream, and the controller not since */
void UsbcUndecided(void);

/* ---- dxgkrnl and the rest ---- */
extern MW_ADAPTER *Ad;
void SetSetting(const char *name, ULONG v);
void ClearSettings(void);
int HasSetting(const char *name);
ULONG Trace(const char *name);  /* the last value logged; 0xDEADDEAD none */
int AdapterStart(void);         /* 1 started */
void AdapterStop(int release);
void Pump(int polls);           /* the poll thread, that many periods; the copy thread */
extern ULONG64 Now;
extern unsigned VsyncBy[8];     /* vsyncs notified, by target */
extern ULONG64 VsyncAddr[8];
/* WDDM24=1 in the environment: dxgkrnl and dxgmms2 as from a reported 2.3
 * on. Flips go through the overlay DDI of 2.1 where the driver has it, and
 * are completed by their PresentId; a primary destroyed while its source
 * shows it is switched off first, through that DDI and no other. */
extern int Wddm24;
extern unsigned OverlayVsyncs;
unsigned FlipsPending(ULONG src);       /* sent, and no vsync has completed them */
extern int DpPhase, DpLines;    /* RK3576: DP0 in the wrong phase to VP1; streams started so */
extern int DpDrop;               /* RK3576: lose DP0's video registers until VIDEO_CONFIG1 was written so often */
extern int Told[8];             /* connection last indicated, by child; -1 never */
extern unsigned Indicates;
extern int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

/* A VidPN: up to 5 paths. */
typedef struct {
    ULONG src, tgt;
    UINT w, h;                  /* the source mode to pin; 0 the target's */
    ULONG hz;                   /* the target mode to pin: nearest; 0 the preferred */
    int rot;                    /* 0, 90, 180, 270 */
    UINT sw, sh;                /* the source mode when it is another size (Duplicate); 0: w x h, else the first */
} PATH;
typedef struct {
    int n;
    PATH p[5];
} TOPO;
/* As dxgkrnl does: IsSupported, enumerate, pin, enumerate again, commit.
 * Returns the commit's status; 1 refused before that. */
int Set(const TOPO *t);
/* The modes a path is offered with the others pinned as in t. */
int Offered(const TOPO *t, int path, UINT w, UINT h, ULONG hz);
int Supported(const TOPO *t);
#define PRIM_PITCH(w) (((w) * 4 + 63) & ~63u)               /* Panfrost's rows */
MW_ALLOCATION *Primary(ULONG src, UINT w, UINT h);      /* created, mapped */
void Unprimary(MW_ALLOCATION *a);
void Flip(ULONG src, MW_ALLOCATION *a);
/* As dxgmms2 switches a source's plane off from a reported 2.3 on (layer 0,
 * not enabled, no allocation); the DDI's status. */
NTSTATUS PlaneOffFlip(ULONG src);
