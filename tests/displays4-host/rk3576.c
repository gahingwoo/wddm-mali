// SPDX-License-Identifier: GPL-2.0
/*
 * Two displays on the RK3576 (HdmiExtend): the driver's
 * display files whole on a pretend TaishanPi 3M, its panel on VP0 as the
 * firmware leaves it, HDMI plugged in. What each video port shows is read
 * from the registers and compared with what the arrangement asks for.
 */
#include "host.h"
#include "edid.h"

#define VOP(o) (0x27D00000u + (o))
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

static void begin(const UCHAR *e, int dup)
{
    ForgetKept();
    if (Ad) memset(Ad, 0, sizeof(*Ad)), free(Ad), Ad = NULL;
    memset(&Bd, 0, sizeof(Bd));
    ClearSettings();
    SetSetting("HdmiHpd", 3);
    SetSetting("HdmiExtend", 1);
    if (dup) SetSetting("HdmiDuplicate", 1);
    HwReset(BOOT_R76_DSI);
    plug(e);
    CHECK(AdapterStart() == 1, "start");
    Pump(8);
    CHECK(Ad->Hdmi.Children == 2 && Ad->Hdmi.Sources == 2 && !Ad->Hdmi.R88, "children %u, sources %u", Ad->Hdmi.Children,
          Ad->Hdmi.Sources);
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
/* A whole screen of w x h, one to one. */
static void whole(int vp, int esm, unsigned w, unsigned h)
{
    SHOWN s = shown(vp);
    CHECK(s.on && s.esm == esm && s.aw == w && s.ah == h && s.w == w && s.h == h && !s.x && !s.y && s.pitch == w * 4 &&
          (s.scl & 0x33) == 0, "%s: VP%d Esmart%d %ux%u at %u,%u %ux%u pitch %u scl %x", what, vp, s.esm, s.aw, s.ah, s.x, s.y,
          s.w, s.h, s.pitch, s.scl);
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

static void restarts(const UCHAR *e, unsigned W, unsigned H)
{
    TOPO panel = T(1, 0, 0, 0, 0), hdmi = T(1, 0, 1, 0, 0);

    begin(e, 0);
    /* The next driver, or the next start, finds the panel as the firmware
     * had it, and this one drives it. */
    for (int k = 0; k < 2; k++) {
        TOPO ext = T(2, 0, 0, 1, 1);
        const TOPO *from[2] = { &ext, &hdmi };
        static const char *const names[2] = { "a restart in Extend", "a restart on HDMI alone" };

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
        extended(W, H);
    }
    AdapterStop(1);
}

int main(void)
{
    TOPO dup = T(2, 0, 0, 0, 1), rot = T(2, 0, 0, 1, 1);

    mon(e1080, &T1080, 1, 0);
    mon(e1440, &T1440, 2, 0);
    printf("== Extend, and restarts\n");
    begin(e1080, 0);
    what = "Extend";
    extended(1920, 1080);
    CHECK(!Supported(&dup), "Duplicate is refused");
    rot.p[0].rot = 90;
    CHECK(Set(&rot) == 0, "the panel turns in Extend");
    rot.p[0].rot = 0;
    CHECK(Set(&rot) == 0, "and back");
    AdapterStop(1);
    restarts(e1080, 1920, 1080);
    restarts(e1440, 2560, 1440);
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
