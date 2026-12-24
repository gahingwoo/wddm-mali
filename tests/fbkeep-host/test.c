// SPDX-License-Identifier: GPL-2.0
/*
 * Restarts of the adapter with the driver's own framebuffers on the screen:
 * drivers/maliwddm/fbkeep.c, and MwHpdReserve and MwHpdDisplayStop cut out of
 * hpd.c, on pretend physical memory, VOP2 windows and a registry.
 *
 * What the world checks at every step, on its own and not through the
 * driver's decisions:
 *   - no memory is freed that an enabled window reads, or read until the
 *     frame that is being shown ends;
 *   - none that dxgkrnl was last given as the framebuffer (Basic Display
 *     draws in it), nor any freed twice;
 *   - a new framebuffer is none of those either: the mode set clears it.
 * And after a scenario: what is still allocated has not grown.
 */
#include <stdio.h>
#include <stdlib.h>
#include "../../drivers/maliwddm/maliwddm.h"
#undef MmAllocateContiguousMemorySpecifyCache
#undef MmFreeContiguousMemorySpecifyCache
#undef MmAllocatePagesForMdlEx
#undef MmFreePagesFromMdl
#undef MmMapIoSpaceEx
#undef MmUnmapIoSpace

static const char *where = "";
static int round_no;
#define NEED(c, ...) do { checks++; if (!(c)) { printf("FAIL %s, round %d, line %d: %s: ", where, round_no, __LINE__, #c); \
    printf(__VA_ARGS__); printf("\n"); abort(); } } while (0)
static unsigned long checks;

/* ---- physical memory ---- */

typedef struct { uint8_t *va; ULONG64 pa; SIZE_T n; } BLOCK;
static BLOCK mem[64];
static int nmem;
static ULONG64 mem_limit = 0x60000000ull;
volatile LONG64 MkPagesLive;
volatile LONG MkMapsLive;

static ULONG vop[0x8000 / 4];
static int chip;
static ULONG64 inflight[4];             /* what windows read until the frame ends */
static int ninflight;
static DXGK_DISPLAY_INFORMATION post;   /* what dxgkrnl has as the framebuffer */
static MW_ADAPTER A;
static DEVICE_OBJECT pdo;

static const ULONG win_en[3][8] = {
    { 0x1000, 0x1200, 0x1810, 0x1A10, 0x1C10, 0x1E10 },
    { 0x1000, 0x1200, 0x1810, 0x1A10, 0x1C10, 0x1E10 },
    { 0x1000, 0x1200, 0x1400, 0x1600, 0x1810, 0x1A10, 0x1C10, 0x1E10 },
};
static const ULONG win_mst[3][8] = {
    { 0x1010, 0x1210, 0x1814, 0x1A14, 0x1C14, 0x1E14 },
    { 0x1010, 0x1210, 0x1814, 0x1A14, 0x1C14, 0x1E14 },
    { 0x1010, 0x1210, 0x1410, 0x1610, 0x1814, 0x1A14, 0x1C14, 0x1E14 },
};
static const int win_n[3] = { 6, 6, 8 };

static BOOLEAN Holds(const BLOCK *b, ULONG64 pa) { return pa >= b->pa && pa < b->pa + b->n; }

static BOOLEAN InUse(const BLOCK *b)
{
    for (int i = 0; i < win_n[chip]; i++)
        if ((vop[win_en[chip][i] / 4] & 1) && Holds(b, vop[win_mst[chip][i] / 4]))
            return TRUE;
    for (int i = 0; i < ninflight; i++)
        if (Holds(b, inflight[i]))
            return TRUE;
    return Holds(b, (ULONG64)post.PhysicAddress.QuadPart);
}

static BLOCK *Find(PVOID va)
{
    for (int i = 0; i < nmem; i++)
        if ((uint8_t *)va >= mem[i].va && (uint8_t *)va < mem[i].va + mem[i].n)
            return &mem[i];
    return NULL;
}

PVOID MmAllocateContiguousMemorySpecifyCache(SIZE_T n, PHYSICAL_ADDRESS lo, PHYSICAL_ADDRESS hi, PHYSICAL_ADDRESS boundary,
                                             MEMORY_CACHING_TYPE cache)
{
    ULONG64 pa = 0x48000000ull;
    int again = 1;

    n = ROUND_TO_PAGES(n);
    while (again) {
        again = 0;
        for (int i = 0; i < nmem; i++)
            if (pa < mem[i].pa + mem[i].n && mem[i].pa < pa + n) {
                pa = mem[i].pa + mem[i].n;
                again = 1;
            }
    }
    if (pa + n > mem_limit)
        return NULL;
    NEED(nmem < 64, "memory is a list of 64");
    mem[nmem].va = aligned_alloc(PAGE_SIZE, n);
    mem[nmem].pa = pa;
    mem[nmem].n = n;
    return mem[nmem++].va;
}

void MmFreeContiguousMemorySpecifyCache(PVOID p, SIZE_T n, MEMORY_CACHING_TYPE cache)
{
    BLOCK *b = Find(p);

    NEED(b && b->va == p, "%p is not allocated", p);
    NEED(b->n == ROUND_TO_PAGES(n), "0x%zx bytes, freed as 0x%zx", b->n, n);
    NEED(cache == MmWriteCombined, "the cache type");
    NEED(!InUse(b), "0x%llx is on a screen or Windows'", (unsigned long long)b->pa);
    free(b->va);
    *b = mem[--nmem];
}

PMDL MmAllocatePagesForMdlEx(PHYSICAL_ADDRESS lo, PHYSICAL_ADDRESS hi, PHYSICAL_ADDRESS skip, SIZE_T n,
                             MEMORY_CACHING_TYPE cache, ULONG flags) { return NULL; }
void MmFreePagesFromMdl(PMDL m) { }
PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS pa, SIZE_T n, ULONG prot) { return NULL; }
void MmUnmapIoSpace(PVOID va, SIZE_T n) { }
BOOLEAN MmIsAddressValid(PVOID va) { return Find(va) != NULL; }
PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID va)
{
    BLOCK *b = Find(va);
    PHYSICAL_ADDRESS pa;

    pa.QuadPart = b ? (LONGLONG)(b->pa + ((uint8_t *)va - b->va)) : 0;
    return pa;
}

/* ---- the registry: two values in a volatile key ---- */

static struct { WCHAR name[24]; ULONG type, n; UCHAR data[1024]; } reg[2];
static int nreg, reg_fails, keys_open, dev_key, sub_key;
NTSTATUS IoOpenDeviceRegistryKey(PDEVICE_OBJECT dev, ULONG type, ULONG access, HANDLE *h)
{ NEED(dev == &pdo, "the device"); keys_open++; *h = &dev_key; return 0; }
NTSTATUS ZwCreateKey(HANDLE *h, ULONG access, OBJECT_ATTRIBUTES *oa, ULONG title, PVOID cls, ULONG options, PULONG disp)
{ NEED(options == REG_OPTION_VOLATILE, "it must not outlive a reboot"); keys_open++; *h = &sub_key; return 0; }
NTSTATUS ZwClose(HANDLE h) { keys_open--; return 0; }
static int RegFind(PUNICODE_STRING name)
{
    for (int i = 0; i < nreg; i++)
        if (!wcscmp(reg[i].name, name->Buffer))
            return i;
    return -1;
}
NTSTATUS ZwQueryValueKey(HANDLE h, PUNICODE_STRING name, int cls, PVOID v, ULONG n, PULONG len)
{
    KEY_VALUE_PARTIAL_INFORMATION *k = v;
    int i = RegFind(name);

    NEED(h == &sub_key, "the key");
    if (i < 0)
        return STATUS_NOT_FOUND;
    if (n < offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + reg[i].n)
        return STATUS_BUFFER_TOO_SMALL;
    k->Type = reg[i].type;
    k->DataLength = reg[i].n;
    memcpy(k->Data, reg[i].data, reg[i].n);
    return 0;
}
NTSTATUS ZwSetValueKey(HANDLE h, PUNICODE_STRING name, ULONG title, ULONG type, PVOID v, ULONG n)
{
    int i = RegFind(name);

    NEED(h == &sub_key && n <= sizeof(reg[0].data), "the key");
    if (reg_fails)
        return STATUS_ACCESS_DENIED;
    if (i < 0) {
        NEED(nreg < 2, "a third value");
        i = nreg++;
        wcscpy(reg[i].name, name->Buffer);
    }
    reg[i].type = type;
    reg[i].n = n;
    memcpy(reg[i].data, v, n);
    return 0;
}

/* ---- the rest of the driver ---- */

static int readable, looks;
static ULONG lost, taken, reused, held;
void MwLog(MW_ADAPTER *a, PCWSTR n, ULONG v)
{
    if (!wcscmp(n, L"Fb_Lost")) lost = v;
    if (!wcscmp(n, L"Fb_Taken")) taken = v;
    if (!wcscmp(n, L"Fb_Reused")) reused = v;
    if (!wcscmp(n, L"Fb_Held")) held = v;
}
NTSTATUS MwHdmiMap(MW_ADAPTER *a) { a->Hdmi.Mapped = 1; a->Hdmi.Vop = (PUCHAR)vop; return 0; }
void MwHdmiUnmap(MW_ADAPTER *a) { a->Hdmi.Mapped = 0; a->Hdmi.Vop = NULL; if (!a->Hdmi.R68) a->Hdmi.Ctl = NULL; }
BOOLEAN MwHdmiVopReadable(MW_ADAPTER *a) { looks++; return readable && (a->Hdmi.R68 ? a->Hdmi.R68Vop : a->Hdmi.Vop) != NULL; }
void MwUsbcPortClose(MW_ADAPTER *a) { }
void MwDpUnmap(MW_ADAPTER *a) { }
NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alertable, PLARGE_INTEGER t)
{ NEED(t->QuadPart <= -420000, "shorter than a frame at 24 Hz"); ninflight = 0; return 0; }
LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER hz) { static LONGLONG t = 1000; LARGE_INTEGER v; v.QuadPart = t += 7; return v; }

/* Counted again, as in the driver (memcount.h). */
#define MmAllocateContiguousMemorySpecifyCache  MkContigAlloc
#define MmFreeContiguousMemorySpecifyCache      MkContigFree
#define KEEP_KERNEL(Va) ((Va) >= 0x10000)
/* The RK3576's VOP2 is never read (scanout.c). */
static ULONG VopRead(volatile ULONG *p) { NEED(chip != MW_KEEP_RK3576, "a VOP2 register read on the RK3576"); return *p; }
#define READ_REGISTER_ULONG VopRead
#include "../../drivers/maliwddm/fbkeep.c"
/* Displays4 has its own (tests/displays4-host). */
NTSTATUS MwFourReserve(MW_ADAPTER *A) { return STATUS_SUCCESS; }
void MwFourStop(MW_ADAPTER *A) { }
BOOLEAN MwFourFbUsed(MW_ADAPTER *A, ULONG Out) { return FALSE; }
#include "hpd.inc"

/* ---- a restart ---- */

#define FW_PA 0xEE000000ull     /* the firmware's framebuffer: reserved memory, nobody's to free */
static int unload;              /* Windows unloads the image between two starts */
static ULONG pixels = 1280 * 720;
static int with_dp;
static int tight;               /* no memory for a new buffer */

static void Window(int w, int on, ULONG64 pa)
{
    if ((vop[win_en[chip][w] / 4] & 1) && ninflight < 4)
        inflight[ninflight++] = vop[win_mst[chip][w] / 4];
    vop[win_en[chip][w] / 4] = on;
    vop[win_mst[chip][w] / 4] = (ULONG)pa;
    /* as the driver's own writes do */
    MwWinNote(&A.Hdmi, win_en[chip][w], on);
    MwWinNote(&A.Hdmi, win_mst[chip][w], (ULONG)pa);
}
#define PANEL (win_n[chip] - 4)         /* Esmart0 */
#define HDMI  (win_n[chip] - 3)
#define DP    (win_n[chip] - 2)

static void Boot(int c, const char *name)
{
    where = name;
    chip = c;
    round_no = 0;
    while (nmem)
        free(mem[--nmem].va);
    nreg = reg_fails = ninflight = 0;
    readable = 1;
    with_dp = 0;
    pixels = 1280 * 720;
    mem_limit = 0x60000000ull;
    memset(vop, 0, sizeof(vop));
    memset(&A, 0, sizeof(A));
    LeftLoaded = FALSE;
    MkPagesLive = MkMapsLive = 0;
    memset(&post, 0, sizeof(post));
    post.Width = 1920;
    post.Height = 1080;
    post.Pitch = 1920 * 4;
    post.PhysicAddress.QuadPart = FW_PA;
    vop[win_en[c][PANEL] / 4] = 1;
    vop[win_mst[c][PANEL] / 4] = (ULONG)FW_PA;
}

static void Alive(void)
{
    ULONG64 pages = 0;

    for (int i = 0; i < win_n[chip]; i++) {
        ULONG64 pa = vop[win_mst[chip][i] / 4];
        int ok = !(vop[win_en[chip][i] / 4] & 1) || pa == FW_PA;
        for (int k = 0; k < nmem; k++)
            ok |= Holds(&mem[k], pa);
        NEED(ok, "window %d reads 0x%llx, nobody's memory", i, (unsigned long long)pa);
    }
    for (int k = 0; k < nmem; k++)
        pages += mem[k].n / PAGE_SIZE;
    NEED((ULONG64)MkPagesLive == pages, "the driver counts %lld pages, there are %llu", (long long)MkPagesLive,
         (unsigned long long)pages);
    NEED(keys_open == 0, "%d keys open", keys_open);
}

static void Fresh(PUCHAR va, PHYSICAL_ADDRESS pa, SIZE_T n)
{
    BLOCK *b = Find(va);

    NEED(b && b->va == va && b->pa == (ULONG64)pa.QuadPart && b->n == n + PAGE_SIZE, "the buffer it returned");
    /* MwFbKeepScreen: the screen itself, with UsbcDp or with no other
     * memory. Its picture must still be there. */
    if (Holds(b, (ULONG64)A.Fb.PhysicAddress.QuadPart)) {
        NEED(with_dp || tight, "the screen's own buffer, and there was other memory");
        NEED(((UCHAR *)va)[0] == 0xC3 && ((UCHAR *)va)[n - PAGE_SIZE] == 0xC3, "the picture on the screen was cleared");
        memset(va, 0x5A, n);
        return;
    }
    NEED(!InUse(b), "a mode set would clear what a screen shows");
    memset(va, 0x5A, n);                    /* the picture, all of it */
}

static void Start(void)
{
    round_no++;
    if (unload) {
        LeftLoaded = FALSE;
        MkPagesLive = MkMapsLive = 0;
    }
    memset(&A, 0, sizeof(A));
    A.Pdo = &pdo;
    MwLeftLoad(&A);
    Alive();
    A.Fb = post;
    A.FbSize = (SIZE_T)post.Pitch * post.Height;
    A.Hdmi.Level = 3;
    A.Hdmi.R68 = chip == MW_KEEP_RK3566;
    A.Hdmi.R88 = chip == MW_KEEP_RK3588;
    if (A.Hdmi.R68)
        A.Hdmi.R68Vop = (PUCHAR)vop;
    A.Hdmi.ResMaxPixels = pixels;
    A.Hdmi.Dp.Setting = with_dp;
    MwHpdReserve(&A);
    if (A.Hdmi.ResVa)
        Fresh(A.Hdmi.ResVa, A.Hdmi.ResPa, A.Hdmi.ResBytes);
    if (A.Hdmi.Dp.ResVa)
        Fresh(A.Hdmi.Dp.ResVa, A.Hdmi.Dp.ResPa, A.Hdmi.Dp.ResBytes);
    if (!A.Hdmi.R68)
        MwHdmiMap(&A);
    Alive();
}

/* What a mode set leaves behind (hpd.c UseFb, BindX). */
static void Screen(ULONG64 pa, int res, int dp)
{
    A.Fb.PhysicAddress.QuadPart = (LONGLONG)pa;
    A.Hdmi.OnRes = res;
    A.Hdmi.Dp.OnRes0 = dp;
}

/* Back: dxgkrnl is told what the screen shows (hand back), and Basic Display
 * draws there; or not (a plain StopDevice). */
static int parks;               /* hpd.c HandBackHdmi (tests/displays4-host): DP off, HDMI on the screen */
static void Stop(int back)
{
    if (back && parks && with_dp && A.Hdmi.Dp.ModeSets != 0) {
        Window(DP, 0, 0);
        Window(PANEL, 1, (ULONG64)A.Hdmi.ResPa.QuadPart);
        A.Hdmi.X[0].OnDpRes = FALSE;
        Screen((ULONG64)A.Hdmi.ResPa.QuadPart, 1, 0);
    }
    if (back)
        post = A.Fb;
    MwHpdDisplayStop(&A);
    reg_fails = 0;
    MwLeftSave(&A);
    for (int k = 0; k < nmem; k++)
        if (Holds(&mem[k], (ULONG64)post.PhysicAddress.QuadPart))
            memset(mem[k].va, 0xC3, mem[k].n - PAGE_SIZE);
    Alive();
}

static ULONG64 Left(void)
{
    ULONG64 n = 0;

    for (int k = 0; k < nmem; k++)
        n += mem[k].n;
    return n;
}

/* ---- the scenarios ---- */

enum { NOTHING, HDMI_ALONE, HDMI_ONCE, BACK_TO_PANEL, EXTEND, DUPLICATE, DP_TOO, DP_ALONE, SCENARIOS };
static const char *const names[SCENARIOS] = { "no mode set", "HDMI alone", "HDMI, one mode set in the first start",
    "HDMI and back to the panel", "Extend", "Duplicate", "HDMI and DP", "DP alone" };

static void Use(int what)
{
    MW_HDMI *H = &A.Hdmi;
    ULONG64 res = (ULONG64)H->ResPa.QuadPart, dp = (ULONG64)H->Dp.ResPa.QuadPart;

    NEED(H->ResVa && (!with_dp || H->Dp.ResVa), "no framebuffer to use");
    if (what == NOTHING || (what == HDMI_ONCE && round_no > 1))
        return;
    H->ModeSets++;
    switch (what) {
    case HDMI_ALONE: case HDMI_ONCE:
        Window(PANEL, 1, res);
        Screen(res, 1, 0);
        break;
    case BACK_TO_PANEL:                 /* right before the stop */
        Window(PANEL, 1, res);
        ninflight = 0;
        Window(PANEL, 1, (ULONG64)H->FwFb.PhysicAddress.QuadPart);
        Screen((ULONG64)H->FwFb.PhysicAddress.QuadPart, 0, 0);
        break;
    case EXTEND:
        Window(HDMI, 1, res);
        H->X[0].OnRes = TRUE;
        break;
    case DUPLICATE:
        Window(HDMI, 1, res);
        H->Clone = TRUE;
        H->CloneTgt = MW_DUAL_HDMI;
        break;
    case DP_TOO:
        Window(PANEL, 1, res);
        Screen(res, 1, 0);
        Window(DP, 1, dp);
        H->X[0].OnDpRes = TRUE;
        H->Dp.ModeSets++;
        break;
    case DP_ALONE:
        Window(PANEL, 0, 0);
        Window(DP, 1, dp);
        Screen(dp, 0, 1);
        H->Dp.ModeSets++;
        break;
    }
    ninflight = what == BACK_TO_PANEL ? ninflight : 0;
}

static void Restarts(int c, int what, int forget)
{
    ULONG64 left[12], most = 0;

    Boot(c, names[what]);
    with_dp = what == DP_TOO || what == DP_ALONE;
    for (int i = 0; i < 12; i++) {
        Start();
        Use(what);
        Stop(1);
        NEED(lost == 0, "%u lost", lost);
        left[i] = Left();
        if (forget)
            nreg = 0;                   /* the driver before this: nothing remembered */
        else if (i > 2)
            NEED(left[i] == left[2], "%llu bytes after round 3, %llu now", (unsigned long long)left[2],
                 (unsigned long long)left[i]);
        most = left[i] > most ? left[i] : most;
    }
    if (forget) {
        NEED(left[11] - left[2] == 9 * (left[1] - left[0]) && left[1] > left[0], "without the list every round leaves one more");
        return;
    }
    if (what == NOTHING || what == BACK_TO_PANEL)
        NEED(nmem == 1, "%d buffers", nmem);        /* never shown, or no longer: HDMI's for the next start */
    if (with_dp && parks)               /* HDMI's and DP's, and no third */
        NEED(nmem == 2, "%d buffers", nmem);
    if (what == HDMI_ALONE)
        NEED(reused == 1, "the spare one is used again");
    printf("  %-38s %s%s  %6.1f MB stay\n", names[what], c == 0 ? "RK3566" : c == 1 ? "RK3576" : "RK3588",
           unload ? ", image unloaded" : "                ", left[11] / 1e6);
}

/* 4K, the size the board has: 8100 pages and the mark's. */
static void BoardSize(void)
{
    Boot(MW_KEEP_RK3588, "3840x2160");
    pixels = 3840 * 2160;
    mem_limit = 0x48000000ull + 3 * 8101ull * PAGE_SIZE;        /* room for three */
    for (int i = 0; i < 6; i++) {
        Start();
        Use(HDMI_ALONE);
        Stop(1);
        NEED(Left() == (i ? 2 : 1) * 8101ull * PAGE_SIZE, "%llu", (unsigned long long)Left());
    }
    /* Another size: the spare one is of no use and is freed. */
    pixels = 1920 * 1080;
    for (int i = 0; i < 4; i++) {
        Start();
        Use(HDMI_ALONE);
        Stop(1);
    }
    NEED(Left() == 2 * (1920 * 1080 * 4 + PAGE_SIZE), "%llu", (unsigned long long)Left());
    /* No room for the new size until the spare one is freed. */
    Boot(MW_KEEP_RK3588, "a spare one in the way");
    for (int i = 0; i < 3; i++) {
        Start();
        Use(HDMI_ALONE);
        Stop(1);
    }
    pixels = 1920 * 1080;
    mem_limit = 0x48000000ull + 2 * (1280 * 720 * 4 + PAGE_SIZE) + 1920 * 1080 * 4;
    Start();
    NEED(A.Hdmi.ResVa != NULL, "the spare one was not freed for it");
    Stop(1);
}

/* No memory in one piece after the first start (board, 2026-12-24): every
 * later one still has what it needs. */
static void Tight(int c, int what, int n)
{
    Boot(c, "no memory left");
    parks = 1;
    with_dp = what == DP_TOO || what == DP_ALONE;
    for (int i = 0; i < 12; i++) {
        Start();
        Use(what);
        Stop(1);
        mem_limit = 0;
        tight = 1;
        NEED(nmem == n, "%d buffers", nmem);
    }
    tight = parks = 0;
}

/* A list that is damaged, edited or old names nothing the driver touches. */
static void BadLists(void)
{
    MW_KEEP_REC *r = (MW_KEEP_REC *)reg[0].data, good;

    for (int k = 0; k < 14; k++) {
        ULONG n;
        Boot(k % 3, "a bad list");
        for (int i = 0; i < 2; i++) {
            Start();
            Use(HDMI_ALONE);
            Stop(1);
        }
        r = (MW_KEEP_REC *)(!wcscmp(reg[0].name, L"Framebuffers") ? reg[0].data : reg[1].data);
        NEED(r->Magic == MW_KEEP_MAGIC && r->Count == 2, "two are listed");
        good = *r;
        n = 1;
        switch (k) {
        case 0: r->B[0].Va += PAGE_SIZE; break;
        case 1: r->B[0].Va = 0x7fff00000000ull; break;
        case 2: r->B[0].Va = 0; break;
        case 3: r->B[0].Pa += PAGE_SIZE; break;
        case 4: r->B[0].Bytes -= PAGE_SIZE; break;
        case 5: r->B[0].Bytes = ~0xFFFull; break;
        case 6: r->B[0].Cookie ^= 1; break;
        case 7: r->B[0] = r->B[1]; break;           /* the same one twice */
        case 8: r->B[0].Pa |= 1ull << 40; break;
        case 9: r->Count = 1000; n = 0; break;
        case 10: r->Magic = 0; n = 0; break;
        case 11: r->Version++; n = 0; break;
        case 12: memset(r, 0xFF, sizeof(*r)); n = 0; break;
        case 13: r->B[0].Cookie ^= 1; n = 0; break; /* and the sum left as it was */
        }
        if (k < 9 || k == 11)
            r->Sum = MwKeepSum(r);
        Start();
        NEED(taken == n, "case %d: %u taken over, %u expected", k, taken, n);
        Use(HDMI_ALONE);
        Stop(1);
    }
    /* A list that outlived its memory. */
    Boot(1, "a list of memory that is gone");
    Start();
    Use(HDMI_ALONE);
    Stop(1);
    good = *(MW_KEEP_REC *)reg[0].data;
    {
        ULONG n = reg[0].n, type = reg[0].type;
        Boot(1, "a list of memory that is gone");
        nreg = 1;
        wcscpy(reg[0].name, L"Framebuffers");
        reg[0].n = n;
        reg[0].type = type;
        memcpy(reg[0].data, &good, sizeof(good));
    }
    Start();
    NEED(taken == 0, "%u taken over", taken);
    Stop(1);
    NEED(nmem == 1, "%d buffers, not only this start's own", nmem);
}

/* The RK3566's second window of a pair reads the first one's buffer. */
static void Mirror(void)
{
    MW_KEEP_SEEN s = { MW_KEEP_RK3566, 6 };
    MW_KEEP_BUF b = { 0x1000, 0x50000000, 0x100000, 1 };

    where = "the windows";
    {
        MW_HDMI h;

        memset(&h, 0, sizeof(h));
        for (ULONG off = 0; off < 0x4000; off += 4)
            MwWinNote(&h, off, off | 1);
        for (int i = 0; i < 4; i++)
            NEED(h.WinReg[i][0] == (win_en[1][2 + i] | 1) && h.WinReg[i][1] == (win_mst[1][2 + i] | 1), "Esmart%d is noted", i);
    }
    s.Mst[2] = 0x50000000;
    NEED(MwKeepScanned(&s, &b) == 0, "off");
    s.En[3] = 1;
    NEED(MwKeepScanned(&s, &b) == 1, "Esmart1 reads through Esmart0");
    s.Chip = MW_KEEP_RK3576;
    NEED(MwKeepScanned(&s, &b) == 0, "not elsewhere");
    s.En[2] = 1;
    NEED(MwKeepScanned(&s, &b) == 1, "on");
    s.Mst[2] = 0x500FFFFF;
    NEED(MwKeepScanned(&s, &b) == 1, "its last byte");
    s.Mst[2] = 0x50100000;
    NEED(MwKeepScanned(&s, &b) == 0, "the byte after it");
    s.N = -1;
    NEED(MwKeepScanned(&s, &b) == -1, "not known");
    for (int c = 0; c < 3; c++) {
        MW_KEEP_WIN w[MW_KEEP_WINS];
        NEED((int)MwKeepWins(c, w) == win_n[c], "how many");
        for (int i = 0; i < win_n[c]; i++)
            NEED(w[i].En == win_en[c][i] && w[i].Mst == win_mst[c][i], "window %d", i);
    }
}

/* Anything, in any order: mode sets, plain stops, registers that cannot be
 * read, an IOMMU that stays on, a registry that takes nothing, starts below
 * level 3. The world's checks hold throughout. Without the faults what is
 * left stays within five buffers (three outputs' worth and two spare). */
static void Anything(unsigned seed, int faults)
{
    int most = 0;

    srand(seed);
    Boot(rand() % 3, faults ? "anything, with faults" : "anything");
    pixels = 640 * 360;                 /* small and quick: MwHpdReserve takes what it is given */
    with_dp = 0;
    for (int i = 0; i < 40; i++) {
        unload = rand() & 1;
        if (rand() % 8 == 0)
            pixels = (rand() & 1) ? 640 * 360 : 640 * 480;
        readable = !faults || rand() % 4 != 0;
        reg_fails = 0;
        Start();
        for (int k = rand() % 3; k > 0; k--) {
            int what = rand() % DP_TOO;
            if (what == HDMI_ONCE || !A.Hdmi.ResVa)
                continue;
            Use(what);
            ninflight = rand() & 1 ? ninflight : 0;
        }
        /* A window that is off, or shows the panel again. */
        if (rand() % 4 == 0 && !A.Hdmi.X[0].OnRes && !A.Hdmi.Clone)
            Window(HDMI, 0, 0);
        readable = !faults || rand() % 4 != 0;
        if (faults) {
            A.ScanPaging = rand() % 6 == 0;
            reg_fails = rand() % 6 == 0;
        }
        Stop(rand() % 4 != 0);
        if (nmem > most)
            most = nmem;
        if (faults && nmem > 40)
            break;
    }
    if (!faults)
        NEED(most <= 5, "%d buffers", most);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    Mirror();
    for (unload = 0; unload < 2; unload++)
        for (int c = 0; c < 3; c++)
            for (int w = 0; w < SCENARIOS; w++)
                for (parks = 0; parks < (w < DP_TOO ? 1 : 2); parks++)
                    if (c != MW_KEEP_RK3566 || w < DP_TOO)  /* no DP there */
                        Restarts(c, w, 0);
    /* The test itself: without the list it sees the leak. */
    unload = 0;
    for (int c = 0; c < 3; c++)
        Restarts(c, HDMI_ALONE, 1);
    unload = 1;
    for (int c = 0; c < 3; c++) {
        Tight(c, NOTHING, 1);
        Tight(c, BACK_TO_PANEL, 1);
        if (c != MW_KEEP_RK3566) {
            Tight(c, HDMI_ALONE, 1);
            Tight(c, DP_TOO, 2);
        }
    }
    BoardSize();
    BadLists();
    for (unsigned s = 0; s < 200; s++)
        Anything(s, s & 1);
    printf("fbkeep-host: %lu checks passed\n", checks);
    return 0;
}
