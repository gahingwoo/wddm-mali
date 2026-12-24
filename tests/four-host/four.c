// SPDX-License-Identifier: GPL-2.0
/*
 * Displays4's two HDMI outputs (hdmi.c "both HDMI outputs at once",
 * hdmiport.c) over the display block of world.h. Two threads are played:
 * COMMIT, which sets modes, and POLL, the hot plug thread; what one does
 * while the other waits runs from the world's clock. A lock that one of
 * them would have to wait for ends the test, as nobody could let go of it.
 *
 * Every write is held against its thread's job: a mode set of one port may
 * only touch that port's blocks, its own video port, its own bits of the
 * masked registers, and the registers without a mask only under HwLock and
 * with the other outputs' bits as they were.
 */
#include "world.h"

typedef KMUTEX *PKMUTEX;
#define _In_opt_
#ifndef STATUS_TIMEOUT
#define STATUS_TIMEOUT ((NTSTATUS)0x102)
#endif

static MW_ADAPTER A;
static MW_HDMI *H = &A.Hdmi;
static const MK_SOC Soc88 = { .Id = MK_SOC_RK3588 };
static UCHAR aoc[256], aoc2[256], old[256];

enum { COMMIT, POLL };
static int cur = COMMIT;
static struct { int port, vp; } job[2] = { { -1, -1 }, { -1, -1 } };
static int told[2][2], order_[64], norder, dpcs, dt;
static int model_on;
static void on_write_win(ULONG Pa, ULONG V);
static ULONG64 hw_since, hw_max, port_since[2], port_max[2];
static int hw_waits, tries, win_calls;
static struct { ULONG W, H, Fb; int On; } win[4];

/* ---- locks: KMUTEX.Held is the depth, the owner is kept here ---- */
static int owner_of[3];
static int which(PVOID o)
{
    if (o == &H->HwLock) return 0;
    if (o == &H->Port[0].Lock) return 1;
    if (o == &H->Port[1].Lock) return 2;
    return -1;
}
NTSTATUS KeWaitForSingleObject(PVOID o, int r, int m, BOOLEAN a, PLARGE_INTEGER t)
{
    KMUTEX *k = o;
    int w = which(o);

    if (w < 0) {
        NEED(o == &H->StateLock && !k->Held);
        k->Held++;
        return STATUS_SUCCESS;
    }
    if (k->Held && owner_of[w] != cur) {
        if (t) {
            tries++;
            return STATUS_TIMEOUT;
        }
        NEED(!"a thread waits for the other one's lock");
    }
    NEED(!k->Held);                             /* nothing here takes one twice */
    if (w == 0) {
        hw_since = now;
    } else {
        NEED(!(H->HwLock.Held && owner_of[0] == cur));  /* order: port, then HwLock */
        NEED(!(H->Port[2 - w].Lock.Held && owner_of[3 - w] == cur));
        port_since[w - 1] = now;
    }
    k->Held = 1;
    owner_of[w] = cur;
    return STATUS_SUCCESS;
}
LONG KeReleaseMutex(KMUTEX *k, BOOLEAN x)
{
    int w = which(k);

    NEED(k->Held == 1);
    k->Held = 0;
    if (w == 0 && now - hw_since > hw_max)
        hw_max = now - hw_since;
    if (w > 0 && now - port_since[w - 1] > port_max[w - 1])
        port_max[w - 1] = now - port_since[w - 1];
    return 0;
}
static int hw_mine(void) { return H->HwLock.Held && owner_of[0] == cur; }

/* ---- the rest of the driver ---- */
BOOLEAN MwFourFind(MW_ADAPTER *a) { return FALSE; }
ULONG MwSetting(MW_ADAPTER *a, PCWSTR n, ULONG d) { return d; }
void MwVxVpOff(MW_ADAPTER *a, ULONG Vp) { }
void MwVxVpOn(MW_ADAPTER *a, ULONG Vp, ULONG D) { CHECK(hw_mine(), "MwVxVpOn without HwLock"); }
void MwAfbcOff(MW_ADAPTER *a) { }
void MwScanWin8(MW_ADAPTER *a) { }
ULONG MwScanMmuStatus(MW_ADAPTER *a, ULONG i, ULONG *f) { return 0; }
ULONG MwScanDiag(MW_ADAPTER *a, ULONG v, ULONG *d0, ULONG *d1) { return 0; }
NTSTATUS MwR68Map(MW_ADAPTER *a) { return 0; }
BOOLEAN MwR68CanSet(MW_ADAPTER *a, const MW_TIMING *T) { return 0; }
NTSTATUS MwR68SignalOff(MW_ADAPTER *a) { return 0; }
void MwR68Unmap(MW_ADAPTER *a) { }
BOOLEAN MwR68Powered(MW_ADAPTER *a) { return 0; }
BOOLEAN MwR68VopReadable(MW_ADAPTER *a) { return 0; }
BOOLEAN MwR68ReadHpd(MW_ADAPTER *a, ULONG *r) { return 0; }
NTSTATUS MwR68ReadEdid(MW_ADAPTER *a, UCHAR *b, ULONG m, ULONG *l) { return 0; }
NTSTATUS MwR68ModeSet(MW_ADAPTER *a, const MW_TIMING *T, ULONG f, ULONG p) { return 0; }
NTSTATUS MwR68DsiRestore(MW_ADAPTER *a, ULONG f, ULONG p) { return 0; }
NTSTATUS MwR68PanelToVp2(MW_ADAPTER *a, ULONG f, ULONG p, BOOLEAN v) { return 0; }
ULONG MwR68VpRawStatus(MW_ADAPTER *a) { return 0; }
void MwOutWindow(MW_ADAPTER *a, ULONG Out, ULONG W, ULONG h, ULONG Pitch, ULONG Fb, BOOLEAN On)
{
    NEED(Out == 1 || Out == 2);
    CHECK(hw_mine() && job[cur].port == (int)Out - 1, "output %u's window without HwLock or by another", Out);
    CHECK(!On || (*reg(0xFDD90000 + 0xC00 + job[cur].vp * 0x100) & 0x80000000u), "its port is not in standby");
    win[Out].W = W;
    win[Out].H = h;
    win[Out].Fb = Fb;
    win[Out].On = On;
    win_calls++;
    if (model_on) {                             /* what scanout.c writes: DESIGN.md's window of this port */
        static const UCHAR esmart[3] = { 0, 1, 3 };
        ULONG vp = job[cur].vp, e = esmart[vp], b = 0xFDD90000;
        MW_REGW l[MW_R88_WIN_WRITES];
        ULONG n = On ? MwR88EsmartWrites(e, W, h, Pitch, Fb, 0, 0, l) : 0;

        for (ULONG i = 0; i < n; i++)
            *reg(b + l[i].Off) = l[i].Val, on_write_win(b + l[i].Off, l[i].Val);
        on_write_win(b + R88H_ESMART(e) + R88H_WIN_REGION0_CTRL, On);
        if (On)
            on_write_win(b + R88H_BG_MIX_CTRL(vp), R88H_BG_DLY_VP(vp) << 24);
    }
}
PVOID ExAllocatePool2(ULONG f, SIZE_T n, ULONG t) { return calloc(1, n); }
void ExFreePoolWithTag(PVOID p, ULONG t) { free(p); }
#undef KeInitializeMutex
#define KeInitializeMutex(m, l) ((m)->Held = 0)
#undef KeInitializeDpc
#define KeInitializeDpc(d, f, c) (dpc_fn = (f), dpc_ctx = (c))
#define KeInsertQueueDpc(d, a, b) (dpcs++, dpc_fn((d), dpc_ctx, 0, 0), 1)
#define KeFlushQueuedDpcs() ((void)0)
#define YieldProcessor() ((void)0)
#define KeMemoryBarrier() ((void)0)
#define KDEFERRED_ROUTINE void
static void (*dpc_fn)();
static PVOID dpc_ctx;
LONG KeSetEvent(PKEVENT e, LONG i, BOOLEAN w) { NEED(e == &H->Wake); e->Signalled = 1; return 0; }

#include "../../drivers/maliwddm/hdmi.c"
static VOID HpdDpc();
#include "port.inc"

/* ---- what a write may touch ---- */
#define VOPB 0xFDD90000u
static ULONG if_en, sel112;

static void guard(ULONG Pa, ULONG V)
{
    int p = job[cur].port, vp = job[cur].vp, o = p ^ 1;
    ULONG off = Pa & 0xFFF, m = V >> 16;

    /* A change of ports switches the old one off first, still its own. */
    if (p >= 0 && H->Port[p].L.R88HdmiVp != (ULONG)vp)
        vp = H->Port[p].L.R88HdmiVp;
    if (p < 0) {
        CHECK(Pa == 0xFD58C308, "a write with no job: %x", Pa);
        return;
    }
    CHECK(!(Pa >= port[o].Ctl && Pa < port[o].Ctl + 0x4000) && !(Pa >= port[o].Phy && Pa < port[o].Phy + 0x2000) &&
          !(Pa >= port[o].PhyGrf && Pa < port[o].PhyGrf + 0x1000), "port %d writes port %d's block: %x", p, o, Pa);
    if (Pa >= VOPB && Pa < VOPB + 0x2000) {
        ULONG r = Pa - VOPB;
        if (r == 0x28) {
            ULONG own = p ? (1u << 5 | 3u << 18) : (1u << 3 | 3u << 16);
            CHECK(hw_mine(), "DSP_IF_EN without HwLock");
            CHECK(((V ^ if_en) & ~own) == 0, "DSP_IF_EN: %x to %x changes another output", if_en, V);
            if_en = V;
        } else if (r == 0x2C) {
            CHECK(hw_mine(), "DSP_IF_CTRL without HwLock");
            CHECK((V & 0x7F00FFFF & ~(7u << (p ? 20 : 16)) & 0xFFFF) == 0x100, "DSP_IF_CTRL %x", V);
        } else if (r == 0) {
            CHECK(V == MwCfgDone(vp), "config done %x on VP%d", V, vp);
        } else if (r >= 0xC00 && r < 0x1000) {
            CHECK((int)(r - 0xC00) / 0x100 == vp, "VP%d's mode set writes %x", vp, r);
        } else if (r >= 0xA0 && r < 0xE0) {
            CHECK((int)(r - 0xA0) / 0x10 == vp, "VP%d's mode set writes interrupt %x", vp, r);
        } else {
            CHECK(r == 0x70 + 4 * (ULONG)vp, "VP%d's mode set writes %x", vp, r);
        }
    } else if (Pa == 0xFD7C0000 + 0x300 + 112 * 4) {
        ULONG own = 3u << (7 + 2 * vp) | (vp == 2 ? 0x7Fu : 0);
        CHECK((m & ~own) == 0, "CLKSEL_CON112 mask %x on VP%d", m, vp);
    } else if (Pa == 0xFD7C0000 + 0x300 + 111 * 4) {
        CHECK(vp != 2 && (m & ~(vp ? 0xFE00u : 0x1FFu)) == 0, "CLKSEL_CON111 mask %x on VP%d", m, vp);
    } else if (Pa == 0xFD7C0000 + 0x800 + 52 * 4) {
        CHECK((m & ~(1u << (10 + vp) | (vp ? 0 : 1u << 13))) == 0, "gate 52 mask %x on VP%d", m, vp);
    } else if (Pa == 0xFD7C0000 + 0x800 + 53 * 4) {
        CHECK(vp && (m & ~(1u << (vp - 1))) == 0, "gate 53 mask %x on VP%d", m, vp);
    } else if (Pa == 0xFD7F0000 + 0xA00 + 12) {
        CHECK((m & ~(p ? 1u << 15 : 7u << 11)) == 0, "PHY resets %x by port %d", m, p);
    } else if (Pa == 0xFD7F0000 + 0xA00 + 16) {
        CHECK(p && (m & ~3u) == 0, "PHY resets 4 %x by port %d", m, p);
    } else if (Pa == 0xFD5A8000) {
        CHECK((m & ~(3u << (p ? 7 : 5))) == 0, "sync polarity %x by port %d", m, p);
    } else if (Pa == 0xFD5A8000 + (p ? 0x0C : 0x18)) {
        CHECK(0, "port %d writes the other's colour depth", p);
    } else if ((Pa & ~0xFFFu) == 0xFD7C0000 && off >= 0x800 && off < 0xA00) {
        CHECK((V & 0xFFFF) == 0, "a shared clock is gated: %x %x", Pa, V);
    }
}

/* ---- driving it ---- */
static void tell(MW_ADAPTER *a, ULONG Port, BOOLEAN On)
{
    NEED(!H->HwLock.Held || owner_of[0] != cur);
    NEED(!(H->Port[Port].Lock.Held && owner_of[1 + Port] == cur));
    told[Port][On ? 1 : 0]++;
    NEED(norder < 64);
    order_[norder++] = (int)Port * 2 + (On ? 1 : 0);
}

static void plug(int p, const UCHAR *E)
{
    port[p].Plugged = E != NULL;
    port[p].Edid = E;
    port[p].EdidBytes = E ? 256 : 0;
    port[p].Ohpd = 1;
    memset(port[p].Scdc, 0, sizeof(port[p].Scdc));
    port[p].Scdc[1] = 1;
}

static void poll_once(void)
{
    int was = cur;

    cur = POLL;
    MwHdmiPortsPoll(&A, tell);
    cur = was;
    if (nop > OPS / 2)
        nop = 0;
}

static void run(unsigned ms)
{
    ULONG64 end = now + ms * 10000ull;

    while (now < end) {
        pass(200 * 10000ull);
        poll_once();
    }
}

static NTSTATUS set(int p, int vp, MW_TIMING T)
{
    NTSTATUS st;

    job[cur].port = p;
    job[cur].vp = vp;
    st = MwHdmiPortModeSet(&A, p, vp, &T, 0x40000000 + p * 0x4000000, T.HDisplay * 4);
    job[cur].port = -1;
    return st;
}

static void park(int p)
{
    job[cur].port = p;
    job[cur].vp = H->Port[p].L.R88HdmiVp;
    MwHdmiPortPark(&A, p);
    job[cur].port = -1;
}

/* The poll thread's DDC writes to both ports in one call: no job check for
 * its controller writes, everything else as ever. */
static void watch(ULONG Pa, ULONG V)
{
    if (cur == POLL && job[POLL].port < 0) {
        for (int p = 0; p < 2; p++)
            if (Pa >= port[p].Ctl && Pa < port[p].Ctl + 0x4000)
                return;
        CHECK(Pa == 0xFD58C308 || ((Pa & ~0xFFFu) == 0xFD7C0000 && (V & 0xFFFF) == 0) ||
              ((Pa & ~0xFFFu) == 0xFD5E0000 || (Pa & ~0xFFFu) == 0xFD5E4000), "the poll thread writes %x", Pa);
        return;
    }
    guard(Pa, V);
}

/* The panel on MIPI1 and VP3, DP on VP1: must stay as they are. */
#define OTHERS (1u << 7 | 1u << 21 | 1u << 0 | 1u << 12)

static void start(const UCHAR *E0, const UCHAR *E1, int lines)
{
    tick = NULL;
    on_write = NULL;
    cur = COMMIT;
    world(1);
    memset(&A, 0, sizeof(A));
    memset(told, 0, sizeof(told));
    memset(win, 0, sizeof(win));
    memset(port_max, 0, sizeof(port_max));
    norder = dpcs = tries = 0;
    hw_max = 0;
    now += 100000000ull;
    A.Gpu.Soc = &Soc88;
    A.IrqLines = lines;
    H->R88 = H->Four = TRUE;
    H->Audio = H->ScrambleSetting = TRUE;
    H->DebounceMs = 1000;
    H->PollMs = 200;
    H->ResMaxPixels = 3840 * 2160;
    H->R88IfEn = if_en = OTHERS;
    H->R88IfCtrl = 0x100;
    H->R88Snap.DspCtrl = 0x00010000;
    *reg(VOPB + 0x28) = OTHERS;
    plug(0, E0);
    plug(1, E1);
    MwHpdLinesStart(&A);                                /* the order of MwStartDevice */
    NEED(NT_SUCCESS(MwHdmiMap(&A)));
    MwHdmiPortsStart(&A);
    on_write = watch;
}

/* The output is on, at T, by the hardware's own state. */
static void lit(int p, int vp, MW_TIMING T, int scr)
{
    ULONG v = VOPB + 0xC00 + vp * 0x100, en = *reg(VOPB + 0x28), sel = *reg(0xFD7C0000 + 0x300 + 112 * 4);

    CHECK(H->Port[p].Live && MwTimingEqual(&H->Port[p].Wire, &T), "port %d has its mode", p);
    CHECK(en >> (p ? 5 : 3) & 1 && (en >> (p ? 18 : 16) & 3) == (ULONG)vp, "port %d on VP%d: DSP_IF_EN %x", p, vp, en);
    CHECK((en & OTHERS) == OTHERS, "panel and DP stay on: %x", en);
    CHECK((sel >> (7 + 2 * vp) & 3) == (ULONG)p + 1, "VP%d's clock is PHY %d's: %x", vp, p, sel);
    CHECK(!(*reg(v) & 0x80000000u) && (*reg(v) & 0xF) == 0xF, "VP%d runs", vp);
    CHECK((*reg(v + 0x4C) & 0xFFFF) - (*reg(v + 0x4C) >> 16) == T.HDisplay, "VP%d's width", vp);
    CHECK(*reg(port[p].PhyGrf) & 1u << 7, "PHY %d runs", p);
    CHECK((*reg(port[p].Ctl + 0x960) & 1) == (ULONG)scr, "port %d's scrambler", p);
    if (port[p].Plugged)
        CHECK(port[p].Scdc[0x20] == (scr ? 3 : 0), "port %d's sink: %x", p, port[p].Scdc[0x20]);
    CHECK(win[1 + p].On && win[1 + p].W == T.HDisplay && win[1 + p].Fb == 0x40000000u + p * 0x4000000, "window");
}

static void dark(int p, int vp)
{
    CHECK(!H->Port[p].Live && !(*reg(VOPB + 0x28) & (p ? 1u << 5 : 1u << 3)), "port %d is off", p);
    CHECK(*reg(VOPB + 0xC00 + vp * 0x100) & 0x80000000u, "VP%d is in standby", vp);
    CHECK(!(*reg(port[p].PhyGrf) & 0xE0) && !win[1 + p].On, "PHY and window off");
    CHECK((*reg(0xFD7C0000 + 0x300 + 112 * 4) >> (7 + 2 * vp) & 3) == 0, "VP%d's clock is not a dead PHY's", vp);
    CHECK((*reg(VOPB + 0x28) & OTHERS) == OTHERS, "panel and DP stay on");
}

static void both(void)
{
    start(aoc, old, 3);
    CHECK(H->Port[0].Plug.Told && H->Port[1].Plug.Told && norder == 0, "both are there from the start");
    CHECK(H->Port[0].L.Sink.Scdc && !H->Port[1].L.Sink.Scdc, "each has its own sink");
    CHECK(NT_SUCCESS(set(0, 0, T2160)), "4K60 on HDMI0");
    lit(0, 0, T2160, 1);
    CHECK(NT_SUCCESS(set(1, 2, T1080)), "1080p60 on HDMI1");
    lit(0, 0, T2160, 1);
    lit(1, 2, T1080, 0);
    CHECK(set(1, 2, T2160) == STATUS_NOT_SUPPORTED, "no 4K60 for a sink without SCDC");
    lit(1, 2, T1080, 0);
    for (int i = 0; i < 3; i++) {
        CHECK(NT_SUCCESS(set(1, 2, i & 1 ? T1080 : T720)), "HDMI1 again");
        lit(0, 0, i == 1 ? T1080 : T2160, i != 1);
        CHECK(NT_SUCCESS(set(0, 0, i & 1 ? T2160 : T1080)), "HDMI0 again");
        lit(1, 2, i & 1 ? T1080 : T720, 0);
    }
    /* Today's firmware leaves the panel on VP2: HDMI1 on VP1. */
    CHECK(NT_SUCCESS(set(1, 1, T1080)), "HDMI1 to VP1");
    lit(1, 1, T1080, 0);
    CHECK(*reg(VOPB + 0xE00) & 0x80000000u, "VP2 was let go of");
    CHECK(set(1, 3, T1080) == STATUS_NOT_SUPPORTED, "not on VP3");
    lit(1, 1, T1080, 0);
    park(0);
    dark(0, 0);
    lit(1, 1, T1080, 0);
    {
        UCHAR b[512];
        ULONG n = 0;
        cur = POLL;
        CHECK(NT_SUCCESS(MwLinkReadEdid(&H->Port[0].L, b, 512, &n)) && n == 256, "a parked port's EDID can be read");
        cur = COMMIT;
    }
    CHECK(hw_max < 10000, "HwLock held for %llu us", hw_max / 10);
    CHECK(port_max[0] < 6000000 && port_max[1] < 6000000, "a mode set takes %llu, %llu ms", port_max[0] / 10000,
          port_max[1] / 10000);
    printf("two outputs: %llu us of waiting under HwLock, a mode set waits %llu ms\n", hw_max / 10, port_max[0] / 10000);
    /* Unpowered, or a mode of the firmware's: nothing written. */
    {
        MW_TIMING t = T1080;
        int w = 0;
        *reg(0xFD8D8290) = 1u << 16;
        nop = 0;
        CHECK(set(1, 1, t) == STATUS_DEVICE_NOT_READY, "PD_VO1 off");
        *reg(0xFD8D8290) = 1u << 16 | 1u << 18;
        t.Fw = 1;
        CHECK(set(1, 1, t) == STATUS_NOT_SUPPORTED, "an unknown timing");
        for (int i = 0; i < nop; i++)
            w += op[i].Op == 'W';
        CHECK(w == 0 && H->Port[1].Live, "nothing was written");
    }
}

/* ---- the poll thread at work inside a mode set ---- */
static ULONG64 next_poll;
static int waits, unplug_at, unplug_port;
static void poller(void)
{
    if (waits++ == unplug_at)
        plug(unplug_port, NULL);
    if (now >= next_poll) {
        next_poll = now + 200 * 10000ull;
        poll_once();
    }
}

static int writes_of(int p, ULONG *Out)
{
    int n = 0;

    for (int i = 0; i < nop; i++)
        if (op[i].Op == 'W' && op[i].Pa != 0xFD58C308 && !(op[i].Pa >= port[p ^ 1].Ctl && op[i].Pa < port[p ^ 1].Ctl + 0x4000)) {
            Out[n++] = op[i].Pa;
            Out[n++] = op[i].Val;
        }
    return n;
}

static void unplug_other(void)
{
    static ULONG quiet[8192], busy[8192];
    int nq, nb, total;

    start(aoc, old, 3);
    (void)set(1, 2, T1080);
    waits = 0;
    unplug_at = -1;
    next_poll = ~0ull;
    tick = poller;
    nop = 0;
    CHECK(NT_SUCCESS(set(0, 0, T2160)), "quiet");
    tick = NULL;
    nq = writes_of(0, quiet);
    total = waits;
    for (int k = 0; k < total; k += k < 40 ? 1 : 7) {
        start(aoc, old, 3);
        H->DebounceMs = 300;
        CHECK(NT_SUCCESS(set(1, 2, T1080)), "HDMI1");
        run(1200);
        /* Gone at some wait of the mode set, or (the last debounce) before it. */
        waits = 0;
        unplug_at = k;
        unplug_port = 1;
        next_poll = now;
        tick = poller;
        nop = 0;
        CHECK(NT_SUCCESS(set(0, 0, T2160)), "HDMI0's mode set at %d", k);
        tick = NULL;
        nb = writes_of(0, busy);
        CHECK(nq == nb && !memcmp(quiet, busy, nq * 4), "unplug at %d changes HDMI0's mode set (%d, %d)", k, nq, nb);
        lit(0, 0, T2160, 1);
        run(1000);
        CHECK(told[1][0] == 1 && told[1][1] == 0 && told[0][0] == 0 && told[0][1] == 0, "one unplug, of HDMI1");
        CHECK(H->Port[1].Live, "its output is the commit's to switch off");
        park(1);
        dark(1, 2);
        lit(0, 0, T2160, 1);
        CHECK(hw_max < 10000, "HwLock %llu us", hw_max / 10);
    }
    /* Pulled just before: told while the mode set runs. */
    start(aoc, old, 3);
    H->DebounceMs = 300;
    run(1200);
    plug(1, NULL);
    run(400);
    unplug_at = -1;
    next_poll = now + 110 * 10000ull;
    tick = poller;
    (void)set(0, 0, T2160);
    tick = NULL;
    CHECK(told[1][0] == 1, "an unplug is told while the other port's mode set runs");
    printf("unplug of the other port at each of the %d waits of a mode set\n", total);
}

/* The monitor goes during its own mode set, at every wait of it. */
static void unplug_own(void)
{
    int total;

    start(old, aoc, 3);
    waits = 0;
    unplug_at = -1;
    next_poll = ~0ull;
    tick = poller;
    (void)set(1, 2, T2160);
    tick = NULL;
    total = waits;
    for (int k = 0; k < total; k += k < 60 ? 1 : 5) {
        ULONG64 t0;
        NTSTATUS st;

        start(old, aoc, 3);
        CHECK(NT_SUCCESS(set(0, 0, T1080)), "HDMI0");
        waits = 0;
        unplug_at = k;
        unplug_port = 1;
        next_poll = now;
        tick = poller;
        t0 = now;
        st = set(1, 2, T2160);
        tick = NULL;
        CHECK(now - t0 < 6000000, "bounded: %llu ms", (now - t0) / 10000);
        CHECK(NT_SUCCESS(st), "the output runs without a monitor (%x at %d)", st, k);
        lit(0, 0, T1080, 0);
        run(2000);
        CHECK(told[1][0] == 1 && told[0][0] == 0, "the unplug is told once");
        /* Plugged in again, the path kept: the sink gets its scrambling back. */
        plug(1, aoc);
        run(4000);
        CHECK(told[1][1] == 1, "and the plug");
        {
            MW_TIMING t = T2160;
            CHECK(MwHdmiPortSame(&A, 1, &t), "the same monitor: no mode set needed");
        }
        CHECK(port[1].Scdc[0x20] == 3 && H->Port[1].ScrRewrites == 1, "scrambling told again (%d)", k);
        lit(1, 2, T2160, 1);
    }
}

/* A mode set while the poll thread reads the other port's EDID, from a
 * monitor that never answers. */
static int did;
static void commits(void)
{
    if (did || !H->Port[1].Lock.Held)
        return;
    did = 1;
    cur = COMMIT;
    CHECK(NT_SUCCESS(set(0, 0, T1080)), "a mode set during the other port's EDID read");
    CHECK(H->Port[1].Lock.Held, "which still runs");
    cur = POLL;
}

static void edid_other(void)
{
    start(old, NULL, 3);
    run(1000);
    plug(1, aoc);
    port[1].Silent = 1;
    did = 0;
    tick = commits;
    run(3000);
    tick = NULL;
    CHECK(did, "it was tried");
    lit(0, 0, T1080, 0);
    CHECK(told[1][1] == 1 && H->Port[1].EdidSize == 0, "a monitor without an answer is still told");
    {
        MW_TIMING m[MW_HDMI_MODES];
        CHECK(MwHdmiPortModes(&A, 1, m) > 0, "with the safe modes");
    }
    CHECK(port_max[1] < 22000000, "an EDID read ends: %llu ms", port_max[1] / 10000);
    /* The port's own mode set and its EDID: the poll thread does not wait. */
    start(NULL, NULL, 3);
    H->DebounceMs = 230;
    run(400);
    plug(0, aoc);
    run(400);
    unplug_at = -1;
    next_poll = now + 40 * 10000ull;
    tick = poller;
    tries = 0;
    (void)set(0, 0, T1080);
    tick = NULL;
    CHECK(tries > 0 && told[0][1] == 0, "the EDID waits for the mode set, the poll thread does not");
    run(1000);
    CHECK(told[0][1] == 1 && H->Port[0].EdidSize == 256, "and comes after it");
}

/* ---- monitors ---- */
static void monitors(void)
{
    MW_TIMING t = T1080, u = T2160;
    UCHAR b[512];

    /* Two of a kind, the same EDID byte for byte. */
    start(aoc, aoc, 3);
    CHECK(NT_SUCCESS(set(0, 0, T2160)) && NT_SUCCESS(set(1, 2, T1080)), "twins");
    lit(0, 0, T2160, 1);
    lit(1, 2, T1080, 0);
    plug(0, NULL);
    run(2000);
    CHECK(told[0][0] == 1 && told[1][0] == 0, "one of the twins goes");
    CHECK(H->Port[1].Plug.Told && MwHdmiPortEdid(&A, 1, b, 512) == 256, "the other keeps its EDID");
    CHECK(MwHdmiPortSame(&A, 1, &t) && !MwHdmiPortSame(&A, 1, &u), "and its mode");
    plug(0, aoc);
    run(2000);
    CHECK(told[0][1] == 1 && told[1][1] == 0 && MwHdmiPortSame(&A, 0, &u), "and is back with its own");

    /* Moved from one port to the other. */
    start(aoc, NULL, 3);
    CHECK(NT_SUCCESS(set(0, 0, T2160)), "one monitor");
    plug(0, NULL);
    run(400);
    plug(1, aoc);
    run(4000);
    CHECK(norder == 2 && order_[0] == 0 && order_[1] == 3, "gone from HDMI0, then there on HDMI1");
    park(0);
    CHECK(!MwHdmiPortSame(&A, 1, &u), "HDMI1 needs a mode set of its own");
    CHECK(NT_SUCCESS(set(1, 2, T2160)), "it gets one");
    lit(1, 2, T2160, 1);
    dark(0, 0);
    /* A switch box: gone and there in the same poll. */
    plug(1, NULL);
    plug(0, aoc);
    norder = 0;
    run(4000);
    CHECK(norder == 2 && order_[0] == 2 && order_[1] == 1, "gone first, whichever port it is");

    /* Two different ones change places within the debounce. */
    start(aoc, old, 3);
    CHECK(NT_SUCCESS(set(0, 0, T1080)) && NT_SUCCESS(set(1, 2, T1080)), "two");
    plug(0, NULL);
    plug(1, NULL);
    run(400);
    plug(0, old);
    plug(1, aoc);
    run(4000);
    CHECK(told[0][0] == 1 && told[0][1] == 1 && told[1][0] == 1 && told[1][1] == 1, "each is another monitor");
    CHECK(norder == 4 && order_[0] == 0 && order_[1] == 1 && order_[2] == 2 && order_[3] == 3, "in pairs");
    CHECK(H->Port[1].L.Sink.Scdc && !H->Port[0].L.Sink.Scdc, "with its own sink");
    CHECK(!MwHdmiPortSame(&A, 0, &t) && !MwHdmiPortSame(&A, 1, &t), "the same timing needs a mode set");
    CHECK(NT_SUCCESS(set(0, 0, T1080)) && MwHdmiPortSame(&A, 0, &t), "once");

    /* Twins change places: nobody can tell, nothing is told. */
    start(aoc, aoc, 3);
    CHECK(NT_SUCCESS(set(0, 0, T2160)), "4K60");
    plug(0, aoc);
    plug(1, aoc);
    run(4000);
    CHECK(norder == 0 && port[0].Scdc[0x20] == 3, "nothing told, the scrambling written again");
    /* The same model with another serial number is another one. */
    plug(1, aoc2);
    run(4000);
    CHECK(told[1][0] == 1 && told[1][1] == 1 && told[0][0] == 0, "another serial number (%d)", norder);

    /* A loose plug: nothing until it is quiet. */
    start(aoc, old, 3);
    for (int i = 0; i < 20; i++) {
        plug(0, i & 1 ? aoc : NULL);
        run(400);
    }
    CHECK(norder == 0, "a bouncing plug is not told");
    run(3000);
    CHECK(norder == 0, "nor when it was the same monitor all along");
}

/* The interrupt: latched between two polls, by the lines or without. */
static int stuck;
static void sticky(ULONG Pa, ULONG V) { if (stuck) port[1].Ohpd = 1; }
static void irq(void)
{
    for (int lines = 3; lines <= 5; lines += 2) {
        start(aoc, old, lines);
        run(2000);
        /* Out and another in between two polls: only the latch saw it. */
        plug(1, aoc);
        CHECK(MwHdmiHpdIsr(&A) == (lines == 5), "claimed when it is ours (%d lines)", lines);
        CHECK(dpcs == (lines == 5) && H->Wake.Signalled == (lines == 5), "the poll thread is woken");
        port[1].Ohpd = 1;                               /* bounces while masked */
        CHECK(!MwHdmiHpdIsr(&A), "once a poll");
        run(3000);
        CHECK(told[1][0] == 1 && told[1][1] == 1 && told[0][0] == 0, "a swap between two polls is seen");
        CHECK(!MwHdmiHpdIsr(&A), "somebody else's interrupt is not claimed");
        CHECK(!(*reg(0xFD58C308) & (1u << 13 | 1u << 15)), "armed again");
        MwHdmiPortsStop(&A);
        CHECK((*reg(0xFD58C308) & (1u << 13 | 1u << 15)) == (1u << 13 | 1u << 15), "masked at the end");
        CHECK(!MwHdmiHpdIsr(&A) && set(0, 0, T1080) == STATUS_DEVICE_NOT_READY, "nothing after the stop");
    }
    /* A latch that never clears must not stop hot plug. */
    start(aoc, old, 3);
    stuck = 1;
    on_write = sticky;
    port[1].Ohpd = 1;
    run(3000);
    plug(1, NULL);
    run(3000);
    CHECK(told[1][0] == 1, "unplug with a stuck latch");
    stuck = 0;
}

/* The hot plug lines with nobody listening (Displays4 0): a level interrupt
 * comes back until the latch is cleared or masked. The latch is set before
 * the driver starts, by a cable plugged in while the firmware ran. */
static int hpd_level(void)
{
    ULONG m = *reg(0xFD58C308);
    return (port[0].Ohpd && !(m & 1u << 13)) || (port[1].Ohpd && !(m & 1u << 15));
}
static int nwr;
static ULONG wr_last;
static void count_wr(ULONG Pa, ULONG V) { nwr++; wr_last = Pa; }
/* MwInterruptRoutine's hot plug part, until the line is low. */
static int storm(int max)
{
    int n = 0;
    while (hpd_level() && n < max) {
        BOOLEAN mine = A.Hdmi.HpdIrqOn && MwHdmiHpdIsr(&A);
        MwIrqSeen(&A, mine);
        n++;
    }
    return n;
}
static void lines_quiet(void)
{
    for (int lines = 3; lines <= 5; lines += 2) {
        on_write = NULL;
        world(1);
        memset(&A, 0, sizeof(A));
        A.Gpu.Soc = &Soc88;
        A.IrqLines = lines;
        port[0].Ohpd = port[1].Ohpd = 1;
        nwr = 0;
        on_write = count_wr;
        CHECK(hpd_level(), "the latch is set and unmasked before the start");
        MwHpdLinesStart(&A);
        if (lines == 3) {
            CHECK(nwr == 0 && A.HpdGrf == NULL, "without the lines nothing is mapped or written");
            for (int i = 0; i < 5000; i++)
                MwIrqSeen(&A, FALSE);
            CHECK(nwr == 0 && !A.HpdLinesOff, "nor by interrupts that were nobody's");
            continue;
        }
        CHECK(nwr == 2 && wr_last == 0xFD58C308, "two writes, to SOC_CON2 (%d)", nwr);
        CHECK(!hpd_level() && !port[0].Ohpd && !port[1].Ohpd, "quiet before the display and the GPU start");
        port[0].Ohpd = port[1].Ohpd = 1;
        CHECK(!hpd_level(), "a plug later stays masked");
        /* Something unmasks it: the ISR ends that by itself. */
        *reg(0xFD58C308) = 0;
        CHECK(storm(100000) == MW_IRQ_IDLE, "the storm ends after %d", MW_IRQ_IDLE);
        CHECK(A.IrqStorms == 1 && A.HpdLinesOff, "counted, the lines are off");
        for (int i = 0; i < 3 * MW_IRQ_IDLE; i++)
            MwIrqSeen(&A, i % 500 == 499);
        CHECK(A.IrqStorms == 1, "interrupts with an owner in between are no storm");
        /* A driver restart starts over. */
        port[1].Ohpd = 1;
        *reg(0xFD58C308) = 0;
        MwHpdLinesStart(&A);
        CHECK(!hpd_level() && !A.HpdLinesOff, "a restart: quiet again, the lines allowed again");
    }
    /* Displays4: armed as before; after a storm polling goes on alone. */
    start(aoc, old, 5);
    run(2000);
    CHECK(!(*reg(0xFD58C308) & (1u << 13 | 1u << 15)), "the ports are armed after the quiet start");
    A.Hdmi.HpdIrqOn = FALSE;                            /* nobody claims */
    port[1].Ohpd = 1;
    on_write = NULL;                                    /* the ISR's writes */
    CHECK(storm(100000) == MW_IRQ_IDLE && A.IrqStorms == 1, "a storm with four displays ends too");
    on_write = watch;
    memset(told, 0, sizeof(told));
    plug(1, NULL);
    run(3000);
    CHECK(told[1][0] == 1, "unplug is still seen, by polling");
    CHECK((*reg(0xFD58C308) & (1u << 13 | 1u << 15)) == (1u << 13 | 1u << 15) && !hpd_level(), "not armed again");
}

/* One port fails, the other must not notice. */
static void failures(void)
{
    start(aoc, aoc, 3);
    H->Deep = MW_DEEP_ON;
    for (int p = 0; p < 2; p++) {
        H->Port[p].L.DeepMaxKhz = MwDeepMaxKhz(aoc, 256, H->Deep, 1);
        NEED(H->Port[p].L.DeepMaxKhz != 0);
    }
    port[1].NoPll10 = 1;
    CHECK(NT_SUCCESS(set(0, 0, T1080)) && NT_SUCCESS(set(1, 2, T1080)), "10 bits and a fall back");
    CHECK(H->Port[0].L.Bpc == 10 && H->Port[1].L.Bpc == 8 && H->Port[1].L.BpcWant == 10, "a depth each: %u %u",
          H->Port[0].L.Bpc, H->Port[1].L.Bpc);
    {
        MW_TIMING t = T1080;
        CHECK(MwHdmiPortSame(&A, 1, &t), "a mode that fell back is not set again and again");
    }
    port[1].NoPll = 1;
    CHECK(set(1, 2, T1080) == STATUS_IO_TIMEOUT, "PHY 1 dead");
    dark(1, 2);
    CHECK(H->Port[1].Err == STATUS_IO_TIMEOUT && H->Port[1].ErrStep == 3 && H->Port[0].Err == 0, "an error each");
    port[1].NoPll = 0;
    port[1].NoLanes = 1;
    CHECK(set(1, 2, T1080) == STATUS_IO_TIMEOUT && H->Port[1].ErrStep == 10, "no lanes");
    dark(1, 2);
    CHECK(H->Port[0].Live && H->Port[0].L.Bpc == 10 && (*reg(port[0].PhyGrf) & 1u << 7), "HDMI0 as it was");
    port[1].NoLanes = 0;
    CHECK(NT_SUCCESS(set(1, 2, T1080)), "HDMI1 works again");
    lit(1, 2, T1080, 0);
    vp_silent[2] = 1;
    CHECK(NT_SUCCESS(set(1, 2, T720)), "a port that never says it holds");
    lit(1, 2, T720, 0);
}

/* The muxes of DSP_IF_EN, and an HDMI output the firmware lit. */
static void adopt(void)
{
    unsigned vp;

    CHECK(MwR88OutVp(1u << 7, MW_R88_FW_DSI, 1, &vp) && vp == 2, "DSI1 on VP2");
    CHECK(MwR88OutVp(1u << 7 | 1u << 21, MW_R88_FW_DSI, 1, &vp) && vp == 3, "DSI1 on VP3");
    CHECK(MwR88OutVp(1u << 6 | 1u << 20, MW_R88_FW_DSI, 0, &vp) && vp == 3, "DSI0 on VP3");
    CHECK(!MwR88OutVp(1u << 6, MW_R88_FW_DSI, 1, &vp), "DSI1 off");
    CHECK(MwR88OutVp(1u << 5 | 2u << 18, MW_R88_FW_HDMI1, 0, &vp) && vp == 2, "HDMI1 on VP2");
    /* HDMI0 lit on VP2, wanted on VP0: parked, or moved by the mode set. */
    for (int parked = 0; parked < 2; parked++) {
        start(aoc, aoc, 3);
        MwHdmiPortsStop(&A);
        H->R88IfEn = if_en = OTHERS | 1u << 3 | 2u << 16;
        *reg(VOPB + 0x28) = H->R88IfEn;
        *reg(0xFD7C0000 + 0x300 + 112 * 4) = 1u << 11;
        *reg(port[0].PhyGrf) = 0xE0;
        on_write = NULL;
        MwHdmiPortsStart(&A);
        on_write = watch;
        {
            MW_TIMING z = { 0 }, t = T1080;
            CHECK(H->Port[0].Live && !H->Port[1].Live && H->Port[0].L.R88HdmiVp == 2, "HDMI0 is on VP2");
            CHECK(!MwHdmiPortSame(&A, 0, &t), "at no timing Windows could keep");
        }
        if (parked) {
            park(0);
            dark(0, 2);
        }
        CHECK(NT_SUCCESS(set(0, 0, T1080)), "HDMI0 on VP0");
        lit(0, 0, T1080, 0);
        CHECK(*reg(VOPB + 0xE00) & 0x80000000u, "VP2 is free");
        CHECK(NT_SUCCESS(set(1, 2, T1080)), "for HDMI1");
        lit(1, 2, T1080, 0);
        lit(0, 0, T1080, 0);
    }
}

#if defined(__has_include)
#if __has_include("../four-model/vop2_model.h")
#include "../four-model/vop2_model.h"
#define MODEL
/* The same writes into the register model of tests/four-model, which has
 * its own idea of what the VOP2 wants: DESIGN.md's four displays. */
static VM vm;
static void model_wr(ULONG Pa, ULONG V)
{
    watch(Pa, V);
    (void)VmWrPa(&vm, Pa, V);
    for (int p = 0; p < 2; p++)
        if (Pa == port[p].PhyGrf)
            vm.PhyKhz[p] = *reg(Pa) & 0x80 ? H->Port[p].L.A ? 148500 : 0 : 0;
}

static void model_set(int p, int vp, MW_TIMING T)
{
    VM_PICTURE pic;

    VmBegin(&vm, 1u << vp);
    CHECK(NT_SUCCESS(set(p, vp, T)), "mode set");
    VmEnd(&vm);
    VmCheck(&vm);
    CHECK(VmShows(&vm, vp, &pic) && pic.On && pic.Out == VM_HDMI0 + p && pic.HDisplay == T.HDisplay &&
          pic.VDisplay == T.VDisplay && pic.HTotal == T.HTotal, "the model shows HDMI%d on VP%d", p, vp);
}

static void model(void)
{
    start(aoc, aoc, 3);
    VmInit(&vm, VM_FW_PANEL_VP3);
    /* D's firmware, and the overlay of DESIGN.md section 3. */
    VmWr(&vm, VM_VOP, 0x604, 0x46571302);
    VmWr(&vm, VM_VOP, 0x608, 0xB4B47531);
    H->R88IfEn = if_en = vm.Ac[0x28 / 4];
    H->R88IfCtrl = 0x100;
    model_on = 1;
    on_write = model_wr;
    model_set(0, 0, T1080);
    model_set(1, 2, T1080);
    model_set(0, 0, T1080);
    VmBegin(&vm, 1u << 0);
    park(0);
    VmEnd(&vm);
    VmCheck(&vm);
    model_set(0, 0, T1080);
    for (unsigned i = 0; i < vm.Issues && i < VM_MAX_ISSUES; i++)
        printf("model: VP%d: %s\n", vm.Issue[i].Vp, vm.Issue[i].Text);
    CHECK(vm.Issues == 0, "%u issues", vm.Issues);
    model_on = 0;
    printf("the register model agrees\n");
}
#endif
#endif

static void on_write_win(ULONG Pa, ULONG V)
{
#ifdef MODEL
    (void)VmWrPa(&vm, Pa, V);
#endif
}

int main(void)
{
    edid_make(aoc, 1, 1);
    edid_make(aoc2, 2, 1);
    edid_make(old, 3, 0);
    both();
    unplug_other();
    unplug_own();
    edid_other();
    monitors();
    irq();
    lines_quiet();
    failures();
    adopt();
#ifdef MODEL
    model();
#endif
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
