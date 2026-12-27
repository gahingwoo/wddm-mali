// SPDX-License-Identifier: GPL-2.0
/*
 * What is on the screen when dwm.exe lets go of primaries: the driver's own
 * MwScanMap, MwScanFlip, MwScanXFlip, MwScanLeave and MwScanUnmap
 * (scanout.c), one to three sources, and a model of the display, which
 * takes a window's address at the frame start and reads through the
 * driver's own page tables.
 *
 * The bug this is for (TaishanPi 4M, 2026-12-23): some ten seconds after
 * the last change on the desktop dwm.exe releases its spare primaries, and
 * every window went to its framebuffer, which holds no picture: black until
 * the next flip.
 */
#include <stdio.h>
#include <stdlib.h>
#include "../../drivers/maliwddm/maliwddm.h"

#ifndef D3DDDIFMT_A2B10G10R10
#define D3DDDIFMT_A2B10G10R10 31
#endif

#define NEED(c) do { if (!(c)) { fprintf(stderr, "scan: %s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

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

/* ---- the world ---- */

#define SIDE        64u                 /* pixels: four pages a primary */
#define PAGES       (SIDE * SIDE * 4 / PAGE_SIZE)
#define TABLES      24u
#define TABLES_PA   0x01000000u
#define FB_PA(s)    (0x02000000u + (s) * 0x00100000u)
#define MST(s)      (0x1814u + (s) * 0x200u)
#define NPRIM       40

static MW_ADAPTER A;
static ULONG vop[0x8000 / 4], tables[TABLES * PAGE_SIZE / 4];
static ULONG64 now;
static MDL mdl;
static MW_ALLOCATION prim[NPRIM];
static int content[NPRIM];              /* the picture in its pages; 0 black */
static int resident[NPRIM];
static int fb[3];                       /* the picture in each framebuffer */
static ULONG hw[3];                     /* what the display reads, this frame */
static unsigned waits;

static ULONG win(int s) { return vop[MST(s) / 4]; }

static void frame(void)
{
    for (int s = 0; s < 3; s++)
        hw[s] = win(s);
    now += 166667;
}

/* The picture the display reads at Iova through the driver's tables; -1 for
 * a fault. */
static int picture(int src, ULONG iova)
{
    ULONG dte, pte;
    int p;

    if (iova == FB_PA(src))
        return fb[src];
    dte = tables[iova >> 22];
    if (!(dte & 1))
        return -1;
    pte = tables[((dte & 0xFFFFF000u) - TABLES_PA) / 4 + ((iova >> 12) & 0x3FF)];
    if (!(pte & 1))
        return -1;
    p = (int)((pte >> 12) - 0x40000u) / (int)PAGES;     /* Pfn() below */
    return p >= 0 && p < NPRIM ? content[p] : -1;
}

static int primary(int src, ULONG iova) { return iova == FB_PA(src) ? -1 : picture(src, iova); }

/* ---- the WDK and the rest of the driver ---- */

void MkLock(int *Held) { NEED(!*Held); *Held = 1; }
void MkUnlock(int *Held) { NEED(*Held); *Held = 0; }
ULONG64 KeQueryInterruptTime(void) { return ++now; }

NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alertable, PLARGE_INTEGER t)
{
    ULONG64 end = now + (ULONG64)-t->QuadPart;

    waits++;
    while (now < end)
        frame();
    return STATUS_SUCCESS;
}

void MwAfbcOff(MW_ADAPTER *a) { }
BOOLEAN MwAfbcFlip(MW_ADAPTER *a, const MW_ALLOCATION *P) { return FALSE; }
BOOLEAN MwAfbcUsable(MW_ADAPTER *a, const MW_ALLOCATION *P) { return FALSE; }
void MwHpdBlackEvent(MW_ADAPTER *a, LONG Why) { }
void MwR68CfgDone(MW_ADAPTER *a, PUCHAR Va, ULONG Val) { }
UINT MwFlipDegrees(MW_ADAPTER *a, MW_ALLOCATION *P) { return 0; }
UINT MwFlipDegreesX(const MW_SRC2 *S, const MW_ALLOCATION *P) { return 0; }

static MW_ALLOCATION *in_save;          /* a flip to it comes in the middle of a copy */

static BOOLEAN showing(int src);

static void copied(int src, MW_ALLOCATION *P)
{
    NEED(A.CopyLock.Held && !A.MmuLock.Held);
    CHECK(resident[P - prim], "source %d: copied from pages that are gone", src);
    CHECK(!showing(src) || hw[src] != FB_PA(src), "source %d: copied into the framebuffer on the screen", src);
    fb[src] = content[P - prim];
}

static void flip(int src, MW_ALLOCATION *P);

void MwShowSave(MW_ADAPTER *a, MW_ALLOCATION *P)
{
    MW_ALLOCATION *q = in_save;

    copied(0, P);
    in_save = NULL;
    if (q)
        flip(0, q);
}

void MwFourDupOwed(MW_ADAPTER *a, ULONG s, MW_ALLOCATION *P) { }          /* four.c: Displays4 is off here */
void MwDualSave(MW_ADAPTER *a, MW_SRC2 *S, MW_ALLOCATION *P) { copied(S == &A.Hdmi.X[0] ? 1 : 2, P); }

MW_SRC2 *MwDualSrc(MW_ADAPTER *a, ULONG Src) { return Src == 2 ? &a->Hdmi.X[1] : &a->Hdmi.X[0]; }

#include "scan.inc"

/* The unmap until 2026-12-23. */
static void OldUnmap(MW_ALLOCATION *P)
{
    if (P->ScanIova == 0)
        return;
    P->ScanIova = 0;
    MwScanToFb(&A);
    MwScanXToFb(&A, &A.Hdmi.X[0]);
    MwScanXToFb(&A, &A.Hdmi.X[1]);
    for (int s = 0; s < (int)A.ScanSlotCount; s++)
        if (A.ScanSlot[s] == P)
            A.ScanSlot[s] = NULL;
}

/* ---- what dxgkrnl and dwm.exe do ---- */

static void start(int sources)
{
    memset(&A, 0, sizeof(A));
    memset(vop, 0, sizeof(vop));
    memset(tables, 0, sizeof(tables));
    memset(prim, 0, sizeof(prim));
    memset(content, 0, sizeof(content));
    memset(resident, 0, sizeof(resident));
    memset(fb, 0, sizeof(fb));
    now = 1000000000ull;
    waits = 0;
    in_save = NULL;
    A.VopVa = (PUCHAR)vop;
    A.VopMmu0 = 0x7E00;
    A.VopMmu1 = 0x7F00;
    A.ScanTables = tables;
    A.ScanTablesPa.QuadPart = TABLES_PA;
    A.ScanTablesUsed = 1;
    A.ScanTablesTotal = TABLES;
    A.ScanIovaBase = 0x10000000u;
    A.ScanSlotBytes = 0x00400000u;
    A.ScanSlotCount = sources > 1 ? MW_SCAN_SLOTS_MAX : MW_SCAN_SLOTS;
    A.ScanReady = A.ScanPaging = TRUE;
    A.ScanOn = 1;
    A.SourceVisible = TRUE;
    A.Win0Mst = MST(0);
    A.Win0Cfg = 0x00018001;
    A.Fb.Width = A.Fb.Height = SIDE;
    A.Fb.Pitch = SIDE * 4;
    A.Fb.PhysicAddress.QuadPart = FB_PA(0);
    A.FbVa = (PUCHAR)vop;               /* only looked at for NULL */
    A.Hdmi.Switch = TRUE;
    A.Hdmi.Sources = sources;
    for (int s = 1; s < sources; s++) {
        MW_SRC2 *x = s == 1 ? &A.Hdmi.X[0] : &A.Hdmi.X[1];
        x->Active = x->Visible = TRUE;
        x->FbW = x->FbH = SIDE;
        x->FbPitch = SIDE * 4;
        x->FbPa.QuadPart = FB_PA(s);
        x->WinMst = MST(s);
        x->WinCfg = 0x00028002;
    }
    for (int s = 0; s < 3; s++)
        vop[MST(s) / 4] = FB_PA(s);
    frame();
}

/* VidMm gives primary i its pages, with picture c in them. */
static void map(int i, int c)
{
    PFN_NUMBER pfn[PAGES];
    ULONG before[3];
    int seen[3];

    for (ULONG k = 0; k < PAGES; k++)
        pfn[k] = 0x40000u + (ULONG)i * PAGES + k;
    prim[i].Width = prim[i].Height = SIDE;
    prim[i].Pitch = SIDE * 4;
    prim[i].Pages = PAGES;
    prim[i].Flags = MW_ALLOC_PRIMARY;
    prim[i].Mdl = &mdl;
    prim[i].Mapped = TRUE;
    resident[i] = 1;
    content[i] = c;
    for (int s = 0; s < 3; s++) {
        before[s] = hw[s];
        seen[s] = primary(s, hw[s]);
    }
    ExAcquireFastMutex(&A.MmuLock);
    MwScanMap(&A, &prim[i], pfn, PAGES);
    ExReleaseFastMutex(&A.MmuLock);
    CHECK(prim[i].ScanIova != 0, "primary %d has a slot", i);
    /* What a window still reads has not turned into another primary. */
    for (int s = 0; s < 3; s++)
        if (hw[s] == before[s] && seen[s] >= 0)
            CHECK(primary(s, hw[s]) == seen[s], "source %d: the slot on the screen was given to primary %d", s, i);
}

/* VidMm takes them back (memory.c PagesGone). The pages are another's
 * from here on, but the display may read one frame more of them. */
static void gone(int i)
{
#ifdef OLD_UNMAP
    ExAcquireFastMutex(&A.MmuLock);
    OldUnmap(&prim[i]);
    ExReleaseFastMutex(&A.MmuLock);
#else
    MwScanLeave(&A, &prim[i]);
    ExAcquireFastMutex(&A.MmuLock);
    MwScanUnmap(&A, &prim[i]);
    ExReleaseFastMutex(&A.MmuLock);
#endif
    prim[i].Mapped = FALSE;
    prim[i].Mdl = NULL;
    resident[i] = 0;
}

/* SetVidPnSourceAddress (display.c, hpd.c). */
static void flip(int src, MW_ALLOCATION *P)
{
    MW_SRC2 *x = src == 1 ? &A.Hdmi.X[0] : &A.Hdmi.X[1];

    if (src == 0) {
        A.ScanAlloc = P;
        InterlockedIncrement(&A.FlipSeq);
        CHECK(MwScanFlip(&A, P), "a flip of source 0 is scanned out");
    } else {
        x->ScanAlloc = P;
        InterlockedIncrement(&x->FlipSeq);
        CHECK(MwScanXFlip(&A, x, P), "a flip of source %d is scanned out", src);
    }
}

static BOOLEAN showing(int src)
{
    return src == 0 ? A.ScanShowing : src == 1 ? A.Hdmi.X[0].Showing : A.Hdmi.X[1].Showing;
}

/* Every source shows the picture it should, and from pages it has. */
static void on_screen(int sources, const int *want, const char *when)
{
    for (int s = 0; s < sources; s++) {
        int p = primary(s, hw[s]), have = 0;

        CHECK(picture(s, hw[s]) == want[s], "%s, %d source(s): source %d shows %d, not %d", when, sources, s,
              picture(s, hw[s]), want[s]);
        for (int i = 0; i < NPRIM; i++)
            have |= resident[i] && content[i] == p;
        CHECK(hw[s] == FB_PA(s) || have, "%s, %d source(s): source %d reads pages that are gone", when, sources, s);
    }
}

/* ---- tests ---- */

/* Three primaries a source, in turn; then nothing changes any more, and
 * dwm.exe lets go of the ones not on the screen. */
static void idle(int sources)
{
    int want[3];

    start(sources);
    for (int s = 0; s < sources; s++)
        for (int k = 0; k < 3; k++)
            map(s * 3 + k, 10 * (s + 1) + k);
    for (int k = 0; k < 7; k++) {
        for (int s = 0; s < sources; s++) {
            flip(s, &prim[s * 3 + k % 3]);
            want[s] = 10 * (s + 1) + k % 3;
        }
        frame();
        on_screen(sources, want, "flipping");
    }
    /* On the screen: k 6, the first of each. */
    for (int s = 0; s < sources; s++)
        for (int k = 1; k < 3; k++) {
            gone(s * 3 + k);
            for (int f = 0; f < 3; f++) {
                frame();
                on_screen(sources, want, "a spare primary released");
            }
        }
    for (int s = 0; s < sources; s++)
        CHECK(showing(s), "%d source(s): source %d's window stayed on its primary", sources, s);
    /* The mouse moves: the spare ones come back. */
    for (int s = 0; s < sources; s++) {
        map(s * 3 + 1, 50 + s);
        flip(s, &prim[s * 3 + 1]);
        want[s] = 50 + s;
    }
    frame();
    on_screen(sources, want, "the next flip");
}

/* The one on the screen goes, of one source after the other. */
static void shown_one(int sources)
{
    int want[3];

    start(sources);
    for (int s = 0; s < sources; s++) {
        map(s, 10 + s);
        flip(s, &prim[s]);
        want[s] = 10 + s;
    }
    frame();
    for (int s = 0; s < sources; s++) {
        gone(s);
        CHECK(!showing(s), "%d source(s): source %d is on its framebuffer", sources, s);
        for (int o = s + 1; o < sources; o++)
            CHECK(showing(o), "%d source(s): source %d is not touched", sources, o);
        frame();
        on_screen(sources, want, "the shown primary released");
    }
}

/* A flip not latched yet, and the one before it released: its slot is
 * still read. */
static void pending(int sources)
{
    int want[3] = { 21, 0, 0 };

    start(1);
    for (int i = 0; i < 2; i++)
        map(i, 20 + i);
    flip(0, &prim[0]);
    frame();
    flip(0, &prim[1]);                  /* the display still reads 0 */
    gone(0);
    CHECK(A.ScanShowing, "the pending flip stays");
    map(2, 22);                         /* another slot is free */
    CHECK(waits == 0, "no wait while another slot is free");
    frame();
    on_screen(1, want, "a flip pending, the last one released");

    /* The same with every other slot taken. */
    start(1);
    for (int i = 0; i < (int)A.ScanSlotCount; i++)
        map(i, 20 + i);
    flip(0, &prim[0]);
    frame();
    flip(0, &prim[1]);
    gone(0);
    map(10, 30);
    CHECK(waits == 1, "the only free slot is waited for (%u)", waits);
    frame();
    on_screen(1, want, "every slot taken");
}

/* A flip to another primary comes while the shown one is saved: it wins. */
static void raced(void)
{
    int want[3] = { 21, 0, 0 };

    start(1);
    map(0, 20);
    map(1, 21);
    flip(0, &prim[0]);
    frame();
    in_save = &prim[1];
    gone(0);
    frame();
    on_screen(1, want, "a flip during the save");
    CHECK(A.ScanShowing, "and the window is on it");
}

/* A framebuffer cleared (a mode set, or the source invisible for a
 * moment), then an idle desktop: no flip and no vsync comes. Scanned out,
 * and with flips copied (ScanOut 0). */
static void cleared(int sources, int copy)
{
    int want[3];

    start(sources);
    for (int s = 0; s < sources; s++) {
        map(s, 10 + s);
        flip(s, &prim[s]);
        want[s] = 10 + s;
    }
    frame();
    if (copy) {
        A.ScanOn = 0;
        MwScanToFb(&A);
        MwScanXToFb(&A, &A.Hdmi.X[0]);
        MwScanXToFb(&A, &A.Hdmi.X[1]);
    } else {                            /* as the mode set leaves it */
        A.ScanShowing = A.Hdmi.X[0].Showing = FALSE;
        for (int s = 0; s < 3; s++)
            vop[MST(s) / 4] = FB_PA(s);
    }
    memset(fb, 0, sizeof(fb));
    frame();
    for (int s = 0; s < sources; s++)
        MwRepaint(&A, s);
    frame();
    on_screen(sources, want, copy ? "cleared, flips copied" : "cleared, scanned out");
}

/* Flips copied, the framebuffer cleared, its copy asked for at the next
 * vsync, and the primary goes first. */
static void owed(int sources)
{
    int want[3];

    start(sources);
    A.ScanOn = 0;
    for (int s = 0; s < sources; s++) {
        MW_SRC2 *x = s == 1 ? &A.Hdmi.X[0] : &A.Hdmi.X[1];

        map(s, 10 + s);
        want[s] = 10 + s;
        if (s == 0) {
            A.ScanAlloc = &prim[0];
            A.FlipSeq = 1;
        } else {
            x->ScanAlloc = &prim[s];
            x->FlipSeq = 1;
        }
    }
    for (int s = 0; s < sources; s++)
        gone(s);
    frame();
    on_screen(sources, want, "a copy still to come");
    /* Made already: a primary that goes changes nothing. */
    A.ShownSeq = A.FlipSeq;
    map(20, 99);
    A.ScanAlloc = &prim[20];
    gone(20);
    CHECK(fb[0] == want[0], "a copy that was made is not made again");
}

int main(void)
{
    for (int n = 1; n <= 3; n++) {
        idle(n);
        shown_one(n);
        cleared(n, 0);
        cleared(n, 1);
        owed(n);
    }
    pending(1);
    raced();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
