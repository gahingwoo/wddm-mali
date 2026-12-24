// SPDX-License-Identifier: GPL-2.0
/*
 * drivers/maliwddm/rk3568_scan.h on a model of the RK3566's VOP2: its
 * windows' fetches through the two IOMMU instances, CFG_DONE without a
 * write mask, and the ports' interrupts. The page faults of the board run
 * of 2026-12-12 come out at the addresses the board reported.
 */
#include <stdio.h>
#include <string.h>
#include "../../drivers/maliwddm/rk3568_scan.h"

extern int fails, checks;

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

/* ---- the model ---- */

typedef struct {
    mwh_u32 Reg[0x4000 / 4];
    int StuckReset;             /* an instance whose reset never ends */
    int StuckOn;                /* instance 1 does not take PAGING_ON */
    unsigned Resets, Us;
    /* The identity ranges entered. */
    mwh_u32 Lo[4], Hi[4];
    unsigned Ranges;
} VOP;

static mwh_u32 *At(VOP *V, mwh_u32 Off)
{
    return &V->Reg[Off / 4];
}

static int Instance(mwh_u32 Off)
{
    return Off >= R68_VOP_MMU1 ? 1 : Off >= R68_VOP_MMU0 ? 0 : -1;
}

static mwh_u32 MRd(void *Ctx, mwh_u32 Off)
{
    VOP *v = Ctx;

    if (Instance(Off) >= 0 && (Off & 0xFF) == R68_MMU_INT_STATUS)
        return *At(v, Off) & *At(v, (Off & ~0xFFu) + R68_MMU_INT_MASK);
    if (Instance(Off) >= 0 && (Off & 0xFF) == R68_MMU_INT_RAWSTAT)
        return *At(v, (Off & ~0xFFu) + R68_MMU_INT_STATUS);
    return *At(v, Off);
}

static void MWr(void *Ctx, mwh_u32 Off, mwh_u32 Val)
{
    VOP *v = Ctx;
    int i = Instance(Off);

    if (i >= 0) {
        mwh_u32 b = Off & ~0xFFu, *st = At(v, b + R68_MMU_STATUS);
        switch (Off & 0xFF) {
        case R68_MMU_COMMAND:
            switch (Val) {
            case R68_MMU_CMD_PAGING_ON:
                if (!(i == 1 && v->StuckOn))
                    *st |= R68_MMU_ST_PAGING;
                break;
            case R68_MMU_CMD_PAGING_OFF:
                /* The board: not while a page fault is active. */
                if (!(*st & R68_MMU_ST_FAULT))
                    *st &= ~R68_MMU_ST_PAGING;
                break;
            case R68_MMU_CMD_STALL:
                if (*st & R68_MMU_ST_PAGING)
                    *st |= R68_MMU_ST_STALL;
                break;
            case R68_MMU_CMD_UNSTALL:
                *st &= ~R68_MMU_ST_STALL;
                break;
            case R68_MMU_CMD_RESET:
                v->Resets++;
                if (!v->StuckReset)
                    for (mwh_u32 o = 0; o < 0x28; o += 4)
                        *At(v, b + o) = o == R68_MMU_STATUS ? 0x18 : 0;
                break;
            }
            return;
        case R68_MMU_INT_CLEAR:
            *At(v, b + R68_MMU_INT_STATUS) &= ~Val;
            return;
        case R68_MMU_DTE_ADDR:
            *At(v, Off) = Val & 0xFFFFFFF0u;
            return;
        }
    }
    for (unsigned vp = 0; vp < R68_VPS; vp++) {
        if (Off == R68_VP_INT_CLR(vp)) {
            *At(v, R68_VP_INT_RAW(vp)) &= ~((Val >> 16) & Val);
            *At(v, R68_VP_INT_STATUS(vp)) &= ~((Val >> 16) & Val);
            return;
        }
        if (Off == R68_VP_INT_EN(vp)) {
            *At(v, Off) = (*At(v, Off) & ~(Val >> 16)) | (Val & (Val >> 16));
            return;
        }
    }
    *At(v, Off) = Val;          /* CFG_DONE too: no write mask on this SoC */
}

static void MUs(void *Ctx, mwh_u32 U)
{
    ((VOP *)Ctx)->Us += U;
}

static void Init(VOP *V, MW_R68_IO *Io)
{
    memset(V, 0, sizeof(*V));
    *At(V, R68_VOP_MMU0 + R68_MMU_STATUS) = *At(V, R68_VOP_MMU1 + R68_MMU_STATUS) = 0x18;
    Io->Ctx = V;
    Io->Rd = MRd;
    Io->Wr = MWr;
    Io->Us = MUs;
}

static void EnterRange(VOP *V, mwh_u32 Lo, mwh_u32 Hi)
{
    V->Lo[V->Ranges] = Lo & ~0xFFFu;
    V->Hi[V->Ranges++] = (Hi + 0xFFF) & ~0xFFFu;
}

/* Esmart window N read for Lines lines of its port. A mirror (Esmart1)
 * reads Esmart0's buffer with its own port's lines. The first page that is
 * not entered faults instance 1; what it was reading stops. 0: no fault. */
static mwh_u32 Fetch(VOP *V, unsigned Win, unsigned Lines)
{
    unsigned src = Win & ~1u;
    mwh_u32 a = *At(V, R68_ESMART(src) + R68_WIN_YRGB_MST);
    mwh_u32 end = a + *At(V, R68_ESMART(src) + R68_WIN_VIR) * 4 * Lines;

    if (!(*At(V, R68_VOP_MMU1 + R68_MMU_STATUS) & R68_MMU_ST_PAGING))
        return 0;
    for (a &= ~0xFFFu; a < end; a += 0x1000) {
        int in = 0;
        for (unsigned i = 0; i < V->Ranges; i++)
            in |= a >= V->Lo[i] && a < V->Hi[i];
        if (!in) {
            *At(V, R68_VOP_MMU1 + R68_MMU_STATUS) = 0x28B;
            *At(V, R68_VOP_MMU1 + R68_MMU_FAULT_ADDR) = a;
            *At(V, R68_VOP_MMU1 + R68_MMU_INT_STATUS) |= 1;
            return a;
        }
    }
    return 0;
}

static void FrameStart(VOP *V, unsigned Vp)
{
    *At(V, R68_VP_INT_RAW(Vp)) |= R68_INT_FS_FIELD | 1;
    *At(V, R68_VP_INT_STATUS(Vp)) = *At(V, R68_VP_INT_RAW(Vp)) & *At(V, R68_VP_INT_EN(Vp)) & 0xFFFF;
    *At(V, R68_CFG_DONE) &= ~(1u << Vp);
}

static void Win(VOP *V, unsigned N, mwh_u32 Addr, unsigned W, unsigned H)
{
    MW_REGW w[MW_R68_WIN_WRITES];
    unsigned n = MwR68WinWrites(N, Addr, W * 4, W, H, 1, w);

    for (unsigned i = 0; i < n; i++)
        *At(V, w[i].Off) = w[i].Val;
}

/* ---- the tests ---- */

#define PANEL_FB 0x7E780000u    /* ScanFbPa, 480x800 */
#define HDMI_FB  0x6FA00000u
#define DTE      0x12345001u
#define SLOT(n)  (0x10000000u + (n) * 0x1000000u)

static void Faults(void)
{
    VOP v;
    MW_R68_IO io;
    int any;

    /* 2026-12-12, first run: the panel's framebuffer entered to its end,
     * HDMI at 2560x1440 on Esmart1. The board: 0x7E8F7100. */
    Init(&v, &io);
    EnterRange(&v, PANEL_FB, PANEL_FB + 480 * 800 * 4);
    EnterRange(&v, HDMI_FB, HDMI_FB + 2560 * 1440 * 4);
    Win(&v, 0, PANEL_FB, 480, 800);
    Win(&v, 1, HDMI_FB, 2560, 1440);
    CHECK(MwR68MmuOn(&io, DTE, 0) && v.Resets == 0, "on, without a reset");
    CHECK(Fetch(&v, 0, 800) == 0, "the panel alone");
    CHECK(Fetch(&v, 1, 1440) == 0x7E8F7000u, "run 1");
    /* The runs after it, with 64 KB more. The board: 0x7E907200 and 0x7E907000. */
    Init(&v, &io);
    EnterRange(&v, PANEL_FB, PANEL_FB + 480 * 800 * 4 + 0x10000);
    EnterRange(&v, HDMI_FB, HDMI_FB + 2560 * 1440 * 4);
    Win(&v, 0, PANEL_FB, 480, 800);
    Win(&v, 1, HDMI_FB, 2560, 1440);
    CHECK(MwR68MmuOn(&io, DTE, 1), "on");
    CHECK(Fetch(&v, 1, 1440) == 0x7E907000u, "runs 2 and 3");

    /* The fault: the interrupt masks it, the reset ends it. */
    CHECK(MwR68IrqTake(&io, &any) == MW_R68_IRQ_FAULT && any, "fault taken");
    CHECK(MwR68IrqTake(&io, &any) == 0 && !any, "and quiet");
    CHECK(MwR68MmuFaulted(&io), "still faulted");
    CHECK(MwR68MmuOff(&io) && v.Resets == 2 && !MwR68MmuFaulted(&io), "off by the reset");
    CHECK((*At(&v, R68_VOP_MMU0 + R68_MMU_STATUS) & 1) == 0 && (*At(&v, R68_VOP_MMU1 + R68_MMU_STATUS) & 1) == 0,
          "both instances off");
    v.StuckReset = 1;
    *At(&v, R68_VOP_MMU1 + R68_MMU_STATUS) = 0x28B;
    CHECK(!MwR68MmuReset(&io) && v.Us <= 2 * 200 * 50 + 50, "a reset that does not end says so (%u us)", v.Us);

    /* As the driver sets it up now: HDMI on Smart0. */
    Init(&v, &io);
    EnterRange(&v, PANEL_FB, PANEL_FB + 480 * 800 * 4 + 0x10000);
    EnterRange(&v, HDMI_FB, HDMI_FB + 2560 * 1440 * 4);
    {
        MW_DUAL_WIN p, h;
        CHECK(MwR68DualWin(MW_DUAL_PANEL, 1, 1, R68_WIN_SMART0, &p) &&
                  MwR68DualWin(MW_DUAL_HDMI, 1, 1, R68_WIN_SMART0, &h), "windows");
        CHECK(MwR68ScanWindowsOk(1u << (p.Esmart + 2) | 1u << (h.Esmart + 2)), "neither is a mirror");
        Win(&v, p.Esmart, PANEL_FB, 480, 800);
        Win(&v, h.Esmart, HDMI_FB, 2560, 1440);
        CHECK(MwR68MmuOn(&io, DTE, 0) && Fetch(&v, p.Esmart, 800) == 0 && Fetch(&v, h.Esmart, 1440) == 0,
              "both displays, no fault");
    }
    CHECK(!MwR68ScanWindowsOk(0x02) && !MwR68ScanWindowsOk(0x0C) && !MwR68ScanWindowsOk(0x20) && MwR68ScanWindowsOk(0x15),
          "mirror windows");
    CHECK(MwR68WinBytes(480, 0x031F01DF) == 1536000 && MwR68WinBytes(0, 0x031F01DF) == 0 &&
              MwR68WinBytes(0xFFFF, 0xFFFFFFFF) == 0, "window bytes");
}

/* Two displays scanned out from slots, as the driver leaves them. */
static void Scanning(VOP *V, MW_R68_IO *Io)
{
    Init(V, Io);
    EnterRange(V, PANEL_FB, PANEL_FB + 480 * 800 * 4);
    EnterRange(V, HDMI_FB, HDMI_FB + 1920 * 1080 * 4);
    EnterRange(V, SLOT(0), SLOT(0) + 480 * 800 * 4);
    EnterRange(V, SLOT(1), SLOT(1) + 1920 * 1080 * 4);
    CHECK(MwR68MmuOn(Io, DTE, 0), "on");
    Win(V, 0, SLOT(0), 480, 800);
    Win(V, 2, SLOT(1), 1920, 1080);
}

/* scanout.c R68FaultOff's order: both windows to the framebuffers, then
 * the reset. Afterwards nothing is translated and nothing is wrong. */
static int Back(VOP *V, const MW_R68_IO *Io)
{
    *At(V, R68_ESMART(0) + R68_WIN_YRGB_MST) = PANEL_FB;
    *At(V, R68_ESMART(2) + R68_WIN_YRGB_MST) = HDMI_FB;
    return MwR68MmuReset(Io) && !(*At(V, R68_VOP_MMU0 + R68_MMU_STATUS) & 3) &&
           !(*At(V, R68_VOP_MMU1 + R68_MMU_STATUS) & 3) && Fetch(V, 0, 800) == 0 && Fetch(V, 2, 1080) == 0;
}

static void Fallback(void)
{
    VOP v;
    MW_R68_IO io;
    unsigned dry = 0;
    unsigned long long since = 0;
    int any;

    Scanning(&v, &io);
    CHECK(Fetch(&v, 0, 800) == 0 && Fetch(&v, 2, 1080) == 0, "both from their slots");
    CHECK(MwR68ScanBad(&io, DTE) == 0, "healthy");

    /* A page that is not entered. */
    *At(&v, R68_ESMART(2) + R68_WIN_YRGB_MST) = SLOT(3);
    CHECK(Fetch(&v, 2, 1080) == SLOT(3), "faults");
    CHECK(MwR68ScanBad(&io, DTE) == MW_R68_BAD_FAULT, "seen");
    CHECK(Back(&v, &io), "a fault falls back");

    /* A bus error, also after the interrupt has taken it. */
    Scanning(&v, &io);
    *At(&v, R68_VOP_MMU0 + R68_MMU_INT_STATUS) = R68_MMU_IRQ_BUS;
    CHECK(MwR68ScanBad(&io, DTE) == MW_R68_BAD_BUS, "bus error without an ISR");
    *At(&v, R68_VOP_MMU0 + R68_MMU_INT_MASK) = R68_MMU_IRQS;
    CHECK(MwR68IrqTake(&io, &any) == MW_R68_IRQ_FAULT && any, "taken");
    CHECK(MwR68IrqTake(&io, &any) == 0 && !any, "once");
    CHECK(MwR68ScanBad(&io, DTE) == MW_R68_BAD_BUS, "still there for the DPC");
    CHECK(Back(&v, &io), "a bus error falls back");
    *At(&v, R68_VOP_MMU0 + R68_MMU_INT_STATUS) = R68_MMU_IRQS;
    CHECK(MwR68MmuOn(&io, DTE, 0) && MwR68ScanBad(&io, DTE) == 0, "an old one does not count at the next start");

    /* An instance that lost its translation, or its directory. */
    Scanning(&v, &io);
    *At(&v, R68_VOP_MMU1 + R68_MMU_STATUS) = 0x18;
    CHECK(MwR68ScanBad(&io, DTE) == MW_R68_BAD_OFF, "one instance off");
    CHECK(Back(&v, &io), "falls back");
    Scanning(&v, &io);
    *At(&v, R68_VOP_MMU0 + R68_MMU_DTE_ADDR) = 0;
    CHECK(MwR68ScanBad(&io, DTE) == MW_R68_BAD_DTE, "another directory");

    /* A port that runs dry: for good, now and then, and one not asked about. */
    Scanning(&v, &io);
    for (unsigned i = 1; i < MW_R68_DRY_MAX; i++) {
        *At(&v, R68_VP_INT_RAW(0)) |= R68_INT_POST_BUF_EMPTY | 1;
        CHECK(MwR68Dry(&io, 3, &dry) == 0, "not yet (%u)", i);
    }
    *At(&v, R68_VP_INT_RAW(0)) |= R68_INT_POST_BUF_EMPTY;
    CHECK(MwR68Dry(&io, 3, &dry) == MW_R68_BAD_EMPTY, "half a second of it");
    CHECK(*At(&v, R68_VP_INT_RAW(0)) == 1, "only its own bit is cleared");
    dry = 0;
    any = 0;
    for (unsigned i = 0; i < 1000; i++) {
        if (i % 3 == 0)
            *At(&v, R68_VP_INT_RAW(1)) |= R68_INT_POST_BUF_EMPTY;
        any |= MwR68Dry(&io, 3, &dry) != 0;
    }
    CHECK(!any, "every third frame is not the end of it");
    dry = 0;
    *At(&v, R68_VP_INT_RAW(2)) |= R68_INT_POST_BUF_EMPTY;
    CHECK(MwR68Dry(&io, 3, &dry) == 0 && dry == 0, "a port that shows no primary");

    /* The guard. */
    CHECK(!MwR68IommuUse(0, 0) && !MwR68IommuUse(0, 1) && MwR68IommuUse(1, MW_R68_GUARD_CLEAR), "off, on");
    CHECK(!MwR68IommuUse(1, MW_R68_GUARD_TRYING) && !MwR68IommuUse(1, MW_R68_GUARD_FAILED), "not after a bad start");
    CHECK(MwR68IommuUse(2, MW_R68_GUARD_TRYING), "2: no guard");
    CHECK(!MwR68Proven(0, 1, &since) && !MwR68Proven(MW_R68_PROVE_MS - 1, 1, &since), "not proven yet");
    CHECK(MwR68Proven(MW_R68_PROVE_MS + 1, 1, &since), "proven");
    CHECK(!MwR68Proven(MW_R68_PROVE_MS + 2, 0, &since) && since == 0, "trouble starts it again");
    CHECK(!MwR68Proven(500000, 1, &since) && !MwR68Proven(500000 + MW_R68_PROVE_MS - 1, 1, &since) &&
              MwR68Proven(500000 + MW_R68_PROVE_MS, 1, &since), "from when it was good");
}

static void OnOff(void)
{
    VOP v;
    MW_R68_IO io;

    Init(&v, &io);
    CHECK(MwR68MmuOn(&io, DTE, 0) && *At(&v, R68_VOP_MMU0) == (DTE & ~0xFu) && *At(&v, R68_VOP_MMU1) == (DTE & ~0xFu),
          "directory");
    CHECK(*At(&v, R68_VOP_MMU0 + R68_MMU_INT_MASK) == 0 && (*At(&v, R68_VOP_MMU1 + R68_MMU_AUTO_GATING) >> 31),
          "no interrupt without an ISR; bit 31");
    CHECK(MwR68MmuOff(&io) && v.Resets == 0, "off without a reset");
    CHECK((*At(&v, R68_VOP_MMU0 + R68_MMU_STATUS) & 7) == 0, "nor stalled");
    CHECK(MwR68MmuOn(&io, DTE, 1) && *At(&v, R68_VOP_MMU1 + R68_MMU_INT_MASK) == 3, "with an ISR");
    CHECK(MwR68MmuOn(&io, DTE, 0) && v.Resets == 2, "left on by the last driver: reset first");
    /* Only one instance comes on: neither stays on. */
    Init(&v, &io);
    v.StuckOn = 1;
    CHECK(!MwR68MmuOn(&io, DTE, 0) && !(*At(&v, R68_VOP_MMU0 + R68_MMU_STATUS) & 1), "all or nothing");
}

static void CfgDone(void)
{
    VOP v;
    MW_R68_IO io;

    /* Two flips in one frame, the panel's (VP1) and then HDMI's (VP0). */
    Init(&v, &io);
    MWr(&v, R68_CFG_DONE, MwCfgDone(1));
    MWr(&v, R68_CFG_DONE, MwCfgDone(0));
    CHECK((*At(&v, R68_CFG_DONE) & 7) == 1, "the model: a plain write loses VP1's");
    MWr(&v, R68_CFG_DONE, MwR68CfgDoneVal(0, MwCfgDone(1)));
    MWr(&v, R68_CFG_DONE, MwR68CfgDoneVal(MRd(&v, R68_CFG_DONE), MwCfgDone(0)));
    CHECK((*At(&v, R68_CFG_DONE) & 0x8007) == 0x8003, "both kept");
    CHECK(MwR68CfgDoneVal(0xFFFF8002u, MwCfgDone(0)) == 0x18003u, "only the ports' bits are carried");
}

static void Vsync(void)
{
    VOP v;
    MW_R68_IO io;
    MW_R68_LATCH l = { 0, 0 };
    long long last[2];
    int any;

    Init(&v, &io);
    FrameStart(&v, 0);
    CHECK(MwR68IrqTake(&io, &any) == 0 && !any, "nothing enabled, nothing taken");
    MwR68IrqEnable(&io, 3);
    FrameStart(&v, 0);
    FrameStart(&v, 1);
    FrameStart(&v, 2);
    CHECK(MwR68IrqTake(&io, &any) == 3 && any, "both ports");
    CHECK(MwR68IrqTake(&io, &any) == 0 && !any, "cleared");
    CHECK(*At(&v, R68_VP_INT_RAW(0)) & 1, "a cause that is not enabled stays, for Vp0Standby's poll");
    MwR68IrqEnable(&io, 0);
    FrameStart(&v, 1);
    CHECK(MwR68IrqTake(&io, &any) == 0, "off again");

    /* A flip is reported at the frame start that took it. */
    CHECK(MwR68Latch(&l, 0x1000, 2, 1) == 0x1000, "the first; another port's bit is not looked at");
    CHECK(MwR68Latch(&l, 0x2000, 1, 1) == 0x1000, "written after the frame start: not yet");
    CHECK(MwR68Latch(&l, 0x2000, 0, 1) == 0x2000, "taken");
    CHECK(MwR68Latch(&l, 0x3000, 1, 1) == 0x2000 && MwR68Latch(&l, 0x3000, 1, 1) == 0x2000 &&
              MwR68Latch(&l, 0x3000, 1, 1) == 0x3000, "never for ever");

    /* The timer: only what the ports do not raise. 16.6667 ms. */
    last[0] = 1000000;
    last[1] = 0;
    CHECK(MwR68TimerSrcs(1166667, last, 2, 166667) == 2, "source 1 has no interrupt yet");
    last[1] = 1100000;
    CHECK(MwR68TimerSrcs(1200000, last, 2, 166667) == 0, "both have");
    CHECK(MwR68TimerSrcs(1333334, last, 2, 166667) == 1, "source 0's port stopped");
}

/* PowerResume on the RK3566 (docs/dev/POWER.md): the IOMMU across the
 * adapter's D3 and D0 with a hibernation between them, as scanout.c does
 * it there. D3: both windows on the framebuffers, translation off. The
 * board without power: every register of the VOP2 as the firmware leaves
 * it, the windows on the framebuffers again; the tables are memory and are
 * still entered. D0: translation on from nothing (no reset: no driver left
 * it on), then the windows on their slots, and no fetch faults. */
static void Hibernate(void)
{
    VOP v;
    MW_R68_IO io;

    Scanning(&v, &io);
    for (int i = 0; i < 50; i++) {
        mwh_u32 lo[4], hi[4];
        unsigned n = v.Ranges, us;

        CHECK(Fetch(&v, 0, 800) == 0 && Fetch(&v, 2, 1080) == 0, "round %d: scanned out", i);
        Win(&v, 0, PANEL_FB, 480, 800);
        Win(&v, 2, HDMI_FB, 1920, 1080);
        CHECK(MwR68MmuOff(&io) && v.Resets == 0, "round %d: off at D3 without a reset", i);
        CHECK(!((*At(&v, R68_VOP_MMU0 + R68_MMU_STATUS) | *At(&v, R68_VOP_MMU1 + R68_MMU_STATUS)) & R68_MMU_ST_PAGING),
              "round %d: both instances off", i);
        memcpy(lo, v.Lo, sizeof(lo));
        memcpy(hi, v.Hi, sizeof(hi));
        us = v.Us;
        Init(&v, &io);                  /* the power went, and the firmware ran */
        memcpy(v.Lo, lo, sizeof(lo));
        memcpy(v.Hi, hi, sizeof(hi));
        v.Ranges = n;
        v.Us = us;
        Win(&v, 0, PANEL_FB, 480, 800);
        Win(&v, 2, HDMI_FB, 1920, 1080);
        CHECK(*At(&v, R68_VOP_MMU0) == 0 && *At(&v, R68_VOP_MMU1) == 0, "round %d: no directory after the power cycle", i);
        CHECK(MwR68MmuOn(&io, DTE, 1) && v.Resets == 0, "round %d: on again at D0", i);
        CHECK(*At(&v, R68_VOP_MMU0) == (DTE & ~0xFu) && *At(&v, R68_VOP_MMU1) == (DTE & ~0xFu) &&
                  *At(&v, R68_VOP_MMU1 + R68_MMU_INT_MASK) == 3 && (*At(&v, R68_VOP_MMU1 + R68_MMU_AUTO_GATING) >> 31),
              "round %d: the directory, the interrupt and bit 31 again", i);
        Win(&v, 0, SLOT(0), 480, 800);
        Win(&v, 2, SLOT(1), 1920, 1080);
        CHECK(!MwR68MmuFaulted(&io) && MwR68ScanBad(&io, DTE) == 0, "round %d: nothing wrong", i);
    }
    CHECK(Fetch(&v, 0, 800) == 0 && Fetch(&v, 2, 1080) == 0 && v.Us < 50 * 100000, "after 50 (%u us)", v.Us);
}

void ScanTests(void)
{
    Faults();
    Fallback();
    OnOff();
    Hibernate();
    CfgDone();
    Vsync();
}
