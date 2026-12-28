// SPDX-License-Identifier: GPL-2.0-only
/*
 * DisplayOffSignal: what Windows, the monitors and the outputs see when the
 * display is switched off and on. The driver's own hot-plug thread, commits
 * and child power (hpd.c) over a model of a monitor that may drop hot plug
 * when its signal goes, and the driver's own HDMI switch-off (hdmi.c) over
 * recorded register writes. Trace values and mode sets are counted, time is
 * simulated.
 */
#include <stdio.h>
#include <stdlib.h>
#include "../../drivers/maliwddm/maliwddm.h"

#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MW_TAG
#define MW_TAG 0
#endif
#ifndef STATUS_GRAPHICS_INVALID_VIDPN
#define STATUS_GRAPHICS_INVALID_VIDPN ((NTSTATUS)0xC01E0303)
#endif

#define NEED(c) do { if (!(c)) { fprintf(stderr, "sig: %s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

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

#define MS 10000ull

static MW_ADAPTER A;
static MW_HDMI *H = &A.Hdmi;
static ULONG64 now, stop_at;
static ULONG resfb[1920 * 1200], dpfb[1920 * 1200], fwfb[1920 * 1200];

#define QUIET 5                         /* the monitor without speakers */

/* One monitor an output. */
static struct mon {
    int plugged, signal, drops;         /* drops: hot plug goes away without a signal */
    unsigned wake_ms;                   /* and comes back this long after one */
    ULONG64 since;                      /* the signal's last change */
    int edid;                           /* which monitor it is */
    int sets, offs, refuse;             /* mode sets, switch-offs, mode sets to fail */
    MW_TIMING t;
    int plug[2], last;                  /* what Windows was told */
    int aux;                            /* DP: AUX transfers while it sleeps */
} mon[2];

static int repaints[3], backlight = 1, clones, audio_edid, audio_gone;

static int hot(int k)
{
    struct mon *m = &mon[k];

    if (!m->plugged)
        return 0;
    if (!m->drops)
        return 1;
    return m->signal && now - m->since >= m->wake_ms * MS;
}

static void signal_(int k, int on)
{
    if (mon[k].signal != on) {
        mon[k].signal = on;
        mon[k].since = now;
    }
}

/* ---- the WDK and the rest of the driver ---- */

void MkLock(int *Held) { NEED(!*Held); *Held = 1; }
void MkUnlock(int *Held) { NEED(*Held); *Held = 0; }
ULONG64 KeQueryInterruptTime(void) { return now; }
NTSTATUS KeWaitForSingleObject(PVOID o, int r, int m, BOOLEAN a, PLARGE_INTEGER t)
{
    if (o == &H->Wake) {
        now += (ULONG64)-t->QuadPart;
        if (now >= stop_at)
            H->Stop = 1;
    }
    return STATUS_SUCCESS;
}
static int locks;                       /* HwLock and StateLock, taken more than once at will */
static void Lock(void *m) { locks++; }
static void Unlock(void *m) { NEED(locks > 0); locks--; }
NTSTATUS PsTerminateSystemThread(NTSTATUS s) { return s; }
#ifndef InterlockedExchange64
LONG64 InterlockedExchange64(volatile LONG64 *p, LONG64 v) { LONG64 o = *p; *p = v; return o; }
#endif
SIZE_T RtlCompareMemory(const void *a, const void *b, SIZE_T n)
{
    SIZE_T i = 0;

    while (i < n && ((const UCHAR *)a)[i] == ((const UCHAR *)b)[i])
        i++;
    return i;
}
static UCHAR pool[4096];
PVOID ExAllocatePool2(ULONG f, SIZE_T n, ULONG t) { NEED(n <= sizeof(pool)); return pool; }
void ExFreePoolWithTag(PVOID p, ULONG t) { NEED(p == pool); }

#undef MwLog
#define MwLog(a, n, v) ((void)(v))
#define MwLogBegin() 0
#define MwLogEnd(a, b, c) ((void)(b))
#undef MwAt
#define MwAt(a, b) ((void)0)
#undef MwBc
#define MwBc(...) ((void)0)

static void Periodic(MW_ADAPTER *a) { }
void MwScanPoll(MW_ADAPTER *a) { }              /* the RK3566's scan-out */
static void R88Select(MW_ADAPTER *a) { }
static BOOLEAN R88FirstPlug(MW_ADAPTER *a) { NEED(0); return FALSE; }
/* Displays4's part of the thread: never on here. */
static void FourTell(MW_ADAPTER *a, ULONG Port, BOOLEAN C) { NEED(0); }
void MwHdmiPortsPoll(MW_ADAPTER *a, MW_PORT_TELL *t) { NEED(0); }
static int scr_looks;
static void ScrambleCheck(MW_ADAPTER *a) { scr_looks++; CHECK(mon[0].signal, "the scrambler is looked at with no signal"); }
static void Pattern(PUCHAR Va, UINT W, UINT h) { }
void MwSinkPoll(MW_ADAPTER *a) { if (!H->Connected) audio_gone = 1; }
void MwVxRetry(MW_ADAPTER *a) { }
void MwVxVpOff(MW_ADAPTER *a, ULONG Vp) { }
void MwDpReadback(MW_ADAPTER *a, PCWSTR p) { }
void MwDpReadbackLog(MW_ADAPTER *a) { }
ULONG MwDpGoneState(MW_ADAPTER *a, ULONG *h) { *h = 0; return 0; }
void MwDpAuxRecover(MW_ADAPTER *a) { }
NTSTATUS MwDpRetrain(MW_ADAPTER *a) { return STATUS_SUCCESS; }
static ULONG usbc = MW_USBC_NONE;
ULONG MwUsbcPortPoll(MW_ADAPTER *a) { ULONG u = usbc; usbc = MW_USBC_NONE; return u; }
void MwBacklightPower(MW_ADAPTER *a, BOOLEAN On) { backlight = On; }

BOOLEAN MwHdmiReadHpd(MW_ADAPTER *a, ULONG *Raw) { *Raw = hot(0); return hot(0); }
static void edid(int k, UCHAR *e) { memset(e, 0, 256); e[8] = 0x11 * mon[k].edid; }
NTSTATUS MwHdmiReadEdid(MW_ADAPTER *a, UCHAR *Buf, ULONG Max, ULONG *Len)
{
    if (!mon[0].plugged)
        return STATUS_UNSUCCESSFUL;
    edid(0, Buf);
    *Len = 256;
    return STATUS_SUCCESS;
}
static void UpdateEdid(MW_ADAPTER *a, const UCHAR *E, ULONG Len)
{
    memcpy(H->Edid, E, Len);
    H->EdidSize = Len;
    H->Sink.IsHdmi = 1;
    H->Sink.BasicAudio = mon[0].edid != QUIET;
    audio_edid++;
}
static void ReadEdid(MW_ADAPTER *a) { ULONG n = 0; UCHAR b[256]; if (NT_SUCCESS(MwHdmiReadEdid(a, b, 256, &n))) UpdateEdid(a, b, n); }
BOOLEAN MwDpSinkThere(MW_ADAPTER *a) { if (!mon[1].signal && H->Sig[1].D3 && H->Dp.Connected) mon[1].aux++; return hot(1); }
BOOLEAN MwDpRefreshCaps(MW_ADAPTER *a) { return TRUE; }
BOOLEAN MwDpReadEdid(MW_ADAPTER *a) { edid(1, H->Dp.Edid); H->Dp.EdidSize = 256; return TRUE; }
BOOLEAN MwDpOtherSink(MW_ADAPTER *a) { return H->Dp.Edid[8] != 0x11 * mon[1].edid; }

static void IndicateOne(MW_ADAPTER *a, ULONG Child, BOOLEAN Connected, PCWSTR Name)
{
    int k = Child == H->Out[MW_OUT_HDMI0].Child ? 0 : 1;

    NEED(locks == 0);
    mon[k].plug[Connected ? 1 : 0]++;
    mon[k].last = Connected;
}

BOOLEAN MwHdmiCanSet(MW_ADAPTER *a, const MW_TIMING *T) { return !T->Fw && T->Clock != 0; }

static NTSTATUS set(int k, const MW_TIMING *T)
{
    struct mon *m = &mon[k];

    NEED(H->Busy && locks > 0);
    now += 200 * MS;
    m->sets++;
    if (m->refuse) {
        m->refuse--;
        signal_(k, 0);
        return STATUS_IO_TIMEOUT;
    }
    m->t = *T;
    signal_(k, 1);
    return STATUS_SUCCESS;
}
NTSTATUS MwHdmiModeSet(MW_ADAPTER *a, const MW_TIMING *T, ULONG Fb, ULONG Pitch)
{
    NEED(!T->Fw);
    CHECK(Fb == H->ResPa.LowPart || Fb == H->FwFb.PhysicAddress.LowPart, "HDMI set on another framebuffer");
    H->Bpc = H->BpcWant = 8;
    return set(0, T);
}
NTSTATUS MwHdmiSignalOff(MW_ADAPTER *a)
{
    NEED(H->Busy);
    CHECK(mon[0].signal, "HDMI switched off twice");
    mon[0].offs++;
    signal_(0, 0);
    return STATUS_SUCCESS;
}
NTSTATUS MwDpModeSet(MW_ADAPTER *a, const MW_TIMING *T, ULONG Fb, ULONG Pitch)
{
    NTSTATUS st = set(1, T);

    H->Dp.Live = NT_SUCCESS(st);
    if (NT_SUCCESS(st))
        H->Dp.Wire = *T;
    else
        memset(&H->Dp.Wire, 0, sizeof(H->Dp.Wire));
    return st;
}
void MwDpPark(MW_ADAPTER *a)
{
    mon[1].offs++;
    signal_(1, 0);
    H->Dp.Live = FALSE;
    memset(&H->Dp.Wire, 0, sizeof(H->Dp.Wire));
}
void MwRepaint(MW_ADAPTER *a, ULONG Src)
{
    NEED(!H->Busy && locks == 0);
    CHECK(Src == 0 ? !A.ScanShowing : !MwDualSrc(a, Src)->Showing, "source %u: painted while its window is taken for a primary", Src);
    repaints[Src]++;
}
static void CloneStart(MW_ADAPTER *a, ULONG t, const MW_TIMING *T, UINT w, UINT h, const MW_R88_SCL *s) { clones++; }

static NTSTATUS ApplyHdmi(MW_ADAPTER *A, const MW_TIMING *T, ULONG Src, BOOLEAN KeepPanel);
static void SigPoll(MW_ADAPTER *A);
static NTSTATUS SigOn(MW_ADAPTER *A, ULONG K);
static BOOLEAN SigKeep(MW_ADAPTER *A, BOOLEAN Hpd);
#include "sig.inc"

/* ---- the driver's switch-off, over recorded writes ---- */

#define Us(u) ((void)0)
#undef Ms
#define Ms(m) ((void)0)

static struct { PUCHAR base; const char *name; } blk[16];
static UCHAR regs[16][0x20000];
static struct { const char *b; ULONG off, val; } wr[256];
static int nwr;

static const char *where(PUCHAR b, ULONG *Off)
{
    for (int i = 0; i < 16; i++)
        if (blk[i].name && b >= blk[i].base && b < blk[i].base + sizeof(regs[0])) {
            *Off += (ULONG)(b - blk[i].base);
            return blk[i].name;
        }
    NEED(!"an unmapped block");
    return NULL;
}
static void Wr(PUCHAR B, ULONG Off, ULONG V)
{
    const char *n = where(B, &Off);

    NEED(nwr < 256);
    wr[nwr].b = n;
    wr[nwr].off = Off;
    wr[nwr++].val = V;
}
static ULONG phy_status, scramb;
static int ctl_reads;
static ULONG Rd(PUCHAR B, ULONG Off)
{
    const char *n = where(B, &Off);

    if (!strcmp(n, "phygrf") && Off == 0x80)
        return phy_status;
    if (!strcmp(n, "ctl")) {
        ctl_reads++;
        return Off == 0x960 ? scramb : 0;
    }
    return !strcmp(n, "vop") ? 1u << 6 : 0;             /* DSP_HOLD_VALID at once */
}
static void Hw(PUCHAR B, ULONG Off, ULONG Mask, ULONG Val) { Wr(B, Off, Mask << 16 | Val); }
BOOLEAN MwHdmiPowered(MW_ADAPTER *a) { return TRUE; }
static MW_HDMI_LINK *OneLink(MW_ADAPTER *a) { a->Hdmi.Link.A = a; return &a->Hdmi.Link; }
static BOOLEAN Clocked(MW_HDMI_LINK *l, ULONG *Raw) { *Raw = 0; return TRUE; }
NTSTATUS MwR68SignalOff(MW_ADAPTER *a) { return STATUS_UNSUCCESSFUL; }

#define MwHdmiSignalOff HwSignalOff
#include "sigoff.inc"
#undef MwHdmiSignalOff

static int find(const char *b, ULONG off, ULONG mask, ULONG val, int last)
{
    int r = -1;

    for (int i = 0; i < nwr; i++)
        if (!strcmp(wr[i].b, b) && wr[i].off == off && (wr[i].val & mask) == val) {
            r = i;
            if (!last)
                return r;
        }
    return r;
}

static void order(int r88, ULONG vp)
{
    static const char *names[] = { "cru", "pmu1cru", "phy", "phygrf", "ctl", "vop" };
    PUCHAR *f[] = { &H->Cru, &H->Pmu1Cru, &H->Phy, &H->PhyGrf, &H->Ctl, &H->Vop };
    int scr, sb, dclk, phy, end;

    memset(&A, 0, sizeof(A));
    memset(blk, 0, sizeof(blk));
    for (int i = 0; i < 6; i++) {
        blk[i].base = *f[i] = regs[i];
        blk[i].name = names[i];
    }
    H->R88 = r88;
    H->R88HdmiVp = vp;
    /* What an earlier start left on the wire. */
    for (int k = 0; k < 4; k++) {
        phy_status = k & 1 ? 0xE : 0;
        scramb = k >> 1;
        nwr = ctl_reads = 0;
        H->Scrambling = FALSE;
        MwHdmiScrambleAdopt(&A);
        CHECK(H->Scrambling == (k == 3), "PLL %d, scrambler %d: taken for %s", k & 1, k >> 1, H->Scrambling ? "on" : "off");
        CHECK(nwr == 0 && (ctl_reads == 0 || (k & 1)), "the controller is touched with the PLL off");
    }
    /* What the firmware left: a mode above 340 MHz without scrambling is set
     * again, one the driver cannot set (Fw), a scrambled one, one at 340 MHz
     * or below, and one to a sink without SCDC are not. */
    H->WireKind = MW_WIRE_HDMI;
    H->Wire.Clock = 533280;
    H->ScrambleSetting = H->Sink.Scdc = 1;
    H->Scrambling = FALSE;
    CHECK(MwHdmiScrambleMissing(&A), "4K left without scrambling");
    H->Wire.Fw = 1;
    CHECK(!MwHdmiScrambleMissing(&A), "a timing that cannot be set again");
    H->Wire.Fw = 0;
    H->Scrambling = TRUE;
    CHECK(!MwHdmiScrambleMissing(&A), "scrambled already");
    H->Scrambling = FALSE;
    H->Wire.Clock = 340000;
    CHECK(!MwHdmiScrambleMissing(&A), "340 MHz needs none");
    H->Wire.Clock = 533280;
    H->Sink.Scdc = 0;
    CHECK(!MwHdmiScrambleMissing(&A), "no SCDC");
    memset(&H->Wire, 0, sizeof(H->Wire));
    H->Scrambling = TRUE;
    nwr = 0;
    phy_status = 0;
    CHECK(!NT_SUCCESS(HwSignalOff(&A)) && nwr == 0, "PHY not running: nothing is written");
    phy_status = 0xE;
    CHECK(NT_SUCCESS(HwSignalOff(&A)), "switched off");
    scr = find("ctl", 0x960, ~0u, 0, 0);
    sb = find("vop", r88 ? R88H_VP(vp) + R88H_VP_DSP_CTRL : 0xC00, ~0u, 0x80000000u, 0);
    dclk = r88 ? find("cru", R88H_CRU_CLKSEL(R88H_DCLK_VOP2_SEL), 0xFFFF0000u, 3u << (R88H_DCLK_VOP_SHIFT(vp) + 16), 0)
               : find("cru", 0x300 + 147 * 4, ~0u, 0x08000000u, 0);
    phy = find("phy", 0x207 * 4, ~0u, 0, 0);
    end = find("phygrf", 0, ~0u, 0xE0u << 16, 1);
    CHECK(scr >= 0 && scr < sb && sb < dclk && dclk < phy && phy < end,
          "RK3%s VP%u: scrambler %d, standby %d, dclk %d, PHY %d, its power %d", r88 ? "588" : "576", vp, scr, sb, dclk,
          phy, end);
    for (int i = scr + 1; i < nwr; i++)
        CHECK(strcmp(wr[i].b, "ctl"), "the controller written with the PHY going");
    for (int i = 0; i < nwr; i++)
        if (r88 && !strcmp(wr[i].b, "vop"))
            CHECK(wr[i].off < 0xC00 || (wr[i].off - 0xC00) / 0x100 == vp, "the panel's port is written: %x", wr[i].off);
    CHECK(!H->Scrambling, "nothing is scrambled now");
}

/* ---- Windows ---- */

static MW_TIMING mode(ULONG w, ULONG h, ULONG khz)
{
    MW_TIMING t;

    memset(&t, 0, sizeof(t));
    t.Clock = khz;
    t.HDisplay = w;
    t.VDisplay = h;
    /* Whole, syncs too: the mode set takes no other (MwTimingUsable). */
    t.HSyncStart = w + 60;
    t.HSyncEnd = w + 100;
    t.HTotal = w + 200;
    t.VSyncStart = h + 4;
    t.VSyncEnd = h + 9;
    t.VTotal = h + 45;
    return t;
}

static void run(unsigned ms)
{
    stop_at = now + ms * MS;
    H->Stop = 0;
    HpdThread(&A);
}

/* An HDMI boot with DP next to it (dp), or the panel with both (panel). */
static void start(int setting, int panel, int dp, int drops)
{
    memset(&A, 0, sizeof(A));
    memset(mon, 0, sizeof(mon));
    memset(repaints, 0, sizeof(repaints));
    now = 1000000 * MS;
    backlight = 1;
    clones = audio_edid = audio_gone = 0;
    A.SourceVisible = TRUE;
    A.PathActive = TRUE;
    A.FbVa = (PUCHAR)fwfb;
    H->Level = 3;
    H->Switch = H->Expose = TRUE;
    H->Dsi = panel;
    H->R88 = panel;
    H->Sources = 1 + panel + dp;
    H->Out[MW_OUT_PANEL].Present = panel;
    H->Out[MW_OUT_HDMI0].Present = TRUE;
    H->Out[MW_OUT_HDMI0].Child = panel ? 1 : 0;
    H->Out[MW_OUT_DP].Present = dp;
    H->Children = 1 + panel + dp;
    H->PanelVp = panel ? MW_PANEL_VP2 : MW_PANEL_OFF;
    H->PollMs = 200;
    H->DebounceMs = 1000;
    H->SigSetting = setting;
    H->SigHoldMs = 10000;
    H->ResVa = (PUCHAR)resfb;
    H->ResPa.QuadPart = 0x10000000;
    H->ResBytes = sizeof(resfb);
    H->FwFbVa = (PUCHAR)fwfb;
    H->FwFb.PhysicAddress.QuadPart = 0x20000000;
    H->FwFb.Width = 1920;
    H->FwFb.Height = 1080;
    H->FwFb.Pitch = 7680;
    H->Connected = H->Last = H->SeenHigh = TRUE;
    H->ActiveTarget = 0;
    for (int k = 0; k < 2; k++) {
        mon[k].plugged = k == 0 || dp;
        mon[k].signal = mon[k].plugged;         /* the firmware lit it an hour ago */
        mon[k].since = now - 3600000 * MS;
        mon[k].drops = drops;
        mon[k].wake_ms = 3000;
        mon[k].edid = 1 + k;
        mon[k].last = mon[k].plugged;
    }
    ReadEdid(&A);
    H->X[0].Visible = H->X[1].Visible = TRUE;
    H->X[0].Target = H->X[1].Target = MW_DUAL_NONE;
    if (panel) {
        H->X[0].Active = TRUE;
        H->X[0].Target = 1;
    }
    if (dp) {
        MW_SRC2 *s = panel ? &H->X[1] : &H->X[0];
        s->Active = TRUE;
        s->Target = H->Out[MW_OUT_DP].Child = H->Children - 1;
        H->Dp.On = H->Dp.Present = H->Dp.Connected = TRUE;
        H->Dp.ResVa = (PUCHAR)dpfb;
        H->Dp.ResPa.QuadPart = 0x30000000;
        H->Dp.ResBytes = sizeof(dpfb);
        MwDpReadEdid(&A);
    }
}

static void commit(const MW_TIMING *hdmi, const MW_TIMING *dp)
{
    if (hdmi)
        CHECK(NT_SUCCESS(ApplyHdmi(&A, hdmi, H->Dsi ? 1 : 0, TRUE)), "HDMI commit");
    if (H->Dp.On)
        CHECK(NT_SUCCESS(DualDp(&A, dp)), "DP commit");
}

static void power(int on)
{
    if (!on)
        A.SourceVisible = H->X[0].Visible = H->X[1].Visible = FALSE;
    for (ULONG i = 0; i < H->Children; i++)
        if (!MwHpdOutputPower(&A, i, on))
            MwBacklightPower(&A, on);
    if (on)
        A.SourceVisible = H->X[0].Visible = H->X[1].Visible = TRUE;
}

static int lost(int k) { return mon[k].plug[0]; }

/* Off for ten minutes and on, on every arrangement, with monitors that
 * keep hot plug and ones that do not. */
static void sleep_wake(int panel, int dp, int drops)
{
    MW_TIMING t = mode(1920, 1080, 148500), u = mode(1280, 720, 74250);
    int n = 1 + dp, hdmi_src = panel ? 1 : 0;

    start(1, panel, dp, drops);
    commit(&t, dp ? &u : NULL);
    run(20000);
    for (int round = 0; round < 3; round++) {
        int sets = mon[0].sets, rp = repaints[hdmi_src];
        ULONG64 t0;

        A.ScanShowing = H->X[0].Showing = H->X[1].Showing = TRUE;
        power(0);
        for (int k = 0; k < n; k++)
            CHECK(!mon[k].signal, "panel %d dp %d: output %d is off", panel, dp, k);
        if (panel)
            CHECK(!backlight, "the backlight is off");
        power(0);
        run(600000);
        for (int k = 0; k < n; k++)
            CHECK(!mon[k].signal && lost(k) == 0, "output %d stays off, and is no unplug", k);
        CHECK(mon[0].sets == sets, "no mode set while off");
        CHECK(mon[1].aux == 0, "a sleeping DP monitor is not asked");
        t0 = now;
        power(1);
        CHECK(now - t0 < 1000 * MS, "on within a second");
        for (int k = 0; k < n; k++)
            CHECK(mon[k].signal, "output %d is on", k);
        CHECK(MwTimingEqual(&mon[0].t, &t) && (!dp || MwTimingEqual(&mon[1].t, &u)), "with the mode it had");
        CHECK(mon[0].sets == sets + 1, "one mode set");
        CHECK(repaints[hdmi_src] == rp + 1, "and its picture");
        commit(&t, dp ? &u : NULL);
        CHECK(mon[0].sets == sets + 1, "the commit after it sets nothing again");
        if (panel)
            CHECK(backlight, "the backlight is on");
        run(30000);
        for (int k = 0; k < n; k++)
            CHECK(lost(k) == 0 && mon[k].plug[1] == 0, "drops %d: output %d: Windows was told nothing", drops, k);
    }
    CHECK(audio_edid == 1 && !audio_gone, "the audio driver keeps its monitor");
    /* A real unplug, awake: reported as ever. */
    mon[0].plugged = 0;
    run(5000);
    CHECK(lost(0) == 1 && !mon[0].last, "an unplug afterwards is reported");
}

/* The setting off: nothing of this, the review's finding. */
static void setting_off(void)
{
    MW_TIMING t = mode(1920, 1080, 148500);

    start(0, 0, 0, 1);
    commit(&t, NULL);
    power(0);
    run(60000);
    CHECK(mon[0].signal && mon[0].offs == 0 && lost(0) == 0, "without the setting the signal stays");
    CHECK(!backlight, "and the child's power is the backlight's, as before");
    power(1);
    CHECK(mon[0].sets == 1, "no mode set");
    /* A scrambled mode of an earlier start, taken over: no mode set, and the
     * sink is looked after. */
    start(0, 0, 0, 0);
    H->WireKind = MW_WIRE_HDMI;
    H->Wire = t;
    H->Bpc = H->BpcWant = 8;
    H->Scrambling = TRUE;
    scr_looks = 0;
    commit(&t, NULL);
    run(3000);
    CHECK(mon[0].sets == 0 && scr_looks > 0, "a scrambled mode left on is looked after");
}

/* The RK3576 with a panel, the setting off: the panel's backlight follows
 * the panel's own power, and only while the panel has the picture. */
static void panel_backlight(int sig)
{
    MW_TIMING t = mode(1920, 1080, 148500);

    /* HdmiExclusive: HDMI has taken the picture over from the panel. */
    start(sig, 1, 0, 0);
    H->R88 = FALSE;
    H->Sources = 1;
    H->X[0].Active = FALSE;
    H->PanelVp = MW_PANEL_VP0;
    H->WireKind = MW_WIRE_DSI;
    CHECK(NT_SUCCESS(ApplyHdmi(&A, &t, 0, FALSE)) && !backlight, "HDMI on: the panel is dark");
    H->ActiveTarget = 1;
    power(0);
    run(60000);
    power(1);
    CHECK(!backlight, "sig %d: the panel lit up after a display timeout while HDMI has the picture", sig);
    H->WireKind = MW_WIRE_DSI;
    power(0);
    CHECK(!backlight, "the panel's own timeout");
    power(1);
    CHECK(backlight, "and back");

    /* HdmiExtend: "Second screen only" and back powers HDMI's child down and
     * up; the lit panel is not touched. */
    start(sig, 1, 0, 0);
    H->R88 = FALSE;
    if (!MwHpdOutputPower(&A, 1, FALSE))
        MwBacklightPower(&A, FALSE);
    CHECK(backlight, "sig %d: the panel went dark with HDMI's monitor", sig);
}

/* One monitor pulled and another plugged in, at the same mode: a mode set
 * only where the one before left the sound out and the new one takes it. */
static void sound(int first, int second, int want)
{
    MW_TIMING t = mode(1920, 1080, 148500);

    start(0, 0, 0, 0);
    H->Audio = TRUE;
    mon[0].edid = first;
    ReadEdid(&A);
    commit(&t, NULL);
    for (int round = 0; round < 2; round++) {
        int sets = mon[0].sets;

        mon[0].plugged = 0;
        run(5000);
        mon[0].plugged = 1;
        mon[0].edid = round ? first : second;
        run(5000);
        CHECK(mon[0].last && H->Edid[8] == 0x11 * mon[0].edid, "the other monitor is seen");
        commit(&t, NULL);
        CHECK(mon[0].sets == sets + (round == 0 && want), "monitor %d after %d: %d mode sets", mon[0].edid,
              round ? second : first, mon[0].sets - sets);
        commit(&t, NULL);
        CHECK(mon[0].sets == sets + (round == 0 && want), "and not again");
    }
}

/* The RK3576's DP monitor pulled and plugged in, with the path kept or gone
 * in a commit that switches everything off: its link has to be trained
 * again, and no later commit does it, as the timing is still on VP1. */
static void dp_replug(void)
{
    MW_TIMING t = mode(1920, 1080, 148500), u = mode(1280, 720, 74250);
    int sets;

    start(0, 0, 1, 0);
    H->R88 = FALSE;
    commit(&t, &u);
    run(20000);
    sets = mon[1].sets;
    mon[1].plugged = 0;
    run(5000);
    CHECK(lost(1) == 1, "the unplug is reported");
    mon[1].plugged = 1;
    run(5000);
    commit(&t, &u);
    CHECK(mon[1].last && mon[1].sets == sets + 1, "plugged in again: %d mode sets, the monitor stays black", mon[1].sets - sets);
    CHECK(mon[1].signal && MwTimingEqual(&mon[1].t, &u) && H->Dp.Live && !H->Sig[MW_SIG_DP].Off, "with its mode");
    run(20000);
    CHECK(mon[1].sets == sets + 1, "once");
    /* Without a path there is nothing to bring back. */
    commit(&t, NULL);
    mon[1].plugged = 0;
    run(5000);
    mon[1].plugged = 1;
    run(5000);
    CHECK(!mon[1].signal && mon[1].sets == sets + 1, "a parked output stays off");
}

/* Unplugged, swapped or plugged in while off. */
static void plugs(void)
{
    MW_TIMING t = mode(1920, 1080, 148500), u = mode(1280, 720, 74250);

    for (int drops = 0; drops < 2; drops++) {
        start(1, 1, 0, drops);
        commit(&t, NULL);
        run(20000);
        power(0);
        run(5000);
        mon[0].plugged = 0;
        run(60000);
        CHECK(lost(0) == 0, "gone while off: maybe asleep, kept");
        power(1);
        run(8000);
        CHECK(lost(0) == 0, "maybe still waking");
        run(8000);
        CHECK(lost(0) == 1 && !mon[0].last, "but not for long");
        mon[0].plugged = 1;
        run(5000);
        CHECK(mon[0].last, "plugged in again");
    }
    /* Another monitor. */
    start(1, 1, 0, 0);
    commit(&t, NULL);
    run(20000);
    power(0);
    mon[0].plugged = 0;
    run(5000);
    mon[0].plugged = 1;
    mon[0].edid = 7;
    run(5000);
    CHECK(lost(0) == 1 && mon[0].plug[1] == 1 && mon[0].last && H->Edid[8] == 0x77, "another monitor is reported");
    /* None there, one plugged in while off: seen at once. */
    start(1, 1, 0, 0);
    commit(&t, NULL);
    mon[0].plugged = 0;
    run(5000);
    CHECK(lost(0) == 1, "unplugged first");
    power(0);
    mon[0].plugged = 1;
    run(3000);
    CHECK(mon[0].plug[1] == 1, "plugged in while off is seen");
    commit(&u, NULL);
    CHECK(!mon[0].signal, "its mode waits");
    A.Hdmi.X[0].Visible = TRUE;
    MwHpdSourceVisible(&A, 1);
    CHECK(mon[0].signal && MwTimingEqual(&mon[0].t, &u), "a visible source has a signal without D0");

    /* DP: the plug itself is pulled (rkusbcpd says so), and another monitor
     * behind the same adapter. */
    start(1, 1, 1, 0);
    commit(&t, &u);
    power(0);
    mon[1].plugged = 0;
    usbc = MW_USBC_GONE;
    run(1000);
    CHECK(lost(1) == 1, "a pulled USB-C plug is reported while off");
    power(1);
    CHECK(!mon[1].signal && mon[0].signal, "HDMI alone comes back");
    mon[1].plugged = 1;
    run(5000);
    CHECK(mon[1].signal && mon[1].last, "DP comes back with its plug, path kept");
    start(1, 1, 1, 0);
    commit(&t, &u);
    power(0);
    mon[1].edid = 9;
    run(5000);
    power(1);
    run(5000);
    CHECK(lost(1) == 1 && mon[1].plug[1] == 1 && H->Dp.Edid[8] == 0x99, "another DP monitor is reported");
}

/* Commits while off, and mode sets that fail. */
static void commits(void)
{
    MW_TIMING t = mode(1920, 1080, 148500), u = mode(1280, 720, 74250), fw;

    start(1, 1, 1, 1);
    commit(&t, &t);
    run(20000);
    power(0);
    commit(&t, &t);
    commit(&u, &u);
    CHECK(!mon[0].signal && !mon[1].signal && mon[0].sets == 1, "a commit does not wake them");
    CHECK(H->X[0].FbW == 1280 && H->X[0].OnRes, "the source has its new framebuffer");
    power(1);
    CHECK(MwTimingEqual(&mon[0].t, &u) && MwTimingEqual(&mon[1].t, &u), "the new mode comes with the wake");
    /* DP's path removed while off. */
    power(0);
    commit(&u, NULL);
    power(1);
    CHECK(mon[0].signal && !mon[1].signal, "an output without a path stays off");

    /* The wake fails three times. */
    start(1, 0, 1, 1);
    commit(&t, &t);
    run(20000);
    power(0);
    run(60000);
    mon[0].refuse = 3;
    mon[1].refuse = 2;
    power(1);
    CHECK(!mon[0].signal && !mon[1].signal, "failed");
    run(9000);
    CHECK(mon[0].signal && mon[1].signal, "tried again until it works");
    run(20000);
    CHECK(lost(0) == 0 && lost(1) == 0, "and no unplug");
    /* A commit of the same mode does it too. */
    power(0);
    mon[0].refuse = 1;
    power(1);
    commit(&t, &t);
    CHECK(mon[0].signal, "a commit after a failed wake sets the mode");
    /* It never works: an end to it, and an unplug is still an unplug. */
    power(0);
    mon[0].refuse = 1000;
    power(1);
    run(200000);
    CHECK(mon[0].refuse > 980, "not for ever (%d)", 1000 - mon[0].refuse);
    CHECK(lost(0) == 1, "a monitor that stays away is reported");

    /* The firmware's own mode: only given up when it can be set again. */
    start(1, 0, 0, 1);
    fw = mode(1920, 1080, 148500);
    fw.Fw = 1;
    fw.HTotal = 1999;
    H->WireKind = MW_WIRE_HDMI;
    H->Wire = fw;
    signal_(0, 1);
    power(0);
    CHECK(mon[0].signal, "an unknown firmware mode is left on");
    power(1);
    CHECK(mon[0].sets == 0, "and nothing is set");
    H->Modes[0] = fw;
    H->Modes[0].Fw = 0;
    H->ModeCount = 1;
    power(0);
    CHECK(!mon[0].signal, "a known one goes off");
    power(1);
    CHECK(mon[0].signal && H->Wire.Fw && !H->OnRes, "and comes back on the firmware's framebuffer");

    /* Duplicate: the second display's window scales the copy again. */
    start(1, 1, 0, 0);
    CHECK(NT_SUCCESS(ApplyHdmi(&A, &t, MW_CLONE_SRC, TRUE)), "clone");
    H->X[0].Active = FALSE;
    H->Clone = TRUE;
    H->CloneTgt = 1;
    power(0);
    CHECK(!mon[0].signal, "a clone goes off");
    power(1);
    CHECK(mon[0].signal && clones == 1 && repaints[0] == 1, "a clone comes back scaled");
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    order(0, 0);
    order(1, 2);
    order(1, 0);
    setting_off();
    panel_backlight(0);
    panel_backlight(1);
    sound(QUIET, 1, 1);
    sound(1, QUIET, 0);
    sound(1, 2, 0);
    dp_replug();
    for (int i = 0; i < 8; i++)
        sleep_wake(i & 1, i >> 1 & 1, i >> 2);
    plugs();
    commits();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
