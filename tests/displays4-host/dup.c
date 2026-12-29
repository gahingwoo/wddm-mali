// SPDX-License-Identifier: GPL-2.0
/*
 * Displays4 with Duplicate (HdmiDuplicate 1): every way to put the outputs
 * on sources, alone and together, and the ways from one to another (a
 * quarter of them; all with FULL=1, a minute); what each window reads and
 * where on its screen; flips, the turned panel's copy pixel by pixel,
 * vsyncs, a mode set that fails, limits, restarts.
 */
#include "board.h"

static UINT Sw(int s) { return s ? Ad->Hdmi.X[s - 1].Width : Ad->SrcWidth; }
static UINT Sh(int s) { return s ? Ad->Hdmi.X[s - 1].Height : Ad->SrcHeight; }
static ULONG fbOf(int s) { return s ? Ad->Hdmi.X[s - 1].FbPa.LowPart : Ad->Fb.PhysicAddress.LowPart; }
static ULONG winOf(int out) { VM_PICTURE p; return portOf(out, &p) >= 0 ? p.Addr : 0; }
static UINT degOf(int s) { return s ? Ad->Hdmi.X[s - 1].RotDeg : Ad->RotDeg; }

/* Everything shown is right: each output of t its source's picture, whole,
 * its shape kept, in the middle; one buffer for all of a source, or the
 * upright copy next to the turned panel. */
static void look(const TOPO *t)
{
    for (int o = 0; o < 4; o++) {
        VM_PICTURE p;
        const PATH *q = NULL;
        unsigned outs = 0;
        int v = portOf(o, &p), s;
        UINT w, h, act;
        for (int i = 0; i < t->n; i++) if (t->p[i].tgt == (ULONG)o) q = &t->p[i];
        if (o == 0 && vmOut(0) < 0) continue;
        if (!q) { CHECK(v < 0 || (o == 0 && p.Win < 0), "%s: output %d is still on", what, o); continue; }
        CHECK(v >= 0 && p.Win >= 0, "%s: output %d shows nothing", what, o);
        if (v < 0 || p.Win < 0) continue;
        s = (int)q->src;
        for (int i = 0; i < t->n; i++) if (t->p[i].src == q->src) outs |= 1u << t->p[i].tgt;
        w = Sw(s); h = Sh(s);
        if ((outs & 1) && outs != 1) CHECK(w == 800 && h == 1280, "%s: source %d is %ux%u with the panel", what, s, w, h);
        if (o && (outs & 1) && degOf(s) % 180) { UINT x = w; w = h; h = x; }
        act = HwRd(0xFDD90020u + 0x1800 + 0x200 * (p.Win - 4));
        CHECK((act & 0xFFFF) + 1 == w && (act >> 16) + 1 == h, "%s: output %d reads %ux%u of %ux%u", what, o, (act & 0xFFFF) + 1, (act >> 16) + 1, w, h);
        CHECK(p.W == p.HDisplay || p.H == p.VDisplay, "%s: output %d %ux%u in %ux%u", what, o, p.W, p.H, p.HDisplay, p.VDisplay);
        CHECK(abs((int)(p.W * h) - (int)(p.H * w)) <= (int)(2 * (w > h ? w : h)), "%s: output %d %ux%u of %ux%u: stretched", what, o, p.W, p.H, w, h);
        CHECK(abs((int)(p.HDisplay - p.W) - 2 * (int)p.X) <= 1 && abs((int)(p.VDisplay - p.H) - 2 * (int)p.Y) <= 1, "%s: output %d not in the middle", what, o);
        if (o && (outs & 1) && degOf(s)) {
            MW_DUP *d = &Ad->Hdmi.Dup[s];
            CHECK(d->Upright && p.Addr == d->UpAt && Owned(p.Addr, (ULONG64)w * 4 * h), "%s: output %d reads %x, the copy is %x", what, o, p.Addr, d->UpAt);
        } else {
            ULONG iova = s ? Ad->Hdmi.X[s - 1].WinIova : Ad->ScanWinIova;
            BOOLEAN sh = s ? Ad->Hdmi.X[s - 1].Showing : Ad->ScanShowing;
            CHECK(p.Addr == (sh ? iova : fbOf(s)), "%s: output %d reads %x, source %d %x", what, o, p.Addr, s, sh ? iova : fbOf(s));
            if (!sh) CHECK(Owned(p.Addr, (ULONG64)w * 4 * h), "%s: output %d reads past its buffer", what, o);
        }
        CHECK(p.Pitch == w * 4, "%s: output %d pitch %u", what, o, p.Pitch);
    }
    judge("commit");
}
static int go(TOPO t)
{
    TOPO u = t;
    int st;
    for (int i = 0; i < t.n; i++) u.p[i].tgt = child(t.p[i].tgt);
    st = Set(&u);
    for (int v = 0; v < 4; v++) VmFrame(&vm, v);
    if (st == 0 && t.n) look(&t);
    else judge("refused");
    return st;
}
static int sup(TOPO t) { for (int i = 0; i < t.n; i++) t.p[i].tgt = child(t.p[i].tgt); return Supported(&t); }

/* The outputs in on, all on source 0. */
static TOPO one(unsigned on) { TOPO t = set(on, 0); for (int i = 0; i < t.n; i++) t.p[i].src = 0; return t; }
static int begin(int boot, const char *n)
{
    what = n;
    SetSetting("HdmiDuplicate", 1);
    return start(boot, 1, 1, 1);
}

/* Every partition of every set of outputs: src[o], 0xF off. */
static TOPO all[64];
static int nall;
static void partitions(unsigned have, unsigned most)
{
    nall = 0;
    for (unsigned c = 0; c < 625; c++) {
        TOPO t = { 0 };
        unsigned d = c, top = 0, ok = 1, ext = 0;
        for (int o = 0; o < 4; o++, d /= 5) {
            unsigned s = d % 5;
            if (s == 0) continue;
            s--;
            if (s > top || !(have & (1u << o))) ok = 0;
            if (s == top) top++;
            ext += o != 0;
            t.p[t.n].src = s; t.p[t.n++].tgt = o;
        }
        if (ok && t.n && ext <= most) all[nall++] = t;
    }
}
static void arrangements(int boot, const char *n, unsigned have, unsigned most)
{
    if (!begin(boot, n)) return;
    CHECK(Ad->Hdmi.DupSetting, "%s: Duplicate is off", n);
    partitions(have, most);
    printf("  %s: %d arrangements, %s ways between them\n", n, nall, getenv("FULL") ? "all" : "a quarter of the");
    for (int a = 0; a < nall; a++)
        for (int b = 0; b < nall; b++) {
            char w[120];
            int k = 0;
            if ((a + b) % 4 && !getenv("FULL")) continue;
            what = w;
            k += snprintf(w, sizeof(w), "%s: ", n);
            for (int i = 0; i < all[a].n; i++) k += snprintf(w + k, sizeof(w) - k, "%u:%u ", all[a].p[i].src, all[a].p[i].tgt);
            k += snprintf(w + k, sizeof(w) - k, "to ");
            CHECK(go(all[a]) == 0, "%s refused", what);
            for (int i = 0; i < all[b].n; i++) k += snprintf(w + k, sizeof(w) - k, "%u:%u ", all[b].p[i].src, all[b].p[i].tgt);
            CHECK(go(all[b]) == 0, "%s refused", what);
        }
    what = n;
    if (most == 2) CHECK(!sup(one(14)) && !sup(one(15)), "%s: three on two ports", n);
    AdapterStop(0);
}

static MW_ALLOCATION *pr[4][3];
static void draw(int s) { for (int i = 0; i < 3; i++) { pr[s][i] = Primary(s, Sw(s), Sh(s)); CHECK(pr[s][i]->ScanIova, "%s: no slot", what); } }
static void undraw(int s) { for (int i = 0; i < 3; i++) if (pr[s][i]) { Unprimary(pr[s][i]); pr[s][i] = NULL; } }
static ULONG *px(MW_ALLOCATION *a) { return (ULONG *)MwAllocKva(a, a->Mdl); }
static void paint(MW_ALLOCATION *a, ULONG seed) { ULONG *p = px(a); for (UINT i = 0; i < a->Width * a->Height; i++) p[i] = i * 2654435761u ^ seed; }

static void setdeg(ULONG src, int out, int deg)
{
    DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH u = { 0 };
    u.VidPnPresentPathInfo.VidPnSourceId = src;
    u.VidPnPresentPathInfo.VidPnTargetId = child(out);
    u.VidPnPresentPathInfo.ContentTransformation.Rotation = 1 + deg / 90;
    CHECK(MwUpdateActiveVidPnPresentPath(Ad, &u) == 0, "%s: rotation %d", what, deg);
    for (int v = 0; v < 4; v++) VmFrame(&vm, v);
}
static void see(int s, BOOLEAN on) { DXGKARG_SETVIDPNSOURCEVISIBILITY v = { s, on }; MwSetVidPnSourceVisibility(Ad, &v); }

/* One buffer for all: no copy at all, on every output at once. */
static void direct(int src)
{
    TOPO t = one(15);
    what = src ? "one buffer, source 1" : "one buffer";
    if (!begin(BOOT_DSI_VP3, what)) return;
    for (int i = 0; i < 4; i++) t.p[i].src = src;
    CHECK(go(t) == 0, "all four");
    draw(src);
    for (int i = 0; i < 9; i++) {
        Flip(src, pr[src][i % 3]);
        for (int o = 0; o < 4; o++) CHECK(winOf(o) == pr[src][i % 3]->ScanIova, "output %d, flip %d: %x", o, i, winOf(o));
        RunVsync(17);
    }
    memset(VsyncBy, 0, sizeof(VsyncBy));
    RunVsync(1000);
    for (int o = 0; o < 4; o++) {
        CHECK(VsyncBy[child(o)] >= 58 && VsyncBy[child(o)] <= 61, "output %d: %u vsyncs", o, VsyncBy[child(o)]);
        CHECK(VsyncAddr[child(o)] == VsyncAddr[child(0)], "output %d: another flip's address", o);
    }
    if (Wddm24) CHECK(FlipsPending(src) == 0, "%u flips open", FlipsPending(src));
    CHECK(Ad->Hdmi.DupCopies == 0 && Ad->FlipCopies == 0 && Ad->Hdmi.X[0].Copies == 0, "copies were made");
    /* the description of its primaries: dxgkrnl's own rate, not the panel's */
    CHECK(Ad->Hdmi.Dup[src].N == 3, "%d others", Ad->Hdmi.Dup[src].N);
    see(src, FALSE);
    for (int o = 0; o < 4; o++) CHECK(winOf(o) == fbOf(src), "output %d invisible", o);
    see(src, TRUE);
    for (int o = 0; o < 4; o++) CHECK(winOf(o) == pr[src][2]->ScanIova, "output %d visible again", o);
    PlaneOffFlip(src);
    for (int o = 0; o < 4; o++) CHECK(winOf(o) == fbOf(src), "output %d, plane off", o);
    Flip(src, pr[src][1]);
    Unprimary(pr[src][1]); pr[src][1] = NULL;
    for (int o = 0; o < 4; o++) CHECK(winOf(o) == fbOf(src), "output %d after its primary went", o);
    Flip(src, pr[src][0]);
    MwScanPower(Ad, FALSE);
    for (int o = 0; o < 4; o++) CHECK(winOf(o) == fbOf(src), "output %d in D3", o);
    MwScanPower(Ad, TRUE);
    Flip(src, pr[src][0]);
    for (int o = 0; o < 4; o++) CHECK(winOf(o) == pr[src][0]->ScanIova, "output %d after D0", o);
    /* the IOMMU off: one copy for all */
    {
        MW_ESCAPE_SCANOUT_DATA d = { 0 };
        d.Mode = 0; MwScanSet(Ad, &d);
        Flip(src, pr[src][2]); RunVsync(40);
        for (int o = 0; o < 4; o++) CHECK(winOf(o) == fbOf(src), "output %d copied", o);
        CHECK(Ad->Hdmi.DupCopies == 0, "a second copy");
        d.Mode = 1; MwScanSet(Ad, &d);
    }
    judge("one buffer");
    undraw(src);
    AdapterStop(1);
    what = "";
}

/* The turned panel: it reads the primary, the others the copy, which is the
 * desktop the right way up, pixel by pixel. */
static void check_upright(int s, MW_ALLOCATION *a, UINT deg)
{
    MW_DUP *d = &Ad->Hdmi.Dup[s];
    ULONG *up = (ULONG *)(d->UpAt == d->UpPa[0] ? d->UpVa[0] : d->UpVa[1]), *p = px(a);
    unsigned bad = 0;
    for (UINT y = 0; y < d->UpH; y++) for (UINT x = 0; x < d->UpW; x++) {
        long c, r;
        MwRotPoint(deg, 800, 1280, x, y, &c, &r);
        bad += up[y * d->UpW + x] != p[r * 800 + c];
    }
    CHECK(!bad, "%s: %u pixels of the copy are wrong at %u degrees", what, bad, deg);
}
static void upright(int src)
{
    TOPO t = one(15);
    static const int deg[] = { 90, 270, 180, 90 };
    what = src ? "the panel turned, source 1" : "the panel turned";
    if (!begin(BOOT_DSI_VP3, what)) return;
    for (int i = 0; i < 4; i++) { t.p[i].src = src; t.p[i].rot = 90; }
    CHECK(go(t) == 0, "turned by a commit");
    draw(src);
    for (int k = 0; k < 4; k++) {
        ULONG n = Ad->Hdmi.DupCopies, f = src ? Ad->Hdmi.X[src - 1].Copies : Ad->FlipCopies, last = 0;
        if (k) { setdeg(src, k & 1 ? 1 : 0, deg[k]); look(&t); }
        for (int i = 0; i < 6; i++) {
            MW_ALLOCATION *a = pr[src][i % 3];
            paint(a, i + 7 * k);
            Flip(src, a);
            CHECK(winOf(0) == a->ScanIova, "the panel, flip %d", i);
            RunVsync(40);
            CHECK(winOf(1) == Ad->Hdmi.Dup[src].UpAt && winOf(2) == winOf(1) && winOf(3) == winOf(1), "the copy, flip %d", i);
            CHECK(winOf(1) != last, "flip %d is copied into the buffer on the screen", i);
            last = winOf(1);
            check_upright(src, a, deg[k]);
        }
        CHECK(Ad->Hdmi.DupCopies - n == 6, "%u copies for 6 flips at %d", Ad->Hdmi.DupCopies - n, deg[k]);
        CHECK((src ? Ad->Hdmi.X[src - 1].Copies : Ad->FlipCopies) == f, "the panel is copied too");
        RunVsync(500);
        CHECK(Ad->Hdmi.DupCopies - n == 6, "copies with nothing drawn");
    }
    /* a gamma ramp, or the other path's update: nothing is written */
    HwLogReset();
    for (int o = 0; o < 4; o++) setdeg(src, o, 90);
    CHECK(HwLogN == 0, "%u registers written for the same rotation", HwLogN);
    check_upright(src, pr[src][2], 90);
    /* a desktop DWM did not turn */
    {
        MW_ALLOCATION *a = Primary(src, 1280, 800);
        paint(a, 99);
        Flip(src, a); RunVsync(40);
        CHECK(winOf(1) == Ad->Hdmi.Dup[src].UpAt && winOf(0) == fbOf(src), "an upright primary");
        CHECK(!memcmp(Ad->Hdmi.Dup[src].UpAt == Ad->Hdmi.Dup[src].UpPa[0] ? Ad->Hdmi.Dup[src].UpVa[0] : Ad->Hdmi.Dup[src].UpVa[1], px(a), 1280 * 800 * 4), "its copy");
        Flip(src, pr[src][0]); RunVsync(40);
        Unprimary(a);
    }
    /* invisible is black on all, visible the last desktop, with no flip */
    see(src, FALSE);
    { ULONG *u = (ULONG *)Ad->Hdmi.Dup[src].UpVa[0], x = 0; for (int i = 0; i < 1280 * 800; i++) x |= u[i]; CHECK(!x, "the copy is not black"); }
    see(src, TRUE);
    check_upright(src, pr[src][0], 90);
    /* a flip whose copy is still to come when its primary goes */
    paint(pr[src][1], 1234);
    Flip(src, pr[src][1]);
    { MW_ALLOCATION k = *pr[src][1]; MwScanLeave(Ad, pr[src][1]); check_upright(src, &k, 90); }
    Unprimary(pr[src][1]); pr[src][1] = NULL;
    /* back, and Extend after it */
    setdeg(src, 2, 0);
    look(&t);
    Flip(src, pr[src][2]);
    for (int o = 0; o < 4; o++) CHECK(winOf(o) == pr[src][2]->ScanIova, "output %d upright again", o);
    CHECK(go(set(15, 0)) == 0, "to Extend");
    undraw(src);
    AdapterStop(1);
    what = "";
}

/* Without the panel: the sizes, what the smaller monitor does, rotation. */
static void external(void)
{
    TOPO t = one(6);
    what = "HDMI on HDMI";
    if (!begin(BOOT_HDMI0, what)) return;
    Bd.edid[0] = e1440; Bd.edid[1] = e1080;
    t.p[0].sw = 2560; t.p[0].sh = 1440;
    CHECK(go(t) == 0 && Ad->SrcWidth == 2560, "2560x1440 on both");
    draw(0);
    Flip(0, pr[0][0]);
    CHECK(winOf(1) == pr[0][0]->ScanIova && winOf(2) == winOf(1), "one buffer");
    undraw(0);
    t.p[0].sw = 1920; t.p[0].sh = 1080;
    CHECK(go(t) == 0 && Ad->SrcWidth == 1920, "1920x1080 on both");
    t.p[0].sw = 0; t.p[0].w = 1920; t.p[0].h = 1080;
    CHECK(go(t) == 0, "both at 1920x1080");
    t.p[0].rot = t.p[1].rot = 90;
    CHECK(go(t) == 0 && Ad->RotDeg == 90 && !Ad->Hdmi.Dup[0].Upright, "both turned: one buffer");
    draw(0);
    Flip(0, pr[0][1]);
    CHECK(winOf(1) == pr[0][1]->ScanIova && winOf(2) == winOf(1) && Ad->Hdmi.DupCopies == 0, "both turned, a flip");
    undraw(0);
    /* the slower one has the rate */
    t = one(6); t.p[0].w = 1920; t.p[0].h = 1080; t.p[0].hz = 60; t.p[1].w = 1920; t.p[1].h = 1080; t.p[1].hz = 30;
    CHECK(go(t) == 0, "60 and 30 Hz");
    memset(VsyncBy, 0, sizeof(VsyncBy));
    RunVsync(2000);
    CHECK(VsyncBy[child(1)] == VsyncBy[child(2)] && VsyncBy[child(1)] >= 58 && VsyncBy[child(1)] <= 61, "%u and %u vsyncs in 2 s", VsyncBy[child(1)], VsyncBy[child(2)]);
    AdapterStop(1);
    /* a 4K monitor and a 1080p one: no 4K desktop on the small one */
    if (!begin(BOOT_HDMI0, what)) return;
    AdapterStop(0);
    Bd.edid[0] = e2160;
    CHECK(AdapterStart(), "4K");
    t = one(6);
    t.p[0].sw = 3840; t.p[0].sh = 2160;
    CHECK(go(t) == 1, "a 4K desktop on 1920x1080");
    t.p[0].sw = 1920; t.p[0].sh = 1080;
    CHECK(go(t) == 0, "1920x1080 on the 4K monitor");
    t = one(14);
    CHECK(go(t) == 0, "all three");
    AdapterStop(0);
    what = "";
}

/* Another output is set, or fails, while a duplicated source flips. */
static void busy(void)
{
    TOPO t = one(7), u, x;
    what = "a mode set next to Duplicate";
    if (!begin(BOOT_DSI_VP3, what)) return;
    CHECK(go(t) == 0, "the panel and both HDMI");
    draw(0);
    Flip(0, pr[0][0]);
    u = t; u.p[u.n].src = 1; u.p[u.n++].tgt = 3;
    racer[0] = pr[0][1]; raced = 0;
    CHECK(go(u) == 0, "DP next to it");
    memset(racer, 0, sizeof(racer));
    CHECK(raced > 2 && winOf(0) == pr[0][1]->ScanIova && winOf(1) == winOf(0) && winOf(2) == winOf(0), "it stood still");
    /* DP joins, and fails */
    CHECK(go(t) == 0, "DP off");
    x = one(15);
    Bd.dpTrainFail = 1;
    for (int i = 0; i < x.n; i++) x.p[i].tgt = child(i);
    CHECK(Set(&x) < 0, "DP fails");
    Bd.dpTrainFail = 0;
    for (int v = 0; v < 4; v++) VmFrame(&vm, v);
    look(&t);
    for (int o = 0; o < 3; o++) CHECK(winOf(o) == pr[0][1]->ScanIova, "output %d after it: %x", o, winOf(o));
    /* a window held by its port's retraining follows at the next vsync */
    CHECK(go(one(15)) == 0, "all four");
    InterlockedOr(&Ad->Hdmi.Busy, 2);
    Flip(0, pr[0][2]);
    CHECK(winOf(1) == pr[0][2]->ScanIova && winOf(3) != winOf(1), "DP is held");
    InterlockedAnd(&Ad->Hdmi.Busy, ~2);
    RunVsync(40);
    CHECK(winOf(3) == pr[0][2]->ScanIova, "DP after it");
    undraw(0);
    /* one pulled: the others go on without it */
    Bd.hpd[0] = 0; hpdPins(); Pump(14);
    CHECK(Told[child(1)] == 0 && go(one(13)) == 0, "HDMI0 pulled");
    AdapterStop(1);
    what = "";
}

static void restarts(void)
{
    static const int boots[] = { BOOT_DSI_VP3, BOOT_DSI_VP2, BOOT_HDMI0, BOOT_F_HDMI1 };
    for (int b = 0; b < 4; b++) {
        what = "restart";
        if (!begin(boots[b], what)) return;
        partitions(b < 2 ? 15 : 14, b == 1 ? 2 : 3);
        for (int k = 0; k < nall; k++) {
            TOPO t = all[k];
            if (b < 2 && (k & 1)) for (int i = 0; i < t.n; i++) t.p[i].rot = 90;
            CHECK(go(t) == 0, "boot %d, arrangement %d", b, k);
            AdapterStop(k & 2);
            judge("stopped");
            CHECK(AdapterStart() && Ad->Hdmi.Four, "boot %d: start after arrangement %d (D4_Off %u)", b, k, Trace("D4_Off"));
            judge("started again");
        }
        CHECK(go(all[nall - 1]) == 0, "after the last one");
        AdapterStop(1);
    }
    what = "";
}

/* The bugcheck screen on one that has no source of its own; HdmiDuplicate 0. */
static void rest(void)
{
    UINT w, h; D3DDDIFORMAT f; DXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS fl;
    TOPO t = { 3, { { 0, 0 }, { 1, 1 }, { 1, 3 } } };
    what = "the rest";
    if (!begin(BOOT_DSI_VP3, what)) return;
    CHECK(go(t) == 0, "HDMI0 and DP on one source");
    draw(1);
    Flip(1, pr[1][0]);
    CHECK(MwSystemDisplayEnable(Ad, child(3), &fl, &w, &h, &f) == 0 && w == 2560 && h == 1440, "the bugcheck screen %ux%u", w, h);
    CHECK(winOf(1) == Ad->Fb.PhysicAddress.LowPart && winOf(3) == winOf(1), "on both");
    undraw(1);
    AdapterStop(0);
    CHECK(start(BOOT_DSI_VP3, 1, 1, 1), "start");
    AdapterStop(0);
    SetSetting("HdmiDuplicate", 0);
    CHECK(AdapterStart() && !Ad->Hdmi.DupSetting && !sup(one(3)) && !sup(one(6)) && sup(set(15, 0)), "HdmiDuplicate 0");
    AdapterStop(0);
    what = "";
}

int main(void)
{
    SteadyClock = 1;
    mon(e1080, &T1080, 1, 0); mon(e1440, &T1440, 2, 0); mon(e2160, &T2160, 3, 1); mon(eOther, &T1080, 9, 0);
    arrangements(BOOT_DSI_VP3, "panel on VP3", 15, 3);
    arrangements(BOOT_DSI_VP2, "panel on VP2", 15, 2);
    arrangements(BOOT_HDMI0, "no panel", 14, 3);
    direct(0); direct(1); upright(0); upright(1); external(); busy(); restarts(); rest();
    printf("dup: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
