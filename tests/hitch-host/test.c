// SPDX-License-Identifier: GPL-2.0
/*
 * hitch-host: the hitch recorder's ring, waits, captures and reading
 * (include/maliwddm_hitch.h), with a counter of 1 MHz: ticks are us.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#define __inline inline
#define MW_HX_INC(p)    __atomic_add_fetch((p), 1u, __ATOMIC_SEQ_CST)
#define MW_HX_BARRIER() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#include "maliwddm_hitch.h"

static int failures, checks;

#define CHECK_EQ(a, b) do { unsigned long long _a = (unsigned long long)(a), _b = (unsigned long long)(b); \
    checks++; if (_a != _b) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s == %llu, want %llu\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#define MS 1000ull
#define DWM MW_HX_DWM

static MW_HITCH *fresh(unsigned ms)
{
    static MW_HITCH *h;

    free(h);
    h = calloc(1, sizeof(*h));
    h->Hz = 1000000;
    h->Ms = ms;
    return h;
}

static void ev(MW_HITCH *h, mw_u64 t, mw_u32 code, mw_u32 pid, mw_u32 a, mw_u64 b)
{
    MwHxPut(h, t, 3, code, pid, a, b);
}

static MW_HITCH_SUM sum(const MW_HITCH *h, unsigned i)
{
    MW_HITCH_SUM s;

    MwHxSum(h->Cap[i].Ev, h->Cap[i].Info.Count, h->Cap[i].Info.Start, h->Cap[i].Info.End, h->Hz, &s);
    return s;
}

/* Desktop at rest: a vsync, a dwm buffer done in 2 ms, every 16.667 ms. */
static mw_u32 desktop(MW_HITCH *h, mw_u64 from, mw_u64 to, mw_u32 fence, int submits)
{
    for (mw_u64 t = from; t < to; t += 16667) {
        ev(h, t, MW_HX_VSYNC, 0, 16667, 0);
        MwHxService(h, t, 0);
        if (!submits)
            continue;
        fence++;
        ev(h, t + 1000, MW_HX_SUBMIT, 40, fence, DWM | 1);
        MwHxSubmitted(h, fence, 1, t + 1000);
        ev(h, t + 1100, MW_HX_START, 0, fence, 1);
        ev(h, t + 2900, MW_HX_FINISH, 0, fence, 1);
        ev(h, t + 3000, MW_HX_DONE, 0, fence, 0);
        MwHxCompleted(h, fence, t + 3000);
    }
    return fence;
}

static void test_quiet(void)
{
    MW_HITCH *h = fresh(60);

    desktop(h, 1000 * MS, 9000 * MS, 100, 1);
    CHECK_EQ(h->Total, 0);
    CHECK_EQ(h->TrigNext, 0);
    CHECK_EQ(h->OutN, 0);
    CHECK_EQ(h->Next > MW_HITCH_RING / 4, 1);
}

/* dwm's buffer finished on its own group and waits for FurMark's fence. */
static void test_order(void)
{
    MW_HITCH *h = fresh(60);
    mw_u64 t = 5000 * MS;
    MW_HITCH_SUM s;
    mw_u32 f = desktop(h, 4000 * MS, t, 0xFFFFFFF0u, 1);    /* the fences wrap */

    ev(h, t, MW_HX_SUBMIT, 77, f + 1, 1);
    MwHxSubmitted(h, f + 1, 0, t);
    ev(h, t + 50, MW_HX_START, 0, f + 1, 1);
    ev(h, t + 1000, MW_HX_SUBMIT, 40, f + 2, DWM | 1);
    MwHxSubmitted(h, f + 2, 1, t + 1000);
    ev(h, t + 1100, MW_HX_START, 0, f + 2, 1);
    ev(h, t + 3000, MW_HX_FINISH, 0, f + 2, 1);
    for (unsigned k = 1; k <= 12; k++)
        ev(h, t + k * 16667, MW_HX_VSYNC, 0, 16667, 0);
    ev(h, t + 201 * MS, MW_HX_DONE, 0, f + 2, 0);
    MwHxCompleted(h, f + 2, t + 201 * MS);
    CHECK_EQ(h->OutN, 0);
    MwHxService(h, t + 202 * MS, 0);
    CHECK_EQ(h->Held, 0);               /* its aftermath first */
    desktop(h, t + 202 * MS, t + 300 * MS, f + 2, 1);
    CHECK_EQ(h->Held, 1);
    CHECK_EQ(h->Cap[0].Info.Kind, MW_HITCH_BUFFER);
    CHECK_EQ(h->Cap[0].Info.Fence, f + 2);
    CHECK_EQ(h->Cap[0].Info.Start, t + 1000);
    CHECK_EQ(h->Cap[0].Info.End, t + 201 * MS);
    s = sum(h, 0);
    CHECK_EQ(s.DwmLateFence, f + 2);
    CHECK_EQ(s.DwmLateUs, 200 * MS);
    CHECK_EQ(s.DwmHeldUs, 198 * MS);
    CHECK_EQ(s.DwmQueueUs, 100);
    CHECK_EQ(s.OtherPid, 77);
    CHECK_EQ(s.OtherLongUs, 201 * MS);
    CHECK_EQ(MwHxWhy(&s), MW_HV_ORDER);
    MwHxClear(h);
    CHECK_EQ(h->Held + h->Total, 0);
}

/* The worker is ready and not run; one vsync wait and one mark see it too. */
static void test_worker_merge(void)
{
    MW_HITCH *h = fresh(60);
    mw_u64 t = 5000 * MS;
    MW_HITCH_SUM s;
    mw_u32 why;

    desktop(h, 4000 * MS, t, 10, 1);
    ev(h, t, MW_HX_SUBMIT, 40, 500, DWM | 1);
    MwHxSubmitted(h, 500, 1, t);
    ev(h, t + 250 * MS, MW_HX_WAKE, 0, 249 * MS, 0);
    ev(h, t + 250 * MS, MW_HX_START, 0, 500, 1);
    ev(h, t + 252 * MS, MW_HX_FINISH, 0, 500, 0);
    ev(h, t + 252 * MS, MW_HX_DONE, 0, 500, 0);
    MwHxCompleted(h, 500, t + 252 * MS);
    MwHxWait(h, MW_HITCH_FLIP, 0, t + 100 * MS, t + 260 * MS);
    MwHxWait(h, MW_HITCH_MARK, 0, t - 5 * MS, t + 265 * MS);
    MwHxWait(h, MW_HITCH_MARK, 0, t, t + 20 * MS);     /* below the threshold */
    MwHxService(h, t + 400 * MS, 0);
    CHECK_EQ(h->Held, 1);
    CHECK_EQ(h->Total, 1);
    CHECK_EQ(h->Cap[0].Info.Kinds, 1 << MW_HITCH_BUFFER | 1 << MW_HITCH_FLIP | 1 << MW_HITCH_MARK);
    CHECK_EQ(h->Cap[0].Info.Kind, MW_HITCH_MARK);
    CHECK_EQ(h->Cap[0].Info.End - h->Cap[0].Info.Start, 270 * MS);
    s = sum(h, 0);
    CHECK_EQ(s.WakeUs, 249 * MS);
    CHECK_EQ(s.DwmQueueUs, 250 * MS);
    why = MwHxWhy(&s);
    CHECK_EQ(why & MW_HV_WORKER, MW_HV_WORKER);
    CHECK_EQ(why & (MW_HV_GPU | MW_HV_ORDER | MW_HV_DWM | MW_HV_RUNNING), 0);
}

/* dwm submits nothing while the hive is flushed over and over. */
static void test_dwm_silent(void)
{
    MW_HITCH *h = fresh(60);
    mw_u64 t = 5000 * MS;
    MW_HITCH_SUM s;

    desktop(h, 4000 * MS, t, 10, 1);
    for (unsigned k = 0; k < 20; k++)
        ev(h, t + (k + 1) * 14 * MS, MW_HX_REG, 4, 13 * MS, 0);
    desktop(h, t, t + 300 * MS, 0, 0);
    MwHxWait(h, MW_HITCH_MARK, 0, t, t + 300 * MS);
    desktop(h, t + 300 * MS, t + 500 * MS, 200, 1);
    CHECK_EQ(h->Held, 1);
    s = sum(h, 0);
    CHECK_EQ(s.Regs, 20);
    CHECK_EQ(s.RegSumUs, 260 * MS);
    CHECK_EQ(s.VsyncGapUs < 20 * MS, 1);
    CHECK_EQ(MwHxWhy(&s), MW_HV_DWM | MW_HV_REG);
}

/* The desktop went on: only the watcher was late. No vsync: the other way. */
static void test_watcher_and_vsync(void)
{
    MW_HITCH *h = fresh(60);
    MW_HITCH_SUM s;

    desktop(h, 4000 * MS, 5300 * MS, 10, 1);
    MwHxWait(h, MW_HITCH_MARK, 0, 5000 * MS, 5250 * MS);
    MwHxService(h, 5400 * MS, 0);
    CHECK_EQ(h->Held, 1);
    s = sum(h, 0);
    CHECK_EQ(MwHxWhy(&s), MW_HV_RUNNING);

    h = fresh(60);
    desktop(h, 4000 * MS, 5000 * MS, 10, 1);
    MwHxWait(h, MW_HITCH_VSYNC, 0, 5000 * MS, 5300 * MS);
    ev(h, 5300 * MS, MW_HX_VSYNC, 0, 300 * MS, 0);
    MwHxService(h, 5400 * MS, 0);
    s = sum(h, 0);
    CHECK_EQ(MwHxWhy(&s) & MW_HV_VSYNC, MW_HV_VSYNC);
    CHECK_EQ(MwHxWhy(&s) & MW_HV_RUNNING, 0);
}

/* Nine hitches: the eight longest stay. Then too many at once. */
static void test_keep(void)
{
    MW_HITCH *h = fresh(60);
    unsigned found = 0, i;

    for (i = 0; i < 9; i++) {
        mw_u64 t = (1000 + 1000 * i) * MS;

        ev(h, t, MW_HX_VSYNC, 0, 1, 0);
        MwHxWait(h, MW_HITCH_FLIP, 0, t, t + (i == 4 ? 61 : 100 + i) * MS);
        MwHxService(h, t + 500 * MS, 0);
    }
    CHECK_EQ(h->Held, 8);
    CHECK_EQ(h->Total, 9);
    for (i = 0; i < 8; i++)
        found += h->Cap[i].Info.End - h->Cap[i].Info.Start == 61 * MS;
    CHECK_EQ(found, 0);

    h = fresh(60);
    for (i = 0; i < 40; i++)
        MwHxWait(h, MW_HITCH_FLIP, i, (1000 + 1000 * i) * MS, (1100 + 1000 * i) * MS);
    MwHxService(h, 50000 * MS, 0);
    CHECK_EQ(h->Total, MW_HITCH_TRIGS);
    CHECK_EQ(h->Lost, 40 - MW_HITCH_TRIGS);
}

/* More events than a capture holds: both ends stay, in order. */
static void test_overflow(void)
{
    MW_HITCH *h = fresh(60);
    const MW_HITCH_CAPTURE *c = &h->Cap[0];
    unsigned i, bad = 0;

    for (i = 0; i < 5000; i++)
        ev(h, 1000 * MS + i * 40, MW_HX_IRQ, 0, i, 0);
    MwHxWait(h, MW_HITCH_FLIP, 0, 1000 * MS, 1200 * MS);
    MwHxService(h, 1300 * MS, 0);
    CHECK_EQ(c->Info.Count, MW_HITCH_CAP);
    CHECK_EQ(c->Info.Left, 5000 - MW_HITCH_CAP);
    CHECK_EQ(c->Ev[0].A, 0);
    CHECK_EQ(c->Ev[MW_HITCH_CAP - 1].A, 4999);
    CHECK_EQ(c->Ev[0].Code, MW_HX_IRQ | 3 << 16);
    for (i = 1; i < MW_HITCH_CAP; i++)
        bad += c->Ev[i].Seq <= c->Ev[i - 1].Seq;
    CHECK_EQ(bad, 0);
}

/* 64 outstanding: the table is full, the oldest stay. */
static void test_out(void)
{
    MW_HITCH *h = fresh(60);

    for (unsigned i = 1; i <= 70; i++)
        MwHxSubmitted(h, i, 1, i * MS);
    CHECK_EQ(h->OutN, MW_HITCH_OUT);
    MwHxCompleted(h, 10, 100 * MS);
    CHECK_EQ(h->OutN, MW_HITCH_OUT - 10);
    CHECK_EQ(h->Out[0].Fence, 11);
    CHECK_EQ(h->TrigNext, 10);
    MwHxCompleted(h, 70, 100 * MS);
    CHECK_EQ(h->OutN, 0);
}

/* G610Csg 3: each node numbers its own fences. One node's DONE says nothing
 * of the other's, whichever number is larger. */
static void test_nodes(void)
{
    MW_HITCH_EVENT e[4];

    memset(e, 0, sizeof(e));
    for (unsigned i = 0; i < 4; i++)
        e[i].Code = MW_HX_DONE;
    e[0].Tick = 1; e[0].A = 5;                          /* node 0 */
    e[1].Tick = 2; e[1].A = 900 | MW_HX_DESKTOP_FENCE;
    e[2].Tick = 3; e[2].A = 700;
    e[3].Tick = 4; e[3].A = 1001 | MW_HX_DESKTOP_FENCE;
    CHECK_EQ(MwHxFind(e, 4, MW_HX_DONE, 1000 | MW_HX_DESKTOP_FENCE), 4);
    CHECK_EQ(MwHxFind(e, 4, MW_HX_DONE, 600), 3);
    CHECK_EQ(MwHxFind(e, 4, MW_HX_DONE, 701), 0);
    CHECK_EQ(MwHxFind(e, 4, MW_HX_DONE, 899 | MW_HX_DESKTOP_FENCE), 2);
}

/* Writers on four threads against a reader: no torn event is captured. */
static MW_HITCH *shared;

static void *writer(void *p)
{
    mw_u32 id = (mw_u32)(uintptr_t)p;

    for (mw_u32 i = 0; i < 60000; i++) {
        MwHxPut(shared, 1000 * MS, id, MW_HX_IRQ, id, i, (mw_u64)id << 32 | i);
        if (i % 64 == 0)
            usleep(50);         /* the reader gets to see some of the ring */
    }
    return NULL;
}

static void test_threads(void)
{
    pthread_t t[4];
    unsigned bad = 0, seen = 0;
    MW_HITCH *h = shared = fresh(5);

    for (uintptr_t i = 0; i < 4; i++)
        pthread_create(&t[i], NULL, writer, (void *)(i + 1));
    while (h->Next < 4 * 60000) {
        MwHxClear(h);
        MwHxWait(h, MW_HITCH_FLIP, 0, 990 * MS, 1010 * MS);
        MwHxService(h, 2000 * MS, 0);
        for (unsigned i = 0; h->Held && i < h->Cap[0].Info.Count; i++) {
            const MW_HITCH_EVENT *e = &h->Cap[0].Ev[i];
            seen++;
            bad += e->B != ((mw_u64)e->Pid << 32 | e->A) || e->Code != (MW_HX_IRQ | e->Pid << 16);
        }
    }
    for (unsigned i = 0; i < 4; i++)
        pthread_join(t[i], NULL);
    CHECK_EQ(bad, 0);
    CHECK_EQ(seen > 0, 1);
}

int main(void)
{
    CHECK_EQ(sizeof(MW_HITCH_EVENT), 32);
    CHECK_EQ(MwHxUs(123456789012ull, 24000000), 5144032875ull);
    test_quiet();
    test_order();
    test_worker_merge();
    test_dwm_silent();
    test_watcher_and_vsync();
    test_keep();
    test_overflow();
    test_out();
    test_nodes();
    test_threads();
    printf("hitch-host: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
