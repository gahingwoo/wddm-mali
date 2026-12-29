// SPDX-License-Identifier: GPL-2.0
/*
 * The display half of maliwddm, its files whole, as a program: physical
 * memory and the RK3588's registers (what the driver waits for answers),
 * the kernel's threads one at a time, and dxgkrnl's VidPN objects.
 * Memory is one 4 GB window: address = base + physical address.
 */
#define _GNU_SOURCE
#include <sys/mman.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include "host.h"

BOARD Bd;
int fails, checks;
MW_ADAPTER *Ad;
ULONG64 Now = 10000000;
int HwBoot;
static unsigned char *base;
#define NEED(c) do { if (!(c)) { fprintf(stderr, "host: %s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

/* ---- registers ---- */

#define R76 (HwBoot >= BOOT_R76_DSI)
#define VOP(o) ((R76 ? 0x27D00000u : 0xFDD90000u) + (o))

HWW *HwLog;
unsigned HwLogN;
static unsigned logCap;
void (*HwOnWrite)(ULONG pa, ULONG v);
void HwLogReset(void) { HwLogN = 0; }

static ULONG *cell(ULONG pa) { return (ULONG *)(base + pa); }
ULONG HwRd(ULONG pa) { return *cell(pa); }
void HwPut(ULONG pa, ULONG v) { *cell(pa) = v; }
static ULONG paOf(volatile void *p)
{
    NEED((unsigned char *)p >= base && (unsigned char *)p < base + (1ull << 32));
    return (ULONG)((unsigned char *)p - base);
}

static int hiword(ULONG pa)
{
    ULONG b = pa & ~0xFFFu;
    if (pa < 0x30000000u)               /* the RK3576: its CRUs, GRFs and IOC */
        return (b >= 0x27200000u && b < 0x27230000u && (pa & 0xFFF) >= 0x300) || b == 0x2601A000u || b == 0x26032000u || b == 0x26036000u ||
               b == 0x2604A000u || pa == 0x2ADD0004u;
    return (pa >= 0xFD7C0000u && pa < 0xFD800000u && (pa & 0xFFFF) >= 0x280 && (pa & 0xFFFF) < 0xC00) ||
           b == 0xFD58C000u || b == 0xFD5A4000u || b == 0xFD5A6000u || b == 0xFD5A8000u || b == 0xFD5E0000u ||
           b == 0xFD5E4000u;
}

/* the HDMI controller's DDC master */
static struct { UCHAR ptr; } scdc[2];
static void ddc(int p, ULONG ctl)
{
    ULONG b = R76 ? 0x27DA0000u : p ? 0xFDEA0000u : 0xFDE80000u;
    ULONG slave = (ctl & 0xfe0) >> 5, reg = (ctl >> 12) & 0xFF, seg = (HwRd(b + 0xf8) & 0x7f80) >> 7, off;
    if (!Bd.hpd[p]) {
        HwPut(b + 0x3020, 4);
        return;
    }
    if (ctl & ((1u << 2) | (1u << 4))) {
        if (slave == 0x50) {
            off = ((ctl & (1u << 4)) ? seg * 256 : 0) + reg;
            HwPut(b + 0x10c, Bd.edid[p] && (int)off < Bd.edidBlocks[p] * 128 ? Bd.edid[p][off] : 0);
        } else {
            HwPut(b + 0x10c, reg == 0x21 ? 1 : 0);
        }
    }
    HwPut(b + 0x3020, 1);
}

/* DP0's AUX channel, and the sink behind it */
#define DP (R76 ? 0x27E40000u : 0xFDE50000u)
static UCHAR dpcd[0x3000], i2cPtr, i2cSeg;
static void aux(ULONG cmd)
{
    ULONG type = cmd >> 28, addr = (cmd >> 8) & 0xFFFFF, len = (cmd & (1u << 4)) ? 0 : (cmd & 0xF) + 1, i;
    UCHAR d[16];
    if (!Bd.dp) {
        HwPut(DP + 0xB04, 1u << 17);
        HwPut(DP + 0xD00, HwRd(DP + 0xD00) | 2);
        return;
    }
    for (i = 0; i < 16; i++)
        d[i] = (UCHAR)(HwRd(DP + 0xB08 + (i & ~3u)) >> (8 * (i & 3)));
    if (type == 9) {
        dpcd[0x202] = dpcd[0x203] = Bd.dpTrainFail ? 0 : 0x77;
        dpcd[0x204] = 1;
        for (i = 0; i < len; i++) d[i] = addr + i < sizeof(dpcd) ? dpcd[addr + i] : 0;
    } else if (type == 8) {
        for (i = 0; i < len; i++) if (addr + i < sizeof(dpcd)) dpcd[addr + i] = d[i];
    } else if (!(type & 1)) {
        if (addr == 0x30 && len) i2cSeg = d[0];
        if (addr == 0x50 && len) i2cPtr = d[0];
    } else {
        for (i = 0; i < len; i++) { unsigned o = i2cSeg * 256u + i2cPtr++; d[i] = Bd.dpEdid && o < 256 ? Bd.dpEdid[o] : 0; }
        if (len == 0) i2cSeg = 0;
    }
    if (type & 1)
        for (i = 0; i < 16; i += 4)
            HwPut(DP + 0xB08 + i, d[i] | d[i + 1] << 8 | d[i + 2] << 16 | (ULONG)d[i + 3] << 24);
    HwPut(DP + 0xB04, (len + 1) << 19);
    HwPut(DP + 0xD00, HwRd(DP + 0xD00) | 2);
}

ULONG (*HwOnRead)(ULONG pa, ULONG v);
ULONG READ_REGISTER_ULONG(volatile ULONG *p) { ULONG pa = paOf(p), v = HwRd(pa); return HwOnRead ? HwOnRead(pa, v) : v; }

int DpDrop, DpPhase, DpLines, DpDirty;
static int DpClocked(void)
{
    ULONG c = HwRd(VOP(0x18C));
    return (c & 1) && !(HwRd(VOP(0xC00) + ((c >> 2) & 3) * 0x100) >> 31);
}
void WRITE_REGISTER_ULONG(volatile ULONG *p, ULONG v)
{
    ULONG pa = paOf(p), old = HwRd(pa), n = v;
    if (HwLogN == logCap) {
        logCap = logCap ? logCap * 2 : 65536;
        HwLog = realloc(HwLog, logCap * sizeof(HWW));
    }
    HwLog[HwLogN].pa = pa;
    HwLog[HwLogN++].v = v;
    if (hiword(pa))
        n = (old & ~(v >> 16)) | (v & (v >> 16) & 0xFFFF);
    if ((pa & ~0xFFFFu) == VOP(0)) {
        ULONG o = pa & 0xFFFF;
        if (o >= 0xA0 && o < 0xE0 && (o & 0xF) == 4) {          /* VP_INT_CLR */
            HwPut(pa + 8, HwRd(pa + 8) & ~(v & 0xFFFF));
            if (!(HwRd(VOP(0xC00) + ((o - 0xA0) >> 4) * 0x100) >> 31))
                HwPut(pa + 8, HwRd(pa + 8) | 1);                 /* a running port starts frames */
        } else if (o >= 0xC00 && o < 0x1000 && (o & 0xFF) == 0) {
            if (v >> 31)
                HwPut(VOP(0xAC) + ((o - 0xC00) >> 8) * 0x10, HwRd(VOP(0xAC) + ((o - 0xC00) >> 8) * 0x10) | 0x40);
        } else if (o == 0x7E08 || o == 0x7F08) {
            ULONG s = HwRd(pa - 4);
            s = v == 0 ? s | 1 : v == 1 ? s & ~1u : v == 2 ? s | 4 : v == 3 ? s & ~4u : v == 5 ? s & ~2u : s;
            HwPut(pa - 4, s);
        }
    }
    if (pa == DP + 0xD00)
        n = old & ~v;
    /* The DP controller's reset: its video registers as at power-on, the
     * stream off, a plug event from the forced HPD, and what a PHY reset under a
     * running stream left (DpDirty) gone. */
    if (R76 && pa == DP + 0x204 && (old & 0x10) && !(v & 0x10)) {
        HwPut(DP + 0x300, 0); HwPut(DP + 0x310, 0x02800280); HwPut(DP + 0x314, 0x002D01E0);
        HwPut(DP + 0x320, 0x00030796); HwPut(DP + 0x324, 0x00230090);
        HwPut(DP + 0xD08, 0xE02);
        DpDirty = 0;
    }
    if (R76 && pa == DP + 0xD08)
        n = old & ~(v & 7);
    /* The RK3576's DP controller has no clock for its video registers unless
     * a port runs with DP0 on it: such a write is lost (TaishanPi 3M,
     * 2026-12-27). */
    if (R76 && pa >= DP + 0x300 && pa <= DP + 0x330 && (!DpClocked() || DpDrop > 0)) {
        DpDrop -= DpDrop > 0 && pa == DP + 0x310;
        n = old;
    }
    /* DP0's phase to its port: put on it, it may come up wrong (here always);
     * the reset of VP1's pixel clock domain with both running sets it right.
     * A stream started in the wrong one: DpLines. */
    if (R76 && pa == VOP(0x18C) && (v & 1) && !(old & 1))
        DpPhase = 1;
    if (R76 && pa == 0x27200AF8u && (old & 1) && !(n & 1) && DpClocked() && !(HwRd(DP + 0x300) >> 5 & 1))
        DpPhase = 0;
    if (R76 && pa == DP + 0x300 && (n >> 5 & 1) && !(old >> 5 & 1))
        DpLines += DpPhase;
    if (pa == 0xFDE80000u + 0x3028 || pa == 0xFDEA0000u + 0x3028 || pa == 0x27DA0000u + 0x3028)
        HwPut(pa - 8, HwRd(pa - 8) & ~v);
    HwPut(pa, n);
    if (pa == 0xFDE800F4u || pa == 0xFDEA00F4u || pa == 0x27DA00F4u)
        if (v & 0x1e)
            ddc(pa == 0xFDEA00F4u, v);
    if (pa == DP + 0xB00)
        aux(v);
    if (HwOnWrite)
        HwOnWrite(pa, v);
}
void KeStallExecutionProcessor(ULONG us) { Now += us * 10ull; }

#define FBPA 0xED000000u
static MW_DP_RBV unusedRbv;

/* The registers as the firmware leaves them. */
static void lit(int vp, int esm, UINT w, UINT h, UINT ht, UINT hs, UINT hst, UINT vt, UINT vs, UINT vst, ULONG fb)
{
    ULONG b = VOP(0xC00 + vp * 0x100), e = VOP(0x1800 + esm * 0x200);
    HwPut(b, vp == 3 ? 0 : 0xF);
    HwPut(b + 0x0C, 2);
    HwPut(b + 0x48, ht << 16 | hs);
    HwPut(b + 0x4C, hst << 16 | (hst + w));
    HwPut(b + 0x50, vt << 16 | vs);
    HwPut(b + 0x54, vst << 16 | (vst + h));
    HwPut(e + 0x10, 1);
    HwPut(e + 0x14, fb);
    HwPut(e + 0x1C, w);
    HwPut(e + 0x20, (h - 1) << 16 | (w - 1));
    HwPut(e + 0x24, (h - 1) << 16 | (w - 1));
}

DXGK_DISPLAY_INFORMATION post;

void HwReset(int boot)
{
    static const UCHAR caps[16] = { 0x12, 0x14, 0xC4, 0x81, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    if (base == NULL)
        base = mmap(NULL, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    else
        NEED(madvise(base, 1ull << 32, MADV_DONTNEED) == 0);
    NEED(base != MAP_FAILED);
    HwBoot = boot;
    memset(dpcd, 0, sizeof(dpcd));
    memcpy(dpcd, caps, 16);
    dpcd[0x200] = 1;
    if (boot >= BOOT_R76_DSI) {
        /* The TaishanPi 3M with its panel on VP0, Esmart0 (DUAL-DISPLAY.md). */
        HwPut(0x27380570u, 1u << 11 | 1u << 14 | 1u << 15);     /* PD_VOP, PD_VO1, PD_VO0 */
        HwPut(0x27200178u, 1u << 15);                   /* VPLL locks */
        /* USB-C, the alt mode entered: lanes on pads 2 and 3, HPD high */
        HwPut(0x2B018288u, 0xCC); HwPut(0x2B01838Cu, 0x8); HwPut(0x2B018354u, 3); HwPut(0x26036000u, 0xC40);
        /* DP0's video registers as reset leaves them: 640x480 */
        HwPut(0x27E40300u, 0); HwPut(0x27E40310u, 0x02800280); HwPut(0x27E40314u, 0x002D01E0);
        HwPut(0x27E40320u, 0x00030796); HwPut(0x27E40324u, 0x00230090);
        HwPut(0x26032080u, 0xF);                        /* the HDPTX PHY locks and gets ready */
        HwPut(0x2ADD0000u, 4u << 24); HwPut(0x2ADD0004u, 0x3); HwPut(0x2ADD0010u, 1000); HwPut(0x2ADD0014u, 800);
        memset(&post, 0, sizeof(post));
        post.PhysicAddress.QuadPart = FBPA;
        post.ColorFormat = D3DDDIFMT_A8R8G8B8;
        post.Width = 800; post.Height = 1280; post.Pitch = 3200;
        if (boot == BOOT_R76_HDMI) {
            post.Width = 1920; post.Height = 1080; post.Pitch = 7680;
            lit(0, 0, 1920, 1080, 2200, 44, 192, 1125, 5, 41, FBPA);
            HwPut(VOP(0x604), 0xFFF2u);
            HwPut(VOP(0x184), 0x80000033u);
        } else {
            lit(0, 0, 800, 1280, 908, 8, 56, 1317, 6, 22, FBPA);
            HwPut(VOP(0x604), 0xFFF2u);
            HwPut(VOP(0x180), 0x80010003u);
        }
        HwPut(VOP(0xD00), 0x80000000u);
        HwPut(VOP(0xE00), 0x80000000u);
        return;
    }
    HwPut(0xFD8D8290u, 0x70000);                        /* PD_VOP, PD_VO0, PD_VO1 */
    HwPut(0xFD7C0000u + 0x1C0, 198); HwPut(0xFD7C0000u + 0x1C4, 2 | 1 << 6);     /* GPLL 1188 */
    HwPut(0xFD7C0000u + 0x1A0, 125); HwPut(0xFD7C0000u + 0x1A4, 2 | 0 << 6);     /* CPLL 1500 */
    HwPut(0xFD7C0000u + 0x300 + 110 * 4, 1 << 5 | 1);   /* ACLK_VOP_ROOT: CPLL / 2 */
    HwPut(0xFD5E0080u, 0xE); HwPut(0xFD5E4080u, 0xE);   /* the HDPTX PHYs lock */
    HwPut(0xFED88000u + 0x288, 0xFF); HwPut(0xFED88000u + 0x38C, 0x8); HwPut(0xFED88000u + 0x354, 3);
    HwPut(0xFD5A6000u, 0xC00 | 0xE4);
    HwPut(VOP(0x600), 1u << 28);
    HwPut(VOP(0x604), 0x76543210u);
    HwPut(VOP(0x608), 0xA5A47738u);
    HwPut(VOP(0x030), 1u << 28);
    for (int vp = 0; vp < 4; vp++)
        HwPut(VOP(0xC00 + vp * 0x100), 0x80000000u);
    HwPut(0xFEBD0004u, 1000); HwPut(0xFEBD0008u, 800); HwPut(0xFEBD000Cu, 0xB);   /* the backlight's PWM */
    memset(&post, 0, sizeof(post));
    post.PhysicAddress.QuadPart = FBPA;
    post.ColorFormat = D3DDDIFMT_A8R8G8B8;
    if (boot == BOOT_DSI_VP2 || boot == BOOT_DSI_VP3) {
        int vp3 = boot == BOOT_DSI_VP3;
        post.Width = 800; post.Height = 1280;
        lit(vp3 ? 3 : 2, 2, 800, 1280, 908, 8, 56, 1317, 6, 22, FBPA);
        HwPut(VOP(0x28), 1u << 7 | (vp3 ? 1u << 21 : 0));       /* DSI1 */
        if (vp3) {
            HwPut(VOP(0x604), 0x46571302u);
            HwPut(VOP(0x608), 0xB4B47531u);
        }
    } else {
        post.Width = 1920; post.Height = 1080;
        int f = boot >= BOOT_F_HDMI0, one = boot == BOOT_HDMI1 || boot == BOOT_F_HDMI1, vp = boot == BOOT_F_HDMI0 ? 0 : 2;
        lit(vp, boot == BOOT_F_HDMI0 ? 0 : boot == BOOT_F_HDMI1 ? 3 : 2, 1920, 1080, 2200, 44, 192, 1125, 5, 41, FBPA);
        HwPut(VOP(0x28), one ? 1u << 5 | vp << 18 : 1u << 3 | vp << 16);
        if (f) {
            HwPut(VOP(0x604), 0x46571302u);
            HwPut(VOP(0x608), 0xB4B47531u);
        }
    }
    post.Pitch = post.Width * 4;
}

void HwScreen(UINT w, UINT h) { post.Width = w; post.Height = h; post.Pitch = w * 4; }

/* ---- time, locks, threads ---- */
void (*HwOnDelay)(void);

ULONG64 KeQueryInterruptTime(void) { return Now; }
LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER hz)
{
    LARGE_INTEGER t;
    if (hz) hz->QuadPart = 10000000;
    t.QuadPart = (LONGLONG)Now;
    return t;
}
NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN a, PLARGE_INTEGER t) { Now += (ULONG64)-t->QuadPart; if (HwOnDelay) HwOnDelay(); return 0; }
void MkLock(int *Held) { NEED(!*Held); *Held = 1; }
void MkUnlock(int *Held) { NEED(*Held); *Held = 0; }

#define MAXT 4
static struct { pthread_t t; KSTART_ROUTINE *f; PVOID ctx; sem_t go; int used, done, timed; PVOID on; const char *what; } th[MAXT];
static sem_t back;
static __thread int me = -1;
static struct { PVOID p; } evs[64];
static int nev;

static int isEvent(PVOID p) { for (int i = 0; i < nev; i++) if (evs[i].p == p) return 1; return 0; }
void KeInitializeEvent(PKEVENT e, int type, BOOLEAN state)
{
    e->Signalled = state; e->Auto = type == SynchronizationEvent;
    if (!isEvent(e)) { NEED(nev < 64); evs[nev++].p = e; }
}
LONG KeSetEvent(PKEVENT e, LONG i, BOOLEAN w) { int o = e->Signalled; e->Signalled = 1; return o; }

static void resume(int i)
{
    NEED(me < 0);
    sem_post(&th[i].go);
    sem_wait(&back);
}
static void *trun(void *a)
{
    me = (int)(long)a;
    sem_wait(&th[me].go);
    th[me].f(th[me].ctx);
    NEED(!"a system thread returned");
    return NULL;
}
void PsTerminateSystemThread(NTSTATUS st) { th[me].done = 1; sem_post(&back); pthread_exit(NULL); }
static PVOID dummyType;
PVOID *PsThreadType = &dummyType, *IoFileObjectType = &dummyType;
NTSTATUS PsCreateSystemThread(HANDLE *h, ULONG ac, OBJECT_ATTRIBUTES *oa, HANDLE p, PVOID c, KSTART_ROUTINE *f, PVOID ctx)
{
    int i = 0;
    if (th[0].ctx == NULL && !th[0].used) sem_init(&back, 0, 0);
    while (i < MAXT && th[i].used) i++;
    NEED(i < MAXT);
    memset(&th[i], 0, sizeof(th[i]));
    th[i].used = 1; th[i].f = f; th[i].ctx = ctx;
    sem_init(&th[i].go, 0, 0);
    pthread_create(&th[i].t, NULL, trun, (void *)(long)i);
    *h = &th[i];
    resume(i);
    return 0;
}
NTSTATUS ObReferenceObjectByHandle(HANDLE h, ULONG a, PVOID t, int m, PVOID *o, PVOID i) { *o = h; return 0; }
void ObDereferenceObject(PVOID o) { }
NTSTATUS ZwClose(HANDLE h) { return 0; }

NTSTATUS KeWaitForSingleObject(PVOID o, int r, int m, BOOLEAN al, PLARGE_INTEGER to)
{
    if (o >= (PVOID)th && o < (PVOID)(th + MAXT)) {
        int i = (int)((char *)o - (char *)th) / (int)sizeof(th[0]);
        for (int k = 0; !th[i].done; k++) { NEED(k < 1000); resume(i); }
        pthread_join(th[i].t, NULL);
        th[i].used = 0;
        return 0;
    }
    if (isEvent(o)) {
        PKEVENT e = o;
        if (!e->Signalled && me >= 0) {
            if (to && SteadyClock != 2) Now += (ULONG64)-to->QuadPart;
            sem_post(&back);
            sem_wait(&th[me].go);
            while (!e->Signalled && !to) { sem_post(&back); sem_wait(&th[me].go); }
        }
        if (!e->Signalled) return STATUS_TIMEOUT;
        if (e->Auto) e->Signalled = 0;
        return 0;
    }
    /* A mutex: threads change only at waits on events, so nobody else may
     * have it; the owner may take it again. */
    ((KMUTEX *)o)->Held++;
    return 0;
}
LONG KeReleaseMutex(KMUTEX *m, BOOLEAN w) { NEED(m->Held > 0); return m->Held-- - 1; }
/* Held at a thread's wait would be a deadlock: checked by Pump. */

void MwDebugMutex(void);
void Pump(int polls)
{
    for (int k = 0; k < polls; k++)
        for (int i = 0; i < MAXT; i++)
            if (th[i].used && !th[i].done) {
                resume(i);
                NEED(Ad == NULL || (!Ad->Hdmi.HwLock.Held && !Ad->Hdmi.StateLock.Held && !Ad->CopyLock.Held));
            }
}

/* ---- memory ---- */

PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS pa, SIZE_T n, ULONG prot) { return base + pa.QuadPart; }
void MmUnmapIoSpace(PVOID va, SIZE_T n) { }
static struct { ULONG64 pa; SIZE_T n; } blk[32];
static ULONG64 used;
unsigned MmLive(void) { unsigned n = 0; for (int i = 0; i < 32; i++) n += blk[i].n != 0; return n; }
PVOID MmAllocateContiguousMemorySpecifyCache(SIZE_T n, PHYSICAL_ADDRESS lo, PHYSICAL_ADDRESS hi, PHYSICAL_ADDRESS b, MEMORY_CACHING_TYPE c)
{
    ULONG64 pa = 0x40000000ull;
    int i, again;
    n = (n + PAGE_SIZE - 1) & ~(SIZE_T)(PAGE_SIZE - 1);
    if (n > (8u << 20) && Bd.allocFail > 0) { Bd.allocFail--; return NULL; }
    if (Bd.ramMb && n > (4u << 20) && used + n > (ULONG64)Bd.ramMb << 20) return NULL;
    do {
        again = 0;
        for (i = 0; i < 32; i++)
            if (blk[i].n && pa < blk[i].pa + blk[i].n && blk[i].pa < pa + n) { pa = blk[i].pa + blk[i].n; again = 1; }
    } while (again);
    NEED(pa + n < 0xC0000000ull);
    for (i = 0; i < 32 && blk[i].n; i++) ;
    NEED(i < 32);
    blk[i].pa = pa; blk[i].n = n; used += n;
    return base + pa;
}
/* Is that physical range memory the driver has, or the firmware's screen. */
int Owned(ULONG64 pa, ULONG64 n)
{
    if (pa >= FBPA && pa + n <= FBPA + 0x2000000ull) return 1;
    for (int i = 0; i < 32; i++)
        if (blk[i].n && pa >= blk[i].pa && pa + n <= blk[i].pa + blk[i].n) return 1;
    return 0;
}
void MmFreeContiguousMemorySpecifyCache(PVOID p, SIZE_T n, MEMORY_CACHING_TYPE c)
{
    n = (n + PAGE_SIZE - 1) & ~(SIZE_T)(PAGE_SIZE - 1);
    for (int i = 0; i < 32; i++)
        if (blk[i].n && base + blk[i].pa == p) {
            NEED(blk[i].n == n);
            /* Nothing on the screen may read it. */
            for (int e = 0; e < 4 && !R76 && HwRd(0xFDD97E04u) % 2 == 0; e++)
                if ((HwRd(VOP(0x1810 + e * 0x200)) & 1) && !(HwRd(VOP(0xC00) + ((HwRd(VOP(0x608)) >> (24 + 2 * e)) & 3) * 0x100) >> 31)) {
                    ULONG a = HwRd(VOP(0x1814 + e * 0x200));
                    CHECK(a < blk[i].pa || a >= blk[i].pa + blk[i].n, "freed memory that Esmart%d reads (%x)", e, a);
                }
            used -= n; blk[i].n = 0;
            return;
        }
    NEED(!"freed what was never allocated");
}
PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID va) { PHYSICAL_ADDRESS p; p.QuadPart = (unsigned char *)va - base; return p; }
BOOLEAN MmIsAddressValid(PVOID va)
{
    ULONG64 pa = (unsigned char *)va - base;
    for (int i = 0; i < 32; i++) if (blk[i].n && pa >= blk[i].pa && pa < blk[i].pa + blk[i].n) return 1;
    return 0;
}
PVOID ExAllocatePool2(ULONG f, SIZE_T n, ULONG t) { return calloc(1, n); }
void ExFreePoolWithTag(PVOID p, ULONG t) { free(p); }
SIZE_T RtlCompareMemory(const void *a, const void *b, SIZE_T n)
{ SIZE_T i = 0; while (i < n && ((const char *)a)[i] == ((const char *)b)[i]) i++; return i; }
volatile LONG64 MkPagesLive;
volatile LONG MkMapsLive;

/* ---- the registry ---- */

static struct { char n[48]; ULONG v; } sets[64], tr[4096];
static int nsets, ntr;
static char *nar(const wchar_t *w) { static char b[4][64]; static int k; k = (k + 1) & 3; snprintf(b[k], 64, "%ls", w); return b[k]; }
void SetSetting(const char *n, ULONG v)
{
    for (int i = 0; i < nsets; i++) if (!strcmp(sets[i].n, n)) { sets[i].v = v; return; }
    snprintf(sets[nsets].n, 48, "%s", n); sets[nsets++].v = v;
}
void ClearSettings(void) { nsets = 0; }
int HasSetting(const char *n) { for (int i = 0; i < nsets; i++) if (!strcmp(sets[i].n, n)) return 1; return 0; }
ULONG MwSetting(MW_ADAPTER *A, PCWSTR N, ULONG d)
{ char *n = nar(N); for (int i = 0; i < nsets; i++) if (!strcmp(sets[i].n, n)) return sets[i].v; return d; }
void MwSetSetting(MW_ADAPTER *A, PCWSTR N, ULONG v) { SetSetting(nar(N), v); }
void MwLog(MW_ADAPTER *A, PCWSTR N, ULONG v)
{
    static int on = -1;
    char *n = nar(N);
    if (on < 0) on = getenv("TRACE") != NULL;
    if (on) printf("    %s = 0x%x\n", n, v);
    for (int i = 0; i < ntr; i++) if (!strcmp(tr[i].n, n)) { tr[i].v = v; return; }
    NEED(ntr < 4096);
    snprintf(tr[ntr].n, 48, "%s", n); tr[ntr++].v = v;
}
ULONG Trace(const char *n) { for (int i = 0; i < ntr; i++) if (!strcmp(tr[i].n, n)) return tr[i].v; return 0xDEADDEADu; }
LONG MwLogBegin(void) { return 0; }
void MwLogEnd(MW_ADAPTER *A, LONG t, BOOLEAN f) { }
void MwBc(PCSTR f, ...) { }
NTSTATUS RtlStringCchPrintfW(WCHAR *b, SIZE_T n, PCWSTR f, ...)
{
    wchar_t g[64]; int k = 0; va_list v;
    /* %ws is Microsoft's for %ls */
    for (; *f && k < 62; f++) { g[k++] = *f; if (f[0] == '%' && f[1] == 'w') { g[k++] = 'l'; f++; } }
    g[k] = 0;
    va_start(v, f); vswprintf(b, n, g, v); va_end(v);
    return 0;
}
NTSTATUS RtlUnicodeStringPrintf(PUNICODE_STRING u, PCWSTR f, ...)
{
    wchar_t g[64]; int k = 0; va_list v;
    for (; *f && k < 62; f++) { g[k++] = *f; if (f[0] == '%' && f[1] == 'w') { g[k++] = 'l'; f++; } }
    g[k] = 0;
    va_start(v, f); vswprintf(u->Buffer, u->MaximumLength / sizeof(WCHAR), g, v); va_end(v);
    return 0;
}
static struct { char n[24]; UCHAR d[1024]; ULONG t, len; } keep[4];
NTSTATUS IoOpenDeviceRegistryKey(PDEVICE_OBJECT d, ULONG t, ULONG a, HANDLE *h) { *h = (HANDLE)1; return 0; }
NTSTATUS ZwCreateKey(HANDLE *h, ULONG a, OBJECT_ATTRIBUTES *o, ULONG t, PVOID c, ULONG op, PULONG d) { *h = (HANDLE)2; return 0; }
NTSTATUS ZwQueryValueKey(HANDLE h, PUNICODE_STRING n, int c, PVOID v, ULONG sz, PULONG len)
{
    KEY_VALUE_PARTIAL_INFORMATION *k = v;
    for (int i = 0; i < 4; i++) if (keep[i].len && !strcmp(keep[i].n, nar(n->Buffer))) {
        if (offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + keep[i].len > sz) return STATUS_BUFFER_TOO_SMALL;
        k->Type = keep[i].t; k->DataLength = keep[i].len; memcpy(k->Data, keep[i].d, keep[i].len); return 0;
    }
    return STATUS_OBJECT_NAME_NOT_FOUND;
}
NTSTATUS ZwSetValueKey(HANDLE h, PUNICODE_STRING n, ULONG t, ULONG ty, PVOID v, ULONG len)
{
    int i;
    for (i = 0; i < 4 && keep[i].len && strcmp(keep[i].n, nar(n->Buffer)); i++) ;
    NEED(i < 4 && len <= 1024);
    snprintf(keep[i].n, 24, "%s", nar(n->Buffer)); memcpy(keep[i].d, v, len); keep[i].t = ty; keep[i].len = len;
    return 0;
}
void ForgetKept(void) { nev = 0;  memset(keep, 0, sizeof(keep)); memset(blk, 0, sizeof(blk)); used = 0; }

/* ---- callbacks of other drivers ---- */
NTSTATUS ExCreateCallback(PVOID *cb, OBJECT_ATTRIBUTES *o, BOOLEAN c, BOOLEAN m) { *cb = (PVOID)16; return 0; }
static CALLBACK_FUNCTION *cbF; static PVOID cbC;
PVOID ExRegisterCallback(PVOID cb, CALLBACK_FUNCTION *f, PVOID c) { cbF = f; cbC = c; return (PVOID)16; }
void ExUnregisterCallback(PVOID r) { cbF = NULL; }
static RK_USBC_PORT_STATE usbc;
void ExNotifyCallback(PVOID cb, PVOID a, PVOID b)
{ if (a == RK_USBC_PORT_QUERY && Bd.usbcpd) { RK_USBC_PORT_STATE *s = b; *s = usbc; s->Size = sizeof(*s); s->Version = 1; } }
/* rkusbcpd started, the port not looked at yet. */
void UsbcUndecided(void) { memset(&usbc, 0, sizeof(usbc)); }
/* rkusbcpd: an adapter plugged in or pulled out. */
/* rkusbcpd about to reset the PHY: 1, it may. */
int UsbcPrepare(void)
{
    RK_USBC_PHY_PREPARE p = { 0 };
    p.State = usbc;
    if (cbF) cbF(cbC, RK_USBC_PORT_PHY_PREPARE, &p);
    if (p.Acks >= p.Listeners && (HwRd(DP + 0x300) >> 5 & 1)) DpDirty++;
    return p.Acks >= p.Listeners;
}
void UsbC(int in)
{
    memset(&usbc.Attached, 0, sizeof(usbc) - offsetof(RK_USBC_PORT_STATE, Attached));
    usbc.Size = sizeof(usbc); usbc.Version = 1; usbc.Generation++;
    if (in) { usbc.PhyGeneration++; usbc.Attached = 1; usbc.DpConfigured = 1; usbc.DpLanes = 4; usbc.Hpd = 1; }
    if (cbF) cbF(cbC, in ? RK_USBC_PORT_PHY_DONE : RK_USBC_PORT_STATE_CHANGED, &usbc);
}

/* ---- the parts of the driver that are not here ---- */
ULONG MwDdiInterface = 0x5023, MwStepNow, MwWddm2RotOffset = 1;
void Mw2xRotationSupport(D3DKMDT_VIDPN_PRESENT_PATH_ROTATION_SUPPORT *R) { R->Offset0 = 1; }
void Mw2xTargetMode(D3DKMDT_VIDPN_TARGET_MODE *M, D3DKMDT_MODE_PREFERENCE P, BOOLEAN Ten) { M->Preference = P; }
void MwDcCleanInvalidate(PVOID v, SIZE_T n) { }
void MwDcClean(PVOID v, SIZE_T n) { }
PUCHAR MwAllocKva(MW_ALLOCATION *a, PMDL m) { return base + a->GpuVa; }
SIZE_T MwAllocKvaBytes(const MW_ALLOCATION *a) { return a->Size; }

extern void MwCopyThreadStop(MW_ADAPTER *A);
void MwAdapterStop(MW_ADAPTER *A)
{
    A->Stopping = TRUE;
    MwCopyThreadStop(A);
    MwHpdStop(A);
    MwDisplayStop(A);
    MwBacklightStop(A);
}
extern NTSTATUS MwCopyThreadStart(MW_ADAPTER *A);

/* ---- dxgkrnl ---- */
unsigned VsyncBy[8], Indicates;
ULONG64 VsyncAddr[8];
int Told[8];

/* ---- the flip queue ---- */
extern DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 MwSetVidPnSourceAddressWithMultiPlaneOverlay3 __attribute__((weak));
int Wddm24;
unsigned OverlayVsyncs;
static TOPO shownTopo;          /* the last committed */
static struct { ULONGLONG sent, done; ULONG64 addr[4096]; const MW_ALLOCATION *shown; } fq[8];
unsigned FlipsPending(ULONG src) { return (unsigned)(fq[src].sent - fq[src].done); }

/* VidSchiProcessIsrVSync and VidSchiIsExpectedVSyncCookie of 26100.9711. */
static void overlayVsync(DXGKARGCB_NOTIFY_INTERRUPT_DATA *d)
{
    ULONG t = d->CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId, s = 8;
    DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 *p = d->CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo;
    CHECK(d->CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount == 1 && p->LayerIndex == 0,
          "more planes than the adapter has: bugcheck 0x119, P1 0xE");
    CHECK(d->CrtcVsyncWithMultiPlaneOverlay2.GpuFrequency == 10000000 && d->CrtcVsyncWithMultiPlaneOverlay2.GpuClockCounter == Now, "the vsync's clock");
    NEED(t < 8);
    VsyncBy[t]++; OverlayVsyncs++;
    for (int i = 0; i < shownTopo.n; i++) if (shownTopo.p[i].tgt == t) s = shownTopo.p[i].src;
    if (s == 8 || p->PresentId == 0) return;
    CHECK(p->PresentId <= fq[s].sent, "source %u: a flip that was never sent, %llu of %llu", s, p->PresentId, fq[s].sent);
    if (p->PresentId > fq[s].done) fq[s].done = p->PresentId;
    VsyncAddr[t] = fq[s].addr[p->PresentId % 4096];
    /* the newest one: the driver must really have shown it */
    if (p->PresentId == fq[s].sent) {
        ULONG x = MwSrcIn(Ad, s);
        CHECK(x == 0 ? Ad->ShownSeq == Ad->FlipSeq || Ad->ScanShowing || !Ad->SourceVisible
                     : Ad->Hdmi.X[x - 1].ShownSeq == Ad->Hdmi.X[x - 1].FlipSeq || Ad->Hdmi.X[x - 1].Showing || !Ad->Hdmi.X[x - 1].Visible,
              "source %u: reported before it was copied", s);
    }
}
/* One flip as VidSchiSetupMmIoFlipMultiPlaneOverlay3 makes it; a NULL: the
 * plane off. */
static NTSTATUS overlayFlip(ULONG src, MW_ALLOCATION *a, ULONG64 addr, int direct)
{
    DXGK_PRIMARYCONTEXTDATA c = { 0 }, *pc = &c;
    DXGK_MULTIPLANE_OVERLAY_PLANE3 p = { 0 }, *pp = &p;
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 f = { 0 };
    NTSTATUS st;
    f.VidPnSourceId = src;
    f.PlaneCount = 1;
    f.ppPlanes = &pp;
    if (!direct) p.InputFlags.FlipOnNextVSync = 1;
    if (a) {
        c.hAllocation = a;
        c.SegmentAddress.QuadPart = addr;
        p.InputFlags.Enabled = 1;
        p.PresentId = ++fq[src].sent;
        p.ContextCount = 1;
        p.ppContextData = &pc;
        fq[src].addr[p.PresentId % 4096] = addr;
    }
    fq[src].shown = a;
    st = MwSetVidPnSourceAddressWithMultiPlaneOverlay3(Ad, &f);
    CHECK(st == 0 && f.OutputFlags.Value == 0 && p.OutputFlags.Value == 0, "source %u: status %x, flags %x %x", src, st, f.OutputFlags.Value, p.OutputFlags.Value);
    return st;
}

static NTSTATUS cbAcquire(HANDLE h, DXGK_DISPLAY_INFORMATION *d) { *d = post; return 0; }
static NTSTATUS cbAcpi(HANDLE h, ULONG u, ACPI_EVAL_INPUT_BUFFER_COMPLEX *i, ULONG n, ACPI_EVAL_OUTPUT_BUFFER *o, ULONG m) { return STATUS_OBJECT_NAME_NOT_FOUND; }
static CM_RESOURCE_LIST res;
static NTSTATUS cbInfo(HANDLE h, DXGK_DEVICE_INFO *i)
{
    res.Count = 1;
    res.List[0].PartialResourceList.Count = HwBoot == BOOT_DSI_VP2 || HwBoot == BOOT_DSI_VP3 || HwBoot == BOOT_R76_DSI ? 2 : 1;
    for (int k = 0; k < 2; k++) {
        res.List[0].PartialResourceList.PartialDescriptors[k].Type = CmResourceTypeMemory;
        res.List[0].PartialResourceList.PartialDescriptors[k].u.Memory.Start.QuadPart = !k ? 0xFB000000ll : HwBoot == BOOT_R76_DSI ? 0x2ADD0000ll : 0xFEBD0000ll;
        res.List[0].PartialResourceList.PartialDescriptors[k].u.Memory.Length = !k ? 0x200000 : HwBoot == BOOT_R76_DSI ? 0x1000 : 0x10;
    }
    i->TranslatedResourceList = &res;
    return 0;
}
static NTSTATUS cbIndicate(HANDLE h, DXGK_CHILD_STATUS *s) { NEED(s->ChildUid < 8); Told[s->ChildUid] = s->HotPlug.Connected; Indicates++; return 0; }
static void cbNotify(HANDLE h, DXGKARGCB_NOTIFY_INTERRUPT_DATA *d)
{
    if (d->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2) {
        CHECK(Wddm24 && MwSetVidPnSourceAddressWithMultiPlaneOverlay3, "an overlay vsync below 2.3");
        overlayVsync(d);
        return;
    }
    NEED(d->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC);
    NEED(d->CrtcVsync.VidPnTargetId < 8); VsyncBy[d->CrtcVsync.VidPnTargetId]++; VsyncAddr[d->CrtcVsync.VidPnTargetId] = d->CrtcVsync.PhysicalAddress.QuadPart;
}
static void cbDpc(HANDLE h) { }
static BOOLEAN cbQueue(HANDLE h) { return 1; }
static NTSTATUS cbSync(HANDLE h, PKSYNCHRONIZE_ROUTINE f, PVOID c, ULONG m, BOOLEAN *r) { *r = f(c); return 0; }

/* a VidPN */
#define MAXM 80
typedef struct {
    int sn[8], tn[8], sp[8], tp[8];             /* counts, the pinned one or -1 */
    D3DKMDT_VIDPN_SOURCE_MODE s[8][MAXM];
    D3DKMDT_VIDPN_TARGET_MODE t[8][MAXM];
    int n;
    D3DKMDT_VIDPN_PRESENT_PATH p[5];
    int refs;
} VIDPN;
typedef struct { int kind; ULONG id; VIDPN *v; int n, pin; D3DKMDT_VIDPN_SOURCE_MODE s[MAXM]; D3DKMDT_VIDPN_TARGET_MODE t[MAXM]; } MSET_;
static VIDPN vp;
static int sets_live;
static MSET_ *mk(int kind, ULONG id) { MSET_ *m = calloc(1, sizeof(*m)); m->kind = kind; m->id = id; m->pin = -1; sets_live++; return m; }
#define MS(h) ((MSET_ *)(h))
static NTSTATUS sPinned(D3DKMDT_HVIDPNSOURCEMODESET h, const D3DKMDT_VIDPN_SOURCE_MODE **m)
{ if (MS(h)->pin < 0) { *m = NULL; return STATUS_GRAPHICS_MODE_NOT_PINNED; } *m = &MS(h)->s[MS(h)->pin]; return 0; }
static NTSTATUS sRel(D3DKMDT_HVIDPNSOURCEMODESET h, const D3DKMDT_VIDPN_SOURCE_MODE *m) { return 0; }
static NTSTATUS sNew(D3DKMDT_HVIDPNSOURCEMODESET h, D3DKMDT_VIDPN_SOURCE_MODE **m) { NEED(MS(h)->n < MAXM); *m = &MS(h)->s[MS(h)->n]; memset(*m, 0, sizeof(**m)); return 0; }
static NTSTATUS sAdd(D3DKMDT_HVIDPNSOURCEMODESET h, D3DKMDT_VIDPN_SOURCE_MODE *m) { NEED(m == &MS(h)->s[MS(h)->n]); MS(h)->n++; return 0; }
static NTSTATUS tPinned(D3DKMDT_HVIDPNTARGETMODESET h, const D3DKMDT_VIDPN_TARGET_MODE **m)
{ if (MS(h)->pin < 0) { *m = NULL; return STATUS_GRAPHICS_MODE_NOT_PINNED; } *m = &MS(h)->t[MS(h)->pin]; return 0; }
static NTSTATUS tRel(D3DKMDT_HVIDPNTARGETMODESET h, const D3DKMDT_VIDPN_TARGET_MODE *m) { return 0; }
static NTSTATUS tNew(D3DKMDT_HVIDPNTARGETMODESET h, D3DKMDT_VIDPN_TARGET_MODE **m) { NEED(MS(h)->n < MAXM); *m = &MS(h)->t[MS(h)->n]; memset(*m, 0, sizeof(**m)); return 0; }
static NTSTATUS tAdd(D3DKMDT_HVIDPNTARGETMODESET h, D3DKMDT_VIDPN_TARGET_MODE *m) { NEED(m == &MS(h)->t[MS(h)->n]); MS(h)->n++; return 0; }
static const DXGK_VIDPNSOURCEMODESET_INTERFACE sIf = { sPinned, sRel, sNew, sAdd };
static const DXGK_VIDPNTARGETMODESET_INTERFACE tIf = { tPinned, tRel, tNew, tAdd };
static NTSTATUS acqS(D3DKMDT_HVIDPN h, ULONG id, D3DKMDT_HVIDPNSOURCEMODESET *o, const DXGK_VIDPNSOURCEMODESET_INTERFACE **i)
{ MSET_ *m; NEED(id < 8); m = mk(0, id); m->n = vp.sn[id]; m->pin = vp.sp[id]; memcpy(m->s, vp.s[id], sizeof(m->s)); *o = (ULONG_PTR)m; *i = &sIf; return 0; }
static NTSTATUS relS(D3DKMDT_HVIDPN h, D3DKMDT_HVIDPNSOURCEMODESET s) { sets_live--; free(MS(s)); return 0; }
static NTSTATUS newS(D3DKMDT_HVIDPN h, ULONG id, D3DKMDT_HVIDPNSOURCEMODESET *o, const DXGK_VIDPNSOURCEMODESET_INTERFACE **i)
{ NEED(id < 8); *o = (ULONG_PTR)mk(0, id); *i = &sIf; return 0; }
static NTSTATUS asgS(D3DKMDT_HVIDPN h, ULONG id, D3DKMDT_HVIDPNSOURCEMODESET s)
{ NEED(vp.sp[id] < 0); memcpy(vp.s[id], MS(s)->s, sizeof(vp.s[id])); vp.sn[id] = MS(s)->n; return relS(h, s); }
static NTSTATUS acqT(D3DKMDT_HVIDPN h, ULONG id, D3DKMDT_HVIDPNTARGETMODESET *o, const DXGK_VIDPNTARGETMODESET_INTERFACE **i)
{ MSET_ *m; NEED(id < 8); m = mk(1, id); m->n = vp.tn[id]; m->pin = vp.tp[id]; memcpy(m->t, vp.t[id], sizeof(m->t)); *o = (ULONG_PTR)m; *i = &tIf; return 0; }
static NTSTATUS newT(D3DKMDT_HVIDPN h, ULONG id, D3DKMDT_HVIDPNTARGETMODESET *o, const DXGK_VIDPNTARGETMODESET_INTERFACE **i)
{ NEED(id < 8); *o = (ULONG_PTR)mk(1, id); *i = &tIf; return 0; }
static NTSTATUS asgT(D3DKMDT_HVIDPN h, ULONG id, D3DKMDT_HVIDPNTARGETMODESET s)
{ NEED(vp.tp[id] < 0); memcpy(vp.t[id], MS(s)->t, sizeof(vp.t[id])); vp.tn[id] = MS(s)->n; return relS(h, s); }
static NTSTATUS first(D3DKMDT_HVIDPNTOPOLOGY t, const D3DKMDT_VIDPN_PRESENT_PATH **p)
{ if (!vp.n) { *p = NULL; return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET; } *p = &vp.p[0]; vp.refs++; return 0; }
static NTSTATUS next(D3DKMDT_HVIDPNTOPOLOGY t, const D3DKMDT_VIDPN_PRESENT_PATH *c, const D3DKMDT_VIDPN_PRESENT_PATH **p)
{ int i = (int)(c - vp.p) + 1; if (i >= vp.n) { *p = NULL; return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET; } *p = &vp.p[i]; vp.refs++; return 0; }
static NTSTATUS relP(D3DKMDT_HVIDPNTOPOLOGY t, const D3DKMDT_VIDPN_PRESENT_PATH *p) { vp.refs--; return 0; }
static NTSTATUS upd(D3DKMDT_HVIDPNTOPOLOGY t, const D3DKMDT_VIDPN_PRESENT_PATH *u)
{
    for (int i = 0; i < vp.n; i++)
        if (vp.p[i].VidPnSourceId == u->VidPnSourceId && vp.p[i].VidPnTargetId == u->VidPnTargetId) {
            vp.p[i].ContentTransformation.ScalingSupport = u->ContentTransformation.ScalingSupport;
            vp.p[i].ContentTransformation.RotationSupport = u->ContentTransformation.RotationSupport;
        }
    return 0;
}
static const DXGK_VIDPNTOPOLOGY_INTERFACE topIf = { first, next, relP, upd };
static NTSTATUS getTop(D3DKMDT_HVIDPN h, D3DKMDT_HVIDPNTOPOLOGY *t, const DXGK_VIDPNTOPOLOGY_INTERFACE **i) { *t = 1; *i = &topIf; return 0; }
static const DXGK_VIDPN_INTERFACE vIf = { getTop, acqS, relS, newS, asgS, acqT, (void *)relS, newT, asgT };
static NTSTATUS cbVidPn(D3DKMDT_HVIDPN h, int v, const DXGK_VIDPN_INTERFACE **i) { *i = &vIf; return 0; }

static void topo(const TOPO *t)
{
    memset(&vp, 0, sizeof(vp));
    for (int i = 0; i < 8; i++) vp.sp[i] = vp.tp[i] = -1;
    vp.n = t->n;
    for (int i = 0; i < t->n; i++) {
        vp.p[i].VidPnSourceId = t->p[i].src;
        vp.p[i].VidPnTargetId = t->p[i].tgt;
        vp.p[i].ImportanceOrdinal = i + 1;
        vp.p[i].ContentTransformation.Scaling = D3DKMDT_VPPS_UNPINNED;
        vp.p[i].ContentTransformation.Rotation = D3DKMDT_VPPR_UNPINNED;
        vp.p[i].ContentTransformation.RotationSupport.Identity = 1;
    }
}
int IsSup(void)
{
    DXGKARG_ISSUPPORTEDVIDPN a = { 1, 0 };
    NTSTATUS st = MwIsSupportedVidPn(Ad, &a);
    NEED(st == 0 && vp.refs == 0 && sets_live == 0);
    return a.IsVidPnSupported;
}
static int Enum(void)
{
    DXGKARG_ENUMVIDPNCOFUNCMODALITY a = { 1, D3DKMDT_EPT_NOPIVOT };
    NTSTATUS st = MwEnumVidPnCofuncModality(Ad, &a);
    NEED(vp.refs == 0 && sets_live == 0);
    return st == 0;
}
int Supported(const TOPO *t) { topo(t); return IsSup(); }
static ULONG hz100(const D3DKMDT_VIDEO_SIGNAL_INFO *s) { return (ULONG)(s->VSyncFreq.Numerator * 100ull / s->VSyncFreq.Denominator); }

/* Pin path i as t says; 0 when that mode is not offered. */
static int pin(const TOPO *t, int i)
{
    const PATH *q = &t->p[i];
    int best = -1, si = -1;
    if (vp.tp[q->tgt] >= 0) return 1;
    for (int k = 0; k < vp.tn[q->tgt]; k++) {
        D3DKMDT_VIDEO_SIGNAL_INFO *s = &vp.t[q->tgt][k].VideoSignalInfo;
        ULONG hz = hz100(s);
        if (q->w && (s->ActiveSize.cx != q->w || s->ActiveSize.cy != q->h)) continue;
        if (q->hz && (hz > q->hz * 100 + 150 || hz + 150 < q->hz * 100)) continue;
        if (best < 0 || (vp.t[q->tgt][k].Preference == D3DKMDT_MP_PREFERRED && !q->w)) best = k;
    }
    if (best < 0) return 0;
    if (vp.sp[q->src] < 0) {
        UINT w = q->sw ? q->sw : (UINT)vp.t[q->tgt][best].VideoSignalInfo.ActiveSize.cx;
        UINT h = q->sw ? q->sh : (UINT)vp.t[q->tgt][best].VideoSignalInfo.ActiveSize.cy;
        int shared = 0;
        for (int k = 0; k < t->n; k++) shared += t->p[k].src == q->src;
        for (int k = 0; k < vp.sn[q->src]; k++)
            if (vp.s[q->src][k].Format.Graphics.PrimSurfSize.cx == w && vp.s[q->src][k].Format.Graphics.PrimSurfSize.cy == h &&
                vp.s[q->src][k].Format.Graphics.PixelFormat == D3DDDIFMT_A8R8G8B8 && si < 0) si = k;
        if (si < 0 && shared > 1 && !q->sw && vp.sn[q->src]) si = 0;
        if (si < 0) return 0;
        vp.sp[q->src] = si;
    }
    vp.tp[q->tgt] = best;
    {
        /* dxgkrnl: another size than the source's only with a scaling the path offers. */
        const D3DKMDT_VIDPN_SOURCE_MODE *s = &vp.s[q->src][vp.sp[q->src]];
        int same = s->Format.Graphics.PrimSurfSize.cx == vp.t[q->tgt][best].VideoSignalInfo.ActiveSize.cx &&
                   s->Format.Graphics.PrimSurfSize.cy == vp.t[q->tgt][best].VideoSignalInfo.ActiveSize.cy;
        if (!same && !vp.p[i].ContentTransformation.ScalingSupport.AspectRatioCenteredMax) return 0;
        vp.p[i].ContentTransformation.Scaling = same ? D3DKMDT_VPPS_IDENTITY : D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX;
    }
    {
        D3DKMDT_VIDPN_PRESENT_PATH_ROTATION_SUPPORT r = vp.p[i].ContentTransformation.RotationSupport;
        int ok = q->rot == 0 ? r.Identity : q->rot == 90 ? r.Rotate90 : q->rot == 180 ? r.Rotate180 : r.Rotate270;
        if (!ok) return 0;
        vp.p[i].ContentTransformation.Rotation = 1 + q->rot / 90;
    }
    return 1;
}
int Set(const TOPO *t)
{
    DXGKARG_COMMITVIDPN c = { 1, 0 };
    NTSTATUS st;
    topo(t);
    if (!IsSup()) return 1;
    for (int i = 0; i < t->n; i++) {
        if (!Enum()) return 1;
        if (!pin(t, i)) return 1;
        if (!IsSup()) return 1;
    }
    st = MwCommitVidPn(Ad, &c);
    if (st == 0) shownTopo = *t;
    NEED(vp.refs == 0 && sets_live == 0);
    return st;
}
int Offered(const TOPO *t, int path, UINT w, UINT h, ULONG hz)
{
    TOPO u = *t;
    topo(t);
    for (int i = 0; i < t->n; i++)
        if (i != path) { if (!Enum() || !pin(t, i)) return -1; }
    if (!Enum()) return -1;
    u.p[path].w = w; u.p[path].h = h; u.p[path].hz = hz; u.p[path].rot = 0;
    return pin(&u, path);
}

/* ---- the adapter ---- */

static const MK_SOC soc = { 0 };
int AdapterStart(void)
{
    static MK_SOC s;
    static DEVICE_OBJECT pdo;
    DXGK_CHILD_DESCRIPTOR c[8];
    ULONG n;
    if (Ad == NULL) {
        Ad = calloc(1, sizeof(*Ad));
        s.Id = R76 ? MK_SOC_RK3576 : MK_SOC_RK3588;
        s.Caps = R76 ? MK_SOC_CAP_RK3576_DISPLAY : MK_SOC_CAP_CSF;
        Ad->Gpu.Soc = &s;
        Ad->Pdo = &pdo;
        Ad->PerfHz = 10000000;
        InitializeListHead(&Ad->LiveAllocs);
    }
    Ad->Dxgk.DeviceHandle = Ad;
    Ad->Dxgk.DxgkCbAcquirePostDisplayOwnership = cbAcquire;
    Ad->Dxgk.DxgkCbEvalAcpiMethod = cbAcpi;
    Ad->Dxgk.DxgkCbGetDeviceInformation = cbInfo;
    Ad->Dxgk.DxgkCbIndicateChildStatus = cbIndicate;
    Ad->Dxgk.DxgkCbQueryVidPnInterface = cbVidPn;
    Ad->Dxgk.DxgkCbNotifyInterrupt = cbNotify;
    Ad->Dxgk.DxgkCbNotifyDpc = cbDpc;
    Ad->Dxgk.DxgkCbQueueDpc = cbQueue;
    Ad->Dxgk.DxgkCbSynchronizeExecution = cbSync;
    for (int i = 0; i < 8; i++) { Told[i] = -1; VsyncBy[i] = 0; }
    Wddm24 = getenv("WDDM24") != NULL;
    memset(fq, 0, sizeof(fq));
    shownTopo.n = 0;
    Ad->Stopping = FALSE;
    Ad->Tspi4m = Bd.tspi4m;
    Ad->UsbcPort = Bd.tspi4m && Bd.usbcpd;
    if (MwDisplayStart(Ad) != 0) return 0;
    MwBacklightStart(Ad);
    MwHpdStart(Ad);
    MwCopyThreadStart(Ad);
    n = Ad->Hdmi.Children;
    NEED(n >= 1 && n < 8);
    NEED(MwQueryChildRelations(Ad, c, sizeof(c)) == 0);
    for (ULONG i = 0; i < n; i++) {
        DXGK_CHILD_STATUS q = { StatusConnection, c[i].ChildUid };
        MwQueryChildStatus(Ad, &q, 0);
        Told[c[i].ChildUid] = q.HotPlug.Connected;
    }
    return 1;
}
/* release: another driver gets the screen, as dxgkrnl does it when one is
 * updated or disabled. */
void AdapterStop(int release)
{
    DXGK_DISPLAY_INFORMATION d = Ad->Fb;
    if (release)
        MwStopDeviceAndReleasePostDisplayOwnership(Ad, 0, &d);
    else
        MwAdapterStop(Ad);
    post = d;
}

/* ---- primaries ---- */

static MW_ALLOCATION pr[64];
static int prUsed[64];
MW_ALLOCATION *Primary(ULONG src, UINT w, UINT h)
{
    static ULONG64 at = 0x100000000ull;
    static PFN_NUMBER pfn[9000];
    static MDL mdl;
    int i;
    ULONG pages = (PRIM_PITCH(w) * h + PAGE_SIZE - 1) / PAGE_SIZE;
    for (i = 0; i < 64 && prUsed[i]; i++) ;
    NEED(i < 64 && pages <= 9000);
    prUsed[i] = 1;
    memset(&pr[i], 0, sizeof(pr[i]));
    pr[i].Width = w; pr[i].Height = h; pr[i].Pitch = PRIM_PITCH(w); pr[i].Size = (SIZE_T)pr[i].Pitch * h;
    pr[i].Format = D3DDDIFMT_A8R8G8B8;
    pr[i].Flags = MW_ALLOC_PRIMARY | MW_ALLOC_SRC_FLAGS(src);
    /* The CPU's view: a scratch place below 4 GB; the display's: pages above it. */
    pr[i].GpuVa = 0x20000000ull + (ULONG64)(i % 8) * 0x2400000;
    for (ULONG k = 0; k < pages; k++) pfn[k] = (at >> 12) + k;
    at += (ULONG64)pages << 12;
    pr[i].Mdl = &mdl;
    ExAcquireFastMutex(&Ad->MmuLock);
    MwScanMap(Ad, &pr[i], pfn, pages);
    ExReleaseFastMutex(&Ad->MmuLock);
    pr[i].Mapped = TRUE;
    return &pr[i];
}
void Unprimary(MW_ALLOCATION *a)
{
    /* DxgkDestroyAllocationInternal, ForcePlanesOff, DisableMPOPlanes: a
     * direct call, no flip, below device level. */
    if (Wddm24)
        for (ULONG s = 0; s < 8; s++)
            if (fq[s].shown == a) {
                if (MwSetVidPnSourceAddressWithMultiPlaneOverlay3) overlayFlip(s, NULL, 0, 1);
                else CHECK(0, "source %u's shown primary destroyed: dxgkrnl calls DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 at 0 (0x3B)", s);
                fq[s].shown = NULL;
            }
    MwScanLeave(Ad, a);
    ExAcquireFastMutex(&Ad->MmuLock);
    MwScanUnmap(Ad, a);
    ExReleaseFastMutex(&Ad->MmuLock);
    a->Mapped = FALSE;
    a->Mdl = NULL;
    MwCopyForget(Ad, a, TRUE);
    prUsed[a - pr] = 0;
}
void Flip(ULONG src, MW_ALLOCATION *a)
{
    DXGKARG_SETVIDPNSOURCEADDRESS f = { 0 };
    f.VidPnSourceId = src;
    f.hAllocation = a;
    f.PrimaryAddress.QuadPart = 0x700000000ll + (a - pr) * 0x10000000ll;
    if (Wddm24 && MwSetVidPnSourceAddressWithMultiPlaneOverlay3) {
        overlayFlip(src, a, f.PrimaryAddress.QuadPart, 0);
        return;
    }
    fq[src].shown = a;
    MwSetVidPnSourceAddress(Ad, &f);
}
NTSTATUS PlaneOffFlip(ULONG src)
{
    DXGK_MULTIPLANE_OVERLAY_PLANE p = { 0 };
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY f = { 0 };
    if (Wddm24 && MwSetVidPnSourceAddressWithMultiPlaneOverlay3)
        return overlayFlip(src, NULL, 0, 0);
    fq[src].shown = NULL;
    f.VidPnSourceId = src;
    f.Flags.Value = 4;          /* FlipOnNextVSync */
    f.PlaneCount = 1;
    f.pPlanes = &p;
    return MwSetVidPnSourceAddressWithMultiPlaneOverlay(Ad, &f);
}

MW_HITCH *volatile MwHitchOn;
volatile unsigned char MwStage[MW_ST_COUNT];
void MwHitchPut(MW_HITCH *H, ULONG64 t, ULONG c, ULONG p, ULONG a, ULONG64 b) { }
void MwHitchSince(MW_HITCH *H, ULONG c, ULONG p, ULONG64 t, ULONG l, ULONG64 b) { }
void MwHitchWait(ULONG k, ULONG f, ULONG64 s, ULONG64 e) { }
void MwHitchService(void) { }
NTSTATUS MwCsfFlushCaches(MW_CSF *c) { return 0; }
BOOLEAN ExAcquireRundownProtection(EX_RUNDOWN_REF *r) { return FALSE; }
void ExReleaseRundownProtection(EX_RUNDOWN_REF *r) { }
HANDLE PsGetCurrentProcessId(void) { return (HANDLE)4; }
void MwAllocNoPages(MW_ADAPTER *A, MW_ALLOCATION *a) { a->Mdl = NULL; }

PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void)
{
    PPHYSICAL_MEMORY_RANGE r = calloc(3, sizeof(*r));
    ULONG mb = Bd.boardMb ? Bd.boardMb : 16384;
    r[0].NumberOfBytes.QuadPart = 0xF0000000ll;
    r[1].NumberOfBytes.QuadPart = ((LONGLONG)mb << 20) - 0xF0000000ll;
    return r;
}
