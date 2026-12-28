// SPDX-License-Identifier: GPL-2.0
/*
 * Two displays on the RK3576 (HdmiExtend, HdmiDuplicate), and three with
 * DisplayPort over USB-C (UsbcDp): the driver's
 * display files whole on a pretend TaishanPi 3M, its panel on VP0 as the
 * firmware leaves it, HDMI plugged in. What each video port shows is read
 * from the registers and compared with what the arrangement asks for; the
 * second display's picture in Duplicate is read back pixel by pixel.
 */
#include "host.h"
#include "edid.h"

#define VOP(o) ((HwBoot >= BOOT_R76_DSI ? 0x27D00000u : 0xFDD90000u) + (o))
static UCHAR e1080[256], e1440[256];
static const char *what = "";

static TOPO T(int n, ULONG s0, ULONG t0, ULONG s1, ULONG t1)
{ TOPO t = { n, { { s0, t0 }, { s1, t1 } } }; return t; }

static void plug(const UCHAR *e)
{
    Bd.hpd[0] = e != NULL;
    Bd.edid[0] = e;
    Bd.edidBlocks[0] = 2;
    HwPut(0x2604A440u, e ? 1u << 3 | 1u << 6 : 0);
}

static int sink;                        /* a monitor on USB-C at start, UsbcDp 1 */
static void begin(const UCHAR *e, int dup)
{
    ForgetKept();
    if (Ad) memset(Ad, 0, sizeof(*Ad)), free(Ad), Ad = NULL;
    memset(&Bd, 0, sizeof(Bd));
    ClearSettings();
    SetSetting("HdmiHpd", 3);
    SetSetting("HdmiExtend", 1);
    if (dup) SetSetting("HdmiDuplicate", 1);
    if (sink) { SetSetting("UsbcDp", 1); Bd.dp = 1; Bd.dpEdid = e1440; }
    HwReset(BOOT_R76_DSI);
    plug(e);
    CHECK(AdapterStart() == 1, "start");
    Pump(8);
    CHECK(Ad->Hdmi.Children == 2 + sink && Ad->Hdmi.Sources == 2 + sink && !Ad->Hdmi.R88, "children %u, sources %u",
          Ad->Hdmi.Children, Ad->Hdmi.Sources);
}

/* What a port shows: its one layer's window. */
typedef struct { int on, esm; unsigned aw, ah, x, y, w, h, pitch, fb, scl, fac; } SHOWN;
static SHOWN shown(int vp)
{
    SHOWN s = { 0 };
    ULONG id = HwRd(VOP(MW_OVL_LAYER_SEL(vp))) & 0xF, b, v;

    if (HwRd(VOP(0xC00) + vp * 0x100) >> 31)
        return s;                               /* standby */
    for (s.esm = 0; s.esm < 4 && MwEsmartLayerId((unsigned)s.esm, (unsigned)vp) != id; s.esm++) ;
    if (s.esm == 4 || id == 0xF) return s;
    b = VOP(MW_ESMART_BASE(s.esm));
    if (!(HwRd(b + MW_ESMART_REGION0_CTRL) & 1) || (HwRd(b + MW_ESMART_PORT_SEL) & 3) != (ULONG)vp) return s;
    s.on = 1;
    v = HwRd(b + MW_ESMART_ACT_INFO); s.aw = (v & 0xFFFF) + 1; s.ah = (v >> 16) + 1;
    v = HwRd(b + MW_ESMART_DSP_INFO); s.w = (v & 0xFFFF) + 1; s.h = (v >> 16) + 1;
    v = HwRd(b + MW_ESMART_DSP_ST); s.x = v & 0xFFFF; s.y = v >> 16;
    s.pitch = HwRd(b + MW_ESMART_VIR) * 4;
    s.fb = HwRd(b + MW_ESMART_YRGB_MST);
    s.scl = HwRd(b + MW_ESMART_SCL_CTRL);
    s.fac = HwRd(b + MW_ESMART_SCL_FACTOR);
    return s;
}
/* DP's controller has the mode that is on the wire, and sends it. */
static int dpHolds(void)
{
    const MW_DP *D = &Ad->Hdmi.Dp;
    MW_DP_VIDEO v;

    MwDpVideo(&D->Wire, D->Rate, MW_DP_LANES, &v);
    return HwRd(0x27E40300u) >> 5 & 1 && HwRd(0x27E40310u) == v.Cfg1 && HwRd(0x27E40314u) == v.Cfg2 &&
           HwRd(0x27E40320u) == v.Cfg5 && HwRd(0x27E40324u) == v.Msa1 && HwRd(0x27E40330u) == v.Hblank;
}
/* A whole screen of w x h, one to one. */
static void whole(int vp, int esm, unsigned w, unsigned h)
{
    SHOWN s = shown(vp);
    CHECK(s.on && s.esm == esm && s.aw == w && s.ah == h && s.w == w && s.h == h && !s.x && !s.y && s.pitch == w * 4 &&
          (s.scl & 0x33) == 0, "%s: VP%d Esmart%d %ux%u at %u,%u %ux%u pitch %u scl %x", what, vp, s.esm, s.aw, s.ah, s.x, s.y,
          s.w, s.h, s.pitch, s.scl);
    if (vp == 1)
        CHECK(dpHolds() && Trace("Dp_VideoTries") == 1 && Trace("Dp_Status") == 0, "%s: DP has %x, tries %u, status %x", what,
              HwRd(0x27E40310u), Trace("Dp_VideoTries"), Trace("Dp_Status"));
}
/* The dw x dh desktop on a W x H screen: as large as it goes, its shape
 * kept, in the middle, from the buffer Duplicate copies into. */
static void letterboxed(unsigned dw, unsigned dh, unsigned W, unsigned H)
{
    SHOWN s = shown(0);
    unsigned w = dw * H < dh * W ? dw * H / dh : W, h = dw * H < dh * W ? H : dh * W / dw;

    CHECK(s.on && s.esm == 0 && s.aw == dw && s.ah == dh && s.pitch == dw * 4 && s.fb == Ad->Hdmi.ResPa.LowPart,
          "%s: Esmart%d reads %ux%u pitch %u at %x", what, s.esm, s.aw, s.ah, s.pitch, s.fb);
    CHECK(abs((int)(s.w - w)) <= 2 && abs((int)(s.h - h)) <= 2 && s.x + s.w <= W && s.y + s.h <= H &&
          abs((int)(W - s.w - 2 * s.x)) <= 1 && abs((int)(H - s.h - 2 * s.y)) <= 1, "%s: at %u,%u %ux%u", what, s.x, s.y, s.w, s.h);
    /* the last pixel read is in the picture (vop2_scale_factor, 16.16 up) */
    if (s.w > s.aw)
        CHECK((s.scl & 3) == 1 && ((ULONG64)(s.fac & 0xFFFF) * (s.w - 1) >> 16) < s.aw, "%s: across %x %x", what, s.scl, s.fac);
    if (s.h > s.ah)
        CHECK((s.scl >> 4 & 3) == 1 && ((ULONG64)(s.fac >> 16) * (s.h - 1) >> 16) < s.ah, "%s: down %x %x", what, s.scl, s.fac);
}

static ULONG *view(MW_ALLOCATION *a) { return (ULONG *)MwAllocKva(a, NULL); }
/* Three frames of source src; the pixels of the last. */
static MW_ALLOCATION *draw(ULONG src, UINT w, UINT h, ULONG tag)
{
    MW_ALLOCATION *p[2] = { Primary(src, w, h), Primary(src, w, h) };
    for (int f = 0; f < 3; f++) {
        ULONG *v = view(p[f & 1]);
        for (UINT i = 0; i < w * h; i++) v[i] = tag << 24 | f << 22 | i;
        Flip(src, p[f & 1]);
        /* a copy lets the host's other threads, and with them its clock, run too */
        for (int k = 0; k < 10 && (k < 2 || Ad->ShownSeq != Ad->FlipSeq); k++)
            RunVsync(40);
    }
    Unprimary(p[1]);
    return p[0];
}

/* Duplicate: the panel's picture is the primary's, HDMI's the desktop
 * upright, whatever the panel's rotation. */
static void duplicated(ULONG src, int rot, unsigned W, unsigned H, ULONG tag)
{
    const unsigned dw = rot % 180 ? 1280 : 800, dh = rot % 180 ? 800 : 1280;
    MW_ALLOCATION *p = draw(src, 800, 1280, tag);
    const ULONG *v = view(p), *c = (ULONG *)Ad->Hdmi.ResVa, *f = (ULONG *)Ad->FbVa;
    unsigned bad = 0, badPanel = 0;
    SHOWN s = shown(2);

    letterboxed(dw, dh, W, H);
    CHECK(s.on && s.esm == 1 && s.aw == 800 && s.ah == 1280 && s.fb == Ad->Fb.PhysicAddress.LowPart, "%s: the panel", what);
    for (unsigned y = 0; y < dh; y++)
        for (unsigned x = 0; x < dw; x++) {
            long col, row;
            MwRotPoint((unsigned)rot, 800, 1280, (long)x, (long)y, &col, &row);
            bad += c[y * dw + x] != v[row * 800 + col];
        }
    for (unsigned i = 0; i < 800 * 1280; i++)
        badPanel += f[i] != v[i];
    CHECK(bad == 0 && badPanel == 0, "%s: %u pixels wrong on HDMI, %u on the panel (%x, %x, not %x)", what, bad, badPanel, c[0], f[0], v[0]);
    Unprimary(p);
}

static int lit(void) { return !Ad->BlOff; }     /* the backlight, whose ramp is a timer the host does not run */

static void extended(unsigned W, unsigned H)
{
    TOPO t = T(2, 0, 0, 1, 1);
    CHECK(Set(&t) == 0, "%s: Extend", what);
    whole(2, 1, 800, 1280);
    whole(0, 0, W, H);
    CHECK(!Ad->Hdmi.Clone, "%s: still copying", what);
    Unprimary(draw(1, W, H, 1));
    Unprimary(draw(0, 800, 1280, 2));
    whole(2, 1, 800, 1280);
    whole(0, 0, W, H);
}

/* "PC screen only" and "Second screen only", back and forth, and an HDMI
 * mode set that fails. */
static void onlys(const UCHAR *e, unsigned W, unsigned H)
{
    TOPO panel = T(1, 0, 0, 0, 0), hdmi = T(1, 0, 1, 0, 0);

    begin(e, 0);
    for (int k = 0; k < 2; k++) {
        what = "HDMI alone";
        CHECK(Set(&hdmi) == 0 && !lit(), "%s", what);
        whole(0, 0, W, H);
        what = "the panel alone, after HDMI alone";
        CHECK(Set(&panel) == 0 && lit(), "%s: backlight %d", what, lit());
        whole(0, 0, 800, 1280);
    }
    what = "HDMI does not come up";
    HwPut(0x26032080u, 0);
    CHECK(Set(&hdmi) != 0 && lit(), "%s: backlight %d", what, lit());
    whole(0, 0, 800, 1280);
    HwPut(0x26032080u, 0xF);
    AdapterStop(1);
}

static void ways(const UCHAR *e, unsigned W, unsigned H)
{
    TOPO dup = T(2, 0, 0, 0, 1), dup1 = T(2, 1, 0, 1, 1), panel = T(1, 0, 0, 0, 0), hdmi = T(1, 0, 1, 0, 0);
    unsigned v0, v1;

    printf("== Duplicate and Extend, a %ux%u monitor\n", W, H);
    begin(e, 1);
    what = "at start";
    CHECK(Set(&panel) == 0, "panel alone");
    whole(0, 0, 800, 1280);

    what = "panel to Duplicate";
    CHECK(Set(&dup) == 0, "%s", what);
    v0 = VsyncBy[0]; v1 = VsyncBy[1];
    duplicated(0, 0, W, H, 3);
    CHECK(VsyncBy[0] > v0 && VsyncBy[1] - v1 == VsyncBy[0] - v0, "a vsync on each target: %u, %u", VsyncBy[0] - v0,
          VsyncBy[1] - v1);
    what = "Duplicate to Extend";
    extended(W, H);
    what = "Extend to Duplicate, on source 1";
    CHECK(Set(&dup1) == 0, "%s", what);
    duplicated(1, 0, W, H, 4);
    for (int rot = 90; rot < 360; rot += 90) {
        static char name[32];
        sprintf(name, "Duplicate turned by %d", rot);
        what = name;
        dup.p[0].rot = dup.p[1].rot = rot;
        CHECK(Set(&dup) == 0, "%s", what);
        duplicated(0, rot, W, H, (ULONG)rot);
    }
    dup.p[0].rot = dup.p[1].rot = 0;

    what = "Duplicate to the panel alone";
    CHECK(Set(&dup) == 0 && Set(&panel) == 0, "%s", what);
    whole(0, 0, 800, 1280);
    CHECK(!shown(2).on, "%s: VP2 is still on", what);
    Unprimary(draw(0, 800, 1280, 5));
    whole(0, 0, 800, 1280);

    what = "Duplicate to HDMI alone";
    CHECK(Set(&dup) == 0 && Set(&hdmi) == 0, "%s", what);
    whole(0, 0, W, H);
    Unprimary(draw(0, W, H, 6));
    whole(0, 0, W, H);

    what = "HDMI alone to Duplicate, and unplugged";
    CHECK(Set(&dup) == 0, "%s", what);
    duplicated(0, 0, W, H, 7);
    plug(NULL);
    Pump(12);
    CHECK(Told[1] == 0 && Set(&panel) == 0, "%s", what);
    whole(0, 0, 800, 1280);
    plug(e);
    Pump(12);
    CHECK(Told[1] == 1 && Set(&dup) == 0, "%s: plugged in again", what);
    duplicated(0, 0, W, H, 8);

    /* The next driver, or the next start, finds the panel as the firmware
     * had it, and this one drives it. */
    for (int k = 0; k < 3; k++) {
        TOPO ext = T(2, 0, 0, 1, 1);
        const TOPO *from[3] = { &dup, &ext, &hdmi };
        static const char *const names[3] = { "a restart in Duplicate", "a restart in Extend", "a restart on HDMI alone" };

        what = names[k];
        CHECK(Set(from[k]) == 0, "%s", what);
        AdapterStop(1);
        whole(0, 0, 800, 1280);
        CHECK(shown(0).fb == 0xED000000u && !shown(2).on, "%s: the panel's framebuffer, VP2 off", what);
        CHECK(AdapterStart() == 1, "%s", what);
        Pump(8);
        CHECK(Ad->Hdmi.Children == 2 && Ad->Hdmi.Sources == 2 && Set(&panel) == 0, "%s: %u children", what, Ad->Hdmi.Children);
        Unprimary(draw(0, 800, 1280, 9));
        whole(0, 0, 800, 1280);
        CHECK(Set(&dup) == 0, "%s", what);
        duplicated(0, 0, W, H, 10);
    }
    AdapterStop(1);
}

/* The panel, HDMI and DP: every set of them, from any set to any other, and
 * every source on every output. What is not in use is dark. */
static void three(void)
{
    static const ULONG perm[6][3] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 } };
    TOPO dup = T(2, 0, 0, 0, 2), all = { 3, { { 0, 0 }, { 1, 1 }, { 2, 2 } } }, panel = T(1, 0, 0, 0, 0);
    char name[64];

    printf("== the panel, HDMI and USB-C\n");
    sink = 1;
    begin(e1080, 1);
    CHECK(Ad->Hdmi.Dp.Connected && Told[2] == 1, "DP is seen");
    /* its 2560x1440 is not offered: Esmart3 has a 2K line buffer (dp_calc.h MwEsmartMaxW) */
    for (int from = 1; from < 8; from++)
        for (int to = 1; to < 8; to++)
            for (int k = 0; k < 2; k++) {
                const int m = k ? to : from;
                TOPO t = { 0 };

                for (ULONG o = 0; o < 3; o++)
                    if (m >> o & 1) { t.p[t.n].src = perm[(from + to) % 6][t.n]; t.p[t.n++].tgt = o; }
                sprintf(name, "outputs %d to %d%s", from, to, k ? "" : ", before");
                what = name;
                CHECK(Set(&t) == 0, "%s", what);
                if (m & 1) whole(m & 2 ? 2 : 0, m & 2 ? 1 : 0, 800, 1280);
                if (m & 2) whole(0, 0, 1920, 1080);
                if (m & 4) whole(1, 3, 1920, 1080);
                CHECK(lit() == (m & 1), "%s: backlight %d", what, lit());
                CHECK(shown(1).on == !!(m & 4) && shown(2).on == ((m & 3) == 3), "%s: a port too many", what);
                for (int i = 0; i < t.n; i++) {
                    static const UINT size[3][2] = { { 800, 1280 }, { 1920, 1080 }, { 1920, 1080 } };
                    unsigned v = VsyncBy[t.p[i].tgt];
                    Unprimary(draw(t.p[i].src, size[t.p[i].tgt][0], size[t.p[i].tgt][1], 1));
                    CHECK(VsyncBy[t.p[i].tgt] > v, "%s: no vsync for output %u", what, t.p[i].tgt);
                }
            }

    /* The panel's desktop on the USB-C monitor, HDMI off, and out of it. */
    what = "Duplicate with USB-C";
    CHECK(Set(&dup) == 0, "%s", what);
    whole(0, 0, 800, 1280);
    {
        SHOWN s = shown(1);
        MW_ALLOCATION *p = draw(0, 800, 1280, 2);
        CHECK(s.on && s.esm == 3 && s.aw == 800 && s.ah == 1280 && s.h == 1080 && s.fb == Ad->Hdmi.Dp.ResPa.LowPart,
              "%s: Esmart%d %ux%u to %ux%u", what, s.esm, s.aw, s.ah, s.w, s.h);
        CHECK(memcmp(Ad->Hdmi.Dp.ResVa, view(p), 800 * 1280 * 4) == 0, "%s: its picture", what);
        Unprimary(p);
    }
    what = "from that to all three";
    CHECK(Set(&all) == 0, "%s", what);
    whole(2, 1, 800, 1280); whole(0, 0, 1920, 1080); whole(1, 3, 1920, 1080);

    what = "a mode set of one leaves the others";
    all.p[1].w = 1280; all.p[1].h = 720;
    HwLogReset();
    CHECK(Set(&all) == 0, "%s", what);
    for (unsigned i = 0; i < HwLogN; i++)
        CHECK((HwLog[i].pa & ~0xFFu) != VOP(0xD00) && (HwLog[i].pa & ~0xFFu) != VOP(0xE00) &&
              (HwLog[i].pa & ~0xFFFu) != 0x27E40000u, "%s: %x = %x", what, HwLog[i].pa, HwLog[i].v);
    whole(2, 1, 800, 1280); whole(0, 0, 1280, 720); whole(1, 3, 1920, 1080);

    /* The video registers lose their writes: once, and for good. The mode set
     * says so and goes on either way. */
    for (int drop = 1; drop < 4; drop++) {
        what = "DP's video registers do not take";
        CHECK(Set(&panel) == 0, "%s", what);
        HwPut(0x27E40310u, 0x02800280);
        DpDrop = drop;
        CHECK(Set(&all) == 0, "%s", what);
        CHECK(Trace("Dp_VideoTries") == 2 && dpHolds() == (drop == 1) && Trace("Dp_VideoLost") == (drop == 1 ? 0xDEADDEAD : (ULONG)drop - 1) &&
              (Trace("Dp_Status") == 0) == (drop == 1), "%s: %d, tries %u, lost %u, status %x", what, drop,
              Trace("Dp_VideoTries"), Trace("Dp_VideoLost"), Trace("Dp_Status"));
        DpDrop = 0;
    }
    what = "and take again";
    CHECK(Set(&panel) == 0 && Set(&all) == 0, "%s", what);
    whole(1, 3, 1920, 1080);

    what = "handed back with three";
    AdapterStop(1);
    whole(0, 0, 800, 1280);
    CHECK(!shown(1).on && !shown(2).on, "%s", what);
    CHECK(AdapterStart() == 1 && Set(&panel) == 0, "%s", what);
    whole(0, 0, 800, 1280);
    AdapterStop(1);

    printf("== USB-C without a monitor, and without HdmiExtend\n");
    sink = 0;
    begin(e1080, 0);
    SetSetting("UsbcDp", 1);
    AdapterStop(1);
    CHECK(AdapterStart() == 1 && Ad->Hdmi.Children == 2 && !Ad->Hdmi.Dp.On, "no monitor, no output");
    AdapterStop(1);
    Bd.dp = 1; Bd.dpEdid = e1440;
    SetSetting("HdmiExtend", 0);
    CHECK(AdapterStart() == 1 && Ad->Hdmi.Sources == 1 && !Ad->Hdmi.Dp.On, "one source: no DP next to the panel");
    AdapterStop(1);
}

/* ---- a stop with HDMI and USB-C (an HDMI boot) ----
 *
 * After it every window that is on reads memory that stays allocated, at its
 * physical address (the IOMMU is off); DP is off; HDMI's picture is the one
 * handed over; and the next start has both displays again, without new memory
 * for the second one (there may be none). */
static void windowsOwned(void)
{
    for (int e = 0; e < 4; e++) {
        ULONG b = VOP(MW_ESMART_BASE(e)), act = HwRd(b + MW_ESMART_ACT_INFO);
        ULONG64 n = (ULONG64)HwRd(b + MW_ESMART_VIR) * 4 * ((act >> 16) + 1);
        if (HwRd(b + MW_ESMART_REGION0_CTRL) & 1)
            CHECK(Owned(HwRd(b + MW_ESMART_YRGB_MST), n), "%s: Esmart%d reads %llx bytes at %x, not ours", what, e,
                  (unsigned long long)n, HwRd(b + MW_ESMART_YRGB_MST));
    }
    CHECK(!(HwRd(VOP(0x7E04)) & 1) && !(HwRd(VOP(0x7F04)) & 1), "%s: the IOMMU is on", what);
}

static void stopped(unsigned W, unsigned H)
{
    AdapterStop(1);
    windowsOwned();
    whole(0, 0, W, H);
    CHECK(shown(0).fb == post.PhysicAddress.LowPart && post.Width == W && post.Height == H && post.Pitch == W * 4,
          "%s: handed over %ux%u at %x, HDMI shows %x", what, post.Width, post.Height, post.PhysicAddress.LowPart, shown(0).fb);
    CHECK(!shown(1).on && !(HwRd(0x27E40300u) & 1u << 5), "%s: DP is still on", what);
}

static void hdmiAndDp(void)
{
    static const char *const names[] = { "HDMI 0, DP 1", "DP 0, HDMI 1", "HDMI alone", "DP alone", "DP alone after both",
                                         "nothing", "DP alone after HDMI on source 0" };
    TOPO both = T(2, 0, 0, 1, 1), swap = T(2, 0, 1, 1, 0), hdmi = T(1, 0, 0, 0, 0), dp = T(1, 0, 1, 0, 0), none = { 0 };

    printf("== a stop with HDMI and USB-C\n");
    ForgetKept();
    if (Ad) memset(Ad, 0, sizeof(*Ad)), free(Ad), Ad = NULL;
    memset(&Bd, 0, sizeof(Bd));
    ClearSettings();
    SetSetting("UsbcDp", 1);
    Bd.dp = 1; Bd.dpEdid = e1080;
    HwReset(BOOT_R76_HDMI);
    plug(e1440);
    for (int round = 0; round < 21; round++) {
        const int k = round % 7;
        MW_ALLOCATION *a = NULL, *b = NULL, *c;
        char name[80];

        sprintf(name, "round %d, %s", round, names[k]);
        what = name;
        if (round == 1) Bd.ramMb = 80;          /* from here on no room for more than there was */
        CHECK(AdapterStart() == 1, "%s: start", what);
        Pump(8);
        CHECK(Ad->Hdmi.Dp.On && Ad->Hdmi.Children == 2 && Ad->Hdmi.Switch, "%s: %u displays, DP memory %x", what,
              Ad->Hdmi.Children, Trace("Dp_Reserve"));
        if (k != 3 && k != 2) {
            CHECK(Set(&swap) == 0, "%s", what);
            a = draw(0, 1920, 1080, 1); b = draw(1, 2560, 1440, 2);
            whole(0, 0, 2560, 1440); whole(1, 1, 1920, 1080);
        }
        if (k == 0 || k == 6) {
            c = a; CHECK(Set(&both) == 0, "%s", what); Unprimary(c); Unprimary(b);
            a = draw(0, 2560, 1440, 3); b = draw(1, 1920, 1080, 4);
        }
        if (k == 2) { CHECK(Set(&hdmi) == 0, "%s", what); a = draw(0, 2560, 1440, 5); }
        if (k == 3 || k == 4 || k == 6) {
            CHECK(Set(&dp) == 0, "%s", what);
            if (a) Unprimary(a);
            if (b) Unprimary(b);
            b = NULL; a = draw(0, 1920, 1080, 6);
            whole(1, 1, 1920, 1080);
            CHECK(Owned(shown(0).fb, 1920 * 1080 * 4), "%s: HDMI without a path reads %x", what, shown(0).fb);
        }
        if (k == 5) CHECK(Set(&none) == 0, "%s", what);
        stopped(round >= 3 || k != 3 ? 2560 : 1920, round >= 3 || k != 3 ? 1440 : 1080);
        if (a) Unprimary(a);
        if (b) Unprimary(b);
    }
    ForgetKept();
}

/* The next start after a driver without the rule above: DP's framebuffer
 * handed over as the screen, VP1 on, HDMI's window at an IO address, HDMI's
 * own buffer freed (board, 2026-12-24). ramMb: with memory for DP again, and
 * without. */
static void afterOld(ULONG ramMb, int sinkBack)
{
    TOPO dp = T(1, 0, 1, 0, 0), swap = T(2, 0, 1, 1, 0), hdmi = T(1, 0, 0, 0, 0);
    DXGK_DISPLAY_INFORMATION d;
    char name[80];

    sprintf(name, "after an older driver, %u MB, DP %s", ramMb, sinkBack ? "there" : "gone");
    what = name;
    ForgetKept();
    if (Ad) memset(Ad, 0, sizeof(*Ad)), free(Ad), Ad = NULL;
    memset(&Bd, 0, sizeof(Bd));
    Bd.dp = 1; Bd.dpEdid = e1080;
    HwReset(BOOT_R76_HDMI);
    plug(e1440);
    CHECK(AdapterStart() == 1, "%s", what);
    Pump(8);
    CHECK(Set(&hdmi) == 0 && Set(&dp) == 0, "%s", what);
    whole(1, 1, 1920, 1080);
    d = Ad->Fb;
    HwPut(VOP(0x1814), 0x10000000u);
    Ad->Hdmi.WinReg[0][1] = 0x10000000u;
    MmFreeContiguousMemorySpecifyCache(Ad->Hdmi.ResVa, Ad->Hdmi.ResBytes + PAGE_SIZE, MmWriteCombined);
    Ad->Hdmi.ResVa = NULL;
    MwAdapterStop(Ad);
    post = d;
    Bd.ramMb = ramMb;
    Bd.dp = sinkBack;
    CHECK(AdapterStart() == 1, "%s", what);
    Pump(8);
    CHECK(Trace("Fb_NotHdmi") == 1 && !(HwRd(VOP(0x1810)) & 1), "%s: HDMI's window is still on", what);
    CHECK(!shown(1).on && Trace("Dp_LeftOn") == 1, "%s: VP1 is still on", what);
    CHECK(Ad->Hdmi.Dp.On == sinkBack, "%s: DP %d", what, Ad->Hdmi.Dp.On);
    CHECK(Set(sinkBack ? &swap : &hdmi) == 0, "%s", what);
    whole(0, 0, 2560, 1440);
    if (sinkBack) whole(1, 1, 1920, 1080);
    CHECK(!sinkBack || shown(0).fb != shown(1).fb, "%s: both show one buffer", what);
    stopped(2560, 1440);
    CHECK(AdapterStart() == 1 && Ad->Hdmi.Switch, "%s: once more", what);
    AdapterStop(1);
}

/* The same rule on the RK3588: HDMI and DP without a panel, and next to it. */
static void rk3588(int boot)
{
    ForgetKept();
    if (Ad) memset(Ad, 0, sizeof(*Ad)), free(Ad), Ad = NULL;
    memset(&Bd, 0, sizeof(Bd));
    HwReset(boot);
    Bd.hpd[0] = 1; Bd.edid[0] = e1440; Bd.edidBlocks[0] = 2; Bd.dp = 1; Bd.dpEdid = e1080;
    HwPut(0xFD58C384u, 0x1Fu << 16);
    for (int round = 0; round < 8; round++) {
        TOPO t = { 0 };
        ULONG n, dpT;
        char name[60];

        sprintf(name, "RK3588 %s, round %d", boot == BOOT_HDMI0 ? "HDMI and DP" : "panel, HDMI and DP", round);
        what = name;
        CHECK(AdapterStart() == 1, "%s: start", what);
        Pump(8);
        n = Ad->Hdmi.Children; dpT = n - 1;
        CHECK(Ad->Hdmi.Dp.On && n == (boot == BOOT_HDMI0 ? 2u : 3u), "%s: %u displays", what, n);
        if (round % 4 == 3) { t.n = 1; t.p[0].tgt = dpT; }
        else for (ULONG i = 0; i < n; i++) { t.p[t.n].src = i; t.p[t.n++].tgt = (i + round) % n; }
        CHECK(Set(&t) == 0, "%s", what);
        CHECK(!(HwRd(VOP(0xD00)) >> 31), "%s: DP is not on", what);
        AdapterStop(1);
        windowsOwned();
        CHECK(HwRd(VOP(0xD00)) >> 31, "%s: VP1 is still on", what);
        CHECK(Owned(post.PhysicAddress.LowPart, (ULONG64)post.Pitch * post.Height), "%s: what is handed over", what);
    }
    ForgetKept();
}

/* ---- no memory in one piece after the first start ----
 *
 * TaishanPi 4M, 2026-12-25: the panel alone, 25 stops and starts; from the
 * 15th on no framebuffer for HDMI, one child, no EDID for the panel, and
 * Windows took it for another monitor. */
static ULONG panelEdid(UCHAR e[128])
{
    DXGK_DEVICE_DESCRIPTOR d = { 0, 128, e };

    memset(e, 0, 128);
    return (ULONG)MwQueryDeviceDescriptor(Ad, 0, &d);
}
static BOOLEAN isMwd(const UCHAR e[128]) { return e[8] == 0x36 && e[9] == 0xE4 && e[10] == 1 && e[11] == 0; }

static void world(int boot)
{
    if (Ad && Ad->Hdmi.Started) AdapterStop(0);
    ForgetKept();
    if (Ad) memset(Ad, 0, sizeof(*Ad)), free(Ad), Ad = NULL;
    memset(&Bd, 0, sizeof(Bd));
    ClearSettings();
    HwReset(boot);
    HwPut(0xFD58C384u, 0);
}

static void restarts(int boot, const char *board, int hdmi, int four)
{
    TOPO one = T(1, 0, 0, 0, 0);
    ULONG res = 0, pa = 0, live = 0;
    UCHAR first[128], e[128];
    char name[80];

    world(boot);
    if (four) SetSetting("Displays4", 1);
    if (boot == BOOT_R76_DSI) SetSetting("HdmiHpd", 3);
    if (hdmi && boot == BOOT_HDMI0) { Bd.hpd[0] = 1; Bd.edid[0] = e1440; Bd.edidBlocks[0] = 2; HwPut(0xFD58C384u, 0x1Fu << 16); }
    if (hdmi && boot != BOOT_HDMI0) plug(e1440);
    for (int k = 0; k < 25; k++) {
        ULONG now;
        sprintf(name, "%s, start %d", board, k + 1);
        what = name;
        CHECK(AdapterStart() == 1, "%s", what);
        now = four ? (ULONG)Ad->Hdmi.Out[1].FbBytes + (ULONG)Ad->Hdmi.Out[2].FbBytes : (ULONG)Ad->Hdmi.ResBytes;
        if (k == 0) res = now;
        CHECK(now == res && res != 0, "%s: %u bytes of framebuffers, %u at first", what, now, res);
        if (!four) CHECK(Ad->Hdmi.Switch && Ad->Hdmi.Expose, "%s: no mode sets", what);
        CHECK(Ad->Hdmi.Children == (hdmi ? 1u : four ? Ad->Hdmi.Children : 2u), "%s: %u children", what, Ad->Hdmi.Children);
        if (!hdmi && !four) {
            if (k == 0) pa = Ad->Hdmi.ResPa.LowPart;
            CHECK(Ad->Hdmi.ResPa.LowPart == pa, "%s: another buffer", what);
        }
        if (!hdmi && HwBoot < BOOT_R76_DSI) {
            CHECK(panelEdid(k ? e : first) == 0 && isMwd(first), "%s: the panel's EDID", what);
            CHECK(k == 0 || memcmp(first, e, 128) == 0, "%s: another EDID", what);
        }
        if (!four) {
            one.p[0].tgt = 0;
            CHECK(Set(&one) == 0, "%s: a commit", what);
            if (hdmi) { one.p[0].w = k & 1 ? 1280 : 1920; one.p[0].h = k & 1 ? 720 : 1080; CHECK(Set(&one) == 0, "%s: a mode set", what); one.p[0].w = one.p[0].h = 0; }
        }
        Pump(2);
        AdapterStop(1);
        CHECK(Trace("Fb_Lost") == 0, "%s: lost", what);
        CHECK(!(HwRd(VOP(0x7E04)) & 1) && !(HwRd(VOP(0x7F04)) & 1), "%s: the IOMMU is on", what);
        if (k == (hdmi ? 1 : 0)) { Bd.ramMb = 1; live = MmLive(); }     /* nothing new from here on */
        if (k > 1) CHECK(MmLive() == live, "%s: %u blocks, %u before", what, MmLive(), live);
    }
}

/* No framebuffer for HDMI from the start on. */
static void identity(void)
{
    UCHAR with[128], e[128];
    DXGK_CHILD_DESCRIPTOR c[4];

    what = "the panel's identity";
    world(BOOT_DSI_VP2);
    CHECK(AdapterStart() == 1 && Ad->Hdmi.Children == 2 && panelEdid(with) == 0 && isMwd(with), "%s: with HDMI", what);
    world(BOOT_DSI_VP2);
    Bd.ramMb = 1;
    CHECK(AdapterStart() == 1 && Ad->Hdmi.Children == 1 && !Ad->Hdmi.Switch, "%s: %u children", what, Ad->Hdmi.Children);
    CHECK(panelEdid(e) == 0 && memcmp(e, with, 128) == 0, "%s: another monitor without HDMI", what);
    CHECK(MwQueryChildRelations(Ad, c, sizeof(c)) == 0 && c[0].ChildUid == 0 &&
          c[0].ChildCapabilities.Type.VideoOutput.InterfaceTechnology == D3DKMDT_VOT_INTERNAL, "%s: the output", what);
    /* Where the panel had none it still has none. */
    world(BOOT_DSI_VP2);
    SetSetting("HdmiHpd", 1);
    CHECK(AdapterStart() == 1 && panelEdid(e) != 0, "%s: HdmiHpd 1", what);
    for (int ram = 0; ram < 2; ram++) {
        world(BOOT_R76_DSI);
        SetSetting("HdmiHpd", 3);
        Bd.ramMb = ram;
        CHECK(AdapterStart() == 1 && panelEdid(e) != 0, "%s: RK3576, %d", what, ram);
    }
    /* HDMI turned off by the setting: the spare buffer goes. */
    world(BOOT_DSI_VP2);
    CHECK(AdapterStart() == 1, "start");
    AdapterStop(1);
    CHECK(MmLive() == 1, "kept %u", MmLive());
    SetSetting("HdmiHpd", 0);
    CHECK(AdapterStart() == 1, "start");
    AdapterStop(1);
    CHECK(MmLive() == 0, "HdmiHpd 0: %u blocks stay", MmLive());
}

/* No panel and no monitor at the start: the firmware's 1920x1080 counts as
 * connected. The first monitor plugged in is told to Windows as a new one,
 * with its own modes. */
static void late(void)
{
    TOPO t = T(1, 0, 0, 0, 0);

    what = "HDMI later";
    for (int commit = 0; commit < 2; commit++) {
        ForgetKept();
        if (Ad) memset(Ad, 0, sizeof(*Ad)), free(Ad), Ad = NULL;
        memset(&Bd, 0, sizeof(Bd));
        ClearSettings();
        HwReset(BOOT_R76_HDMI);
        plug(NULL);
        CHECK(AdapterStart() == 1, "start");
        Pump(10);
        CHECK(Ad->Hdmi.Connected && Ad->Hdmi.Level == 3, "%s: connected %d, level %u", what, Ad->Hdmi.Connected, Ad->Hdmi.Level);
        if (commit)                         /* Windows sets a mode without a monitor */
            CHECK(Set(&t) == 0, "%s: the commit without a monitor", what);
        CHECK(!Offered(&t, 0, 2560, 1440, 0), "%s: 2560x1440 without a monitor", what);
        Indicates = 0;
        plug(e1440);
        Pump(20);
        CHECK(Told[0] == 1 && Indicates >= 2, "%s: told %d, %u times", what, Told[0], Indicates);
        CHECK(Ad->Hdmi.EdidSize == 256, "%s: EDID %u bytes", what, Ad->Hdmi.EdidSize);
        CHECK(Offered(&t, 0, 2560, 1440, 0), "%s: no 2560x1440", what);
        t.p[0].w = 2560; t.p[0].h = 1440;
        CHECK(Set(&t) == 0 && Ad->Hdmi.Wire.HDisplay == 2560, "%s: the wire has %u", what, Ad->Hdmi.Wire.HDisplay);
        t.p[0].w = t.p[0].h = 0;
        plug(NULL);
        Pump(20);
        CHECK(Told[0] == 0, "%s: the unplug is not told", what);
        plug(e1080);
        Pump(20);
        CHECK(Told[0] == 1 && !Offered(&t, 0, 2560, 1440, 0), "%s: another monitor", what);
        AdapterStop(1);
    }
}

/* An HDMI boot with nothing on HDMI. Screen: the firmware's picture is on the
 * USB-C monitor (DP0 from VP0). */
static void usbcBegin(ULONG setting, int sinkThere, int screen)
{
    ForgetKept();
    if (Ad) memset(Ad, 0, sizeof(*Ad)), free(Ad), Ad = NULL;
    memset(&Bd, 0, sizeof(Bd));
    ClearSettings();
    SetSetting("UsbcDp", setting);
    Bd.dp = sinkThere; Bd.dpEdid = e1440;
    HwReset(BOOT_R76_HDMI);
    plug(NULL);
    if (screen) HwPut(VOP(MW_VOP_DP0_IF_CTRL), 0x80000033u);
    /* With the picture on USB-C rkusbcpd has not looked at the port yet. */
    Bd.usbcpd = setting == 2;
    UsbC(sinkThere);
    if (screen) UsbcUndecided();
    if (!sinkThere) { HwPut(0x2B018288u, 0xC0); HwPut(0x26036000u, 0); }
}

/* The only screen is on USB-C: Windows gets that one, and HDMI as unplugged,
 * until a monitor comes there. Without the firmware's picture on DP HDMI
 * counts as connected, as it always did. */
static void usbcScreen(void)
{
    TOPO dp = T(1, 0, 1, 0, 0), swap = T(2, 0, 1, 1, 0);

    for (ULONG setting = 1; setting <= 2; setting++)
        for (int screen = 0; screen < 2; screen++) {
            what = screen ? "the picture was on USB-C" : "USB-C next to an empty HDMI";
            usbcBegin(setting, 1, screen);
            CHECK(AdapterStart() == 1, "%s: start", what);
            Pump(10);
            CHECK(Ad->Hdmi.Dp.On && Ad->Hdmi.Dp.Connected, "%s: DP %d", what, Ad->Hdmi.Dp.On);
            CHECK(Ad->Hdmi.Connected == !screen, "%s: HDMI connected %d", what, Ad->Hdmi.Connected);
            CHECK(Set(&dp) == 0, "%s", what);
            whole(1, 1, 2560, 1440);
            CHECK(((HwRd(VOP(MW_VOP_DP0_IF_CTRL)) >> 2) & 3) == 1, "%s: DP0 is not on VP1", what);
            plug(e1080);
            Pump(20);
            CHECK(Told[0] == 1 && Ad->Hdmi.EdidSize == 256, "%s: HDMI later, told %d", what, Told[0]);
            CHECK(Set(&swap) == 0 && Ad->Hdmi.Wire.HDisplay == 1920 && !Ad->Hdmi.Wire.Fw, "%s: HDMI's mode is not set", what);
            whole(0, 0, 1920, 1080); whole(1, 1, 2560, 1440);
            AdapterStop(1);
        }
}

/* UsbcDp 2 with nothing on USB-C: a DP child without a monitor, but only if
 * the firmware powered the controller; HDMI is what it is without it. */
static void usbcEmpty(void)
{
    TOPO hdmi = T(1, 0, 0, 0, 0);

    for (int powered = 0; powered < 2; powered++) {
        what = powered ? "nothing on USB-C" : "PD_VO1 off";
        usbcBegin(2, 0, 0);
        if (!powered) HwPut(0x27380570u, HwRd(0x27380570u) & ~(1u << 14));
        plug(e1440);
        CHECK(AdapterStart() == 1, "%s: start", what);
        Pump(10);
        CHECK(Ad->Hdmi.Dp.On == powered && !Ad->Hdmi.Dp.Connected && Ad->Hdmi.Children == 1u + (ULONG)powered,
              "%s: DP %d, %u children", what, Ad->Hdmi.Dp.On, Ad->Hdmi.Children);
        CHECK(Ad->Hdmi.Connected && Set(&hdmi) == 0, "%s: HDMI", what);
        whole(0, 0, 2560, 1440);
        CHECK(!shown(1).on, "%s: VP1 is on", what);
        AdapterStop(1);
    }
}

/* A monitor plugged in and pulled out under Windows, by rkusbcpd's word. */
static void usbcHotplug(void)
{
    TOPO hdmi = T(1, 0, 0, 0, 0), both = T(2, 0, 0, 1, 1);

    what = "USB-C hot-plug";
    usbcBegin(2, 0, 0);
    plug(e1080);
    CHECK(AdapterStart() == 1, "%s: start", what);
    Pump(10);
    CHECK(Set(&hdmi) == 0, "%s", what);
    for (int n = 0; n < 4; n++) {
        ULONG flip = n & 1;

        HwPut(0x2B018288u, flip ? 0x33 : 0xCC);
        HwPut(0x26036000u, flip ? 0xF04 : 0xC40);
        Bd.dp = 1;
        UsbC(1);
        Pump(20);
        CHECK(Told[1] == 1 && Ad->Hdmi.Dp.Connected, "%s %d: told %d", what, n, Told[1]);
        CHECK(Ad->Hdmi.Dp.Pad[0] == (flip ? 0 : 2), "%s %d: lane 0 on pad %u", what, n, Ad->Hdmi.Dp.Pad[0]);
        CHECK(Set(&both) == 0, "%s %d", what, n);
        whole(0, 0, 1920, 1080); whole(1, 1, 2560, 1440);
        if (n == 3) {
            /* Turned round while Windows keeps the path: the lanes are on the
             * other pads, and so must the drive levels be. */
            for (int p = 0; p < 4; p++) HwPut(0x2B018810u + 0x800 * p, 0xEE);
            unsigned v0;
            Bd.dp = 0;
            CHECK(!UsbcPrepare(), "%s: the PHY given away under a running stream", what);
            UsbC(0);
            Pump(3);
            CHECK(!Ad->Hdmi.Dp.Live && !(HwRd(0x27E40300u) >> 5 & 1), "%s: the stream runs on after the unplug", what);
            CHECK(Set(&both) == 0, "%s: Windows commits the path it keeps", what);
            v0 = VsyncBy[1];
            Unprimary(draw(1, 2560, 1440, 3));
            CHECK(VsyncBy[1] > v0, "%s: no vsync for the path while unplugged", what);
            CHECK(UsbcPrepare() && !DpDirty, "%s: the PHY is not given", what);
            HwPut(0x2B018288u, 0xCC);
            HwPut(0x26036000u, 0xC40);
            Bd.dp = 1;
            UsbC(1);
            Pump(40);
            CHECK(Ad->Hdmi.Dp.Live && Ad->Hdmi.Dp.Pad[0] == 2 && Ad->Hdmi.Dp.Pad[1] == 3, "%s: turned with the path kept: pads %u, %u",
                  what, Ad->Hdmi.Dp.Pad[0], Ad->Hdmi.Dp.Pad[1]);
            for (int p = 0; p < 4; p++)
                CHECK((HwRd(0x2B018810u + 0x800 * p) == 0xEE) == (p < 2), "%s: pad %d's drive %x", what, p, HwRd(0x2B018810u + 0x800 * p));
            whole(1, 1, 2560, 1440);
            /* However it came about, a mode set leaves nothing of the old stream. */
            DpDirty = 1;
            both.p[1].w = 1920; both.p[1].h = 1080;
            CHECK(Set(&both) == 0 && !DpDirty, "%s: the controller was not reset", what);
            both.p[1].w = both.p[1].h = 0;
        }
        Bd.dp = 0;
        UsbC(0);
        Pump(20);
        CHECK(Told[1] == 0 && Told[0] != 0, "%s %d: unplug told %d", what, n, Told[1]);
        CHECK(Set(&hdmi) == 0 && !shown(1).on, "%s %d: VP1 is still on", what, n);
        whole(0, 0, 1920, 1080);
    }
    AdapterStop(1);
}

/* The default of a monitor on HDMI, booted from it and next to the panel. */
static void nativeSize(void)
{
    static UCHAR e[4][256];
    static const struct { const MW_TIMING *t; int four; UINT w, h; } k[4] = {
        { &T1440, 1, 2560, 1440 }, { &T1080, 1, 1920, 1080 }, { &T1366, 0, 1366, 768 }, { &T1080P, 1, 1080, 1920 } };

    what = "native size";
    for (int i = 0; i < 4; i++) mon(e[i], k[i].t, 30 + i, k[i].four);
    for (int boot = 0; boot < 2; boot++)
        for (int i = 0; i < 4; i++) {
            MW_TIMING m[MW_HDMI_MODES];
            TOPO t = T(1, 0, 1, 0, 0);
            ULONG n, tgt = 1;
            MW_ALLOCATION *a;
            MW_SRC2 *x;
            if (boot) {
                ForgetKept();
                if (Ad) free(Ad), Ad = NULL;
                memset(&Bd, 0, sizeof(Bd));
                ClearSettings();
                HwReset(BOOT_R76_HDMI);
                plug(e[i]);
                CHECK(AdapterStart() == 1, "start");
                Pump(8);
                tgt = 0;
            } else {
                begin(e[i], 0);
            }
            n = MwHpdTargetModes(Ad, tgt, m);
            CHECK(n > 0 && m[0].HDisplay == k[i].w && m[0].VDisplay == k[i].h && MwTimingFrom60(&m[0]) < 600,
                  "boot %d monitor %d: %ux%u at %u mHz", boot, i, m[0].HDisplay, m[0].VDisplay, MwTimingMilliHz(&m[0]));
            t.p[0].tgt = tgt;
            CHECK(Set(&t) == 0, "boot %d monitor %d: set", boot, i);
            a = Primary(0, k[i].w, k[i].h);
            Flip(0, a);
            x = &Ad->Hdmi.X[0];
            CHECK(a->ScanIova != 0 && (Ad->ScanShowing || (Ad->Hdmi.Sources > 1 && x->Showing)), "boot %d monitor %d: copied, not scanned out", boot, i);
            CHECK((HwRd(VOP(0xC4C)) & 0xFFFF) - (HwRd(VOP(0xC4C)) >> 16) == k[i].w, "boot %d monitor %d: VP0 line", boot, i);
            Unprimary(a);
            AdapterStop(1);
        }
    what = "";
}

int main(void)
{
    TOPO dup = T(2, 0, 0, 0, 1), rot = T(2, 0, 0, 1, 1);

    mon(e1080, &T1080, 1, 0);
    mon(e1440, &T1440, 2, 0);
    printf("== without HdmiDuplicate\n");
    begin(e1080, 0);
    what = "Extend";
    extended(1920, 1080);
    CHECK(!Supported(&dup), "Duplicate is refused");
    rot.p[0].rot = 90;
    CHECK(Set(&rot) == 0, "the panel turns in Extend");
    rot.p[0].rot = 0;
    CHECK(Set(&rot) == 0, "and back");
    AdapterStop(1);
    onlys(e1080, 1920, 1080);
    ways(e1080, 1920, 1080);
    ways(e1440, 2560, 1440);
    three();
    hdmiAndDp();
    printf("== a start after an older driver's stop\n");
    afterOld(0, 1); afterOld(33, 1); afterOld(0, 0); afterOld(17, 0);
    printf("== the RK3588\n");
    rk3588(BOOT_HDMI0);
    rk3588(BOOT_DSI_VP2);
    printf("== many starts without new memory\n");
    restarts(BOOT_DSI_VP2, "RK3588 panel", 0, 0);
    restarts(BOOT_DSI_VP3, "RK3588 panel, Displays4", 0, 1);
    restarts(BOOT_HDMI0, "RK3588 HDMI", 1, 0);
    restarts(BOOT_R76_DSI, "RK3576 panel", 0, 0);
    restarts(BOOT_R76_HDMI, "RK3576 HDMI", 1, 0);
    identity();
    printf("== RK3576, HDMI plugged in after the start\n");
    late();
    printf("== RK3576, USB-C without HDMI, and an empty USB-C port\n");
    usbcScreen();
    usbcEmpty();
    usbcHotplug();
    nativeSize();
    CHECK(DpLines == 0, "%d DP streams started in the wrong phase to VP1", DpLines);
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
