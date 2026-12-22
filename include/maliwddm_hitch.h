/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The hitch recorder (docs/PERF.md, "Hitches"): the ring, the captures and
 * what a capture says. Shared by maliwddm (hitch.c), m5test (m5test hitch)
 * and tests/hitch-host; no WDK or Win32 names here. The includer defines
 *
 *   MW_HX_INC(p)      ++*p, atomic, of a volatile mw_u32; the new value
 *   MW_HX_BARRIER()   a full barrier
 *
 * before including it, if it records.
 *
 * Events go into a ring in memory. When a wait of dwm's was longer than
 * HitchMs (a DMA buffer to its fence, a flip to the vsync that reported it,
 * a gap between vsyncs) or a program says so (MW_HITCH_OP_MARK), the events
 * from 50 ms before it to 30 ms after it are copied out. The eight longest
 * captures are kept.
 */
#pragma once
#include "maliwddm_abi.h"

#define MW_ESCAPE_HITCH         12
#define MW_HITCH_VERSION        1

#define MW_HITCH_RING           8192    /* a power of two */
#define MW_HITCH_CAP            2048    /* events in one capture */
#define MW_HITCH_CAPS           8
#define MW_HITCH_PAGE           256     /* events in one escape */
#define MW_HITCH_OUT            64      /* DMA buffers submitted and not done */
#define MW_HITCH_TRIGS          16
#define MW_HITCH_PRE_MS         50
#define MW_HITCH_POST_MS        30
#define MW_HITCH_MERGE_MAX_MS   2000

/* Event codes; "us" are microseconds that ended at Tick. */
#define MW_HX_SUBMIT            1       /* A fence, B MW_SUB_* information | MW_HX_DWM */
#define MW_HX_START             2       /* A fence: given to the GPU */
#define MW_HX_FINISH            3       /* A fence, B lane: its work is done on the GPU */
#define MW_HX_DONE              4       /* A fence: dxgkrnl was told, with everything before it */
/* G610Csg 3: a fence of the desktop node (node 2) has this bit set in A, so
 * that its events are told apart from node 0's (each node numbers its own);
 * dwm's buffers are all there, and only its DONEs end their waits. */
#define MW_HX_DESKTOP_FENCE     0x80000000u
#define MW_HX_PREEMPT           5       /* A preemption fence: dxgkrnl asks */
#define MW_HX_PREEMPTED         6       /* A preemption fence, B the last fence done: the answer */
#define MW_HX_DDI               7       /* A us, B MW_DDI_*: a slow call; paging from 0.1 ms */
#define MW_HX_WAKE              8       /* A us: the worker was called and did not run */
#define MW_HX_ROUND             9       /* A us, B us of it waiting for the lock: a slow worker round */
#define MW_HX_LOCK              10      /* A us: a wait for the GPU core's lock */
#define MW_HX_HELD              11      /* A us: the lock was held this long */
#define MW_HX_VSYNC             12      /* A us since the last one, B flips so far */
#define MW_HX_FLIP              13      /* A source, B address */
#define MW_HX_VSYNCCTL          14      /* A us, B 1 on, 0 off: DxgkDdiControlInterrupt */
#define MW_HX_REG               15      /* A us, B 0 a value, 1 a batch, 2 the watchdog: a flush of the hive */
#define MW_HX_IRQ               16      /* A job lines */
#define MW_HX_HEAP              17      /* A tiler heap chunks added so far */
#define MW_HX_CLOCK             18      /* A MHz: the GPU clock changed */
#define MW_HX_MARK              19      /* A us: a program saw a hitch that ended here */
#define MW_HX_CODES             20

#define MW_HX_DWM               0x80000000u     /* SUBMIT's B: from dwm.exe */
#define MW_HX_PAGING            0x200u          /* SUBMIT's B: a paging buffer (MW_SUB_PAGING) */

/* Why a capture was made; Kinds has the bits (1 << kind). */
#define MW_HITCH_BUFFER         0       /* dwm's DMA buffer, submitted to done */
#define MW_HITCH_FLIP           1       /* a flip to the vsync that reported it */
#define MW_HITCH_VSYNC          2       /* the gap between two vsyncs */
#define MW_HITCH_MARK           3       /* a program's word (m5test hitch watch) */

typedef struct _MW_HITCH_EVENT {
    mw_u64 Tick;                        /* the performance counter */
    mw_u64 B;
    mw_u32 A;
    mw_u32 Pid;                         /* 0: none known */
    mw_u32 Code;                        /* MW_HX_* | processor << 16 */
    mw_u32 Seq;                         /* its number, from 1; 0 while it is written */
} MW_HITCH_EVENT;

typedef struct _MW_HITCH_INFO {
    mw_u64 Start, End;                  /* the wait, in ticks */
    mw_u32 Kind, Kinds;
    mw_u32 Fence;
    mw_u32 Count;                       /* events kept */
    mw_u32 Left;                        /* events of the window left out, from its middle */
    mw_u32 Serial;                      /* the how manyth capture since the last clear, from 1 */
} MW_HITCH_INFO;

#define MW_HITCH_OP_INFO        0       /* Ms, PerfHz, Held, Total, Lost */
#define MW_HITCH_OP_READ        1       /* capture Index: Info, and N events from First on */
#define MW_HITCH_OP_MARK        2       /* a wait from Start to End (ticks) was seen */
#define MW_HITCH_OP_CLEAR       3
#define MW_HITCH_OP_SET         4       /* Ms: the threshold until the next start, 0 off */

typedef struct _MW_ESCAPE_HITCH_DATA {
    mw_u32 Code;                        /* MW_ESCAPE_HITCH */
    mw_u32 Op;
    mw_u32 Ms;
    mw_u32 Index, First, N;
    mw_u32 Version;                     /* out: MW_HITCH_VERSION */
    mw_u32 Held;                        /* out: captures to read */
    mw_u32 Total;                       /* out: captures made since the last clear */
    mw_u32 Lost;                        /* out: waits that came too fast to be captured */
    mw_u64 PerfHz;
    mw_u64 Start, End;
    MW_HITCH_INFO Info;
    MW_HITCH_EVENT Ev[MW_HITCH_PAGE];
} MW_ESCAPE_HITCH_DATA;

/* ---- recording ---- */

typedef struct _MW_HITCH_TRIG {
    mw_u64 Start, End;
    mw_u32 Kind, Fence;
    volatile mw_u32 Seq;
} MW_HITCH_TRIG;

typedef struct _MW_HITCH_CAPTURE {
    MW_HITCH_INFO Info;
    MW_HITCH_EVENT Ev[MW_HITCH_CAP];
} MW_HITCH_CAPTURE;

typedef struct _MW_HITCH {
    volatile mw_u32 Next;               /* events ever written */
    volatile mw_u32 TrigNext;           /* waits ever reported */
    mw_u64 Hz;
    volatile mw_u32 Ms;
    /* dwm's DMA buffers not done yet, oldest first; the queue's owner's
     * only (the device's interrupt level). */
    struct { mw_u64 Tick; mw_u32 Fence, Dwm; } Out[MW_HITCH_OUT];
    mw_u32 OutN;
    /* The reader's side, one at a time. */
    mw_u32 TrigDone, Lost, Held, Total;
    mw_u32 PendOn;
    mw_u64 PendLen;
    MW_HITCH_INFO Pend;
    MW_HITCH_TRIG Trig[MW_HITCH_TRIGS];
    MW_HITCH_EVENT Ring[MW_HITCH_RING];
    MW_HITCH_CAPTURE Cap[MW_HITCH_CAPS];
} MW_HITCH;

static __inline mw_u64 MwHxUs(mw_u64 Ticks, mw_u64 Hz)
{
    return Hz != 0 ? Ticks / Hz * 1000000u + Ticks % Hz * 1000000u / Hz : 0;
}

static __inline mw_u64 MwHxTicks(mw_u32 Ms, mw_u64 Hz)
{
    return Hz * Ms / 1000u;
}

#ifdef MW_HX_INC

/* Any thread, any level, no lock. */
static __inline void MwHxPut(MW_HITCH *H, mw_u64 Tick, mw_u32 Cpu, mw_u32 Code, mw_u32 Pid, mw_u32 A, mw_u64 B)
{
    mw_u32 q = MW_HX_INC(&H->Next);
    MW_HITCH_EVENT *e = &H->Ring[(q - 1) & (MW_HITCH_RING - 1)];

    *(volatile mw_u32 *)&e->Seq = 0;
    MW_HX_BARRIER();
    e->Tick = Tick;
    e->Code = Code | (Cpu & 0xFFFFu) << 16;
    e->Pid = Pid;
    e->A = A;
    e->B = B;
    MW_HX_BARRIER();
    *(volatile mw_u32 *)&e->Seq = q;
}

/* A wait from Start to End: captured by MwHxService if it is long enough.
 * Any thread, any level. */
static __inline void MwHxWait(MW_HITCH *H, mw_u32 Kind, mw_u32 Fence, mw_u64 Start, mw_u64 End)
{
    mw_u32 q;
    MW_HITCH_TRIG *t;

    if (H->Ms == 0 || End <= Start || End - Start < MwHxTicks(H->Ms, H->Hz))
        return;
    q = MW_HX_INC(&H->TrigNext);
    t = &H->Trig[(q - 1) % MW_HITCH_TRIGS];
    t->Seq = 0;
    MW_HX_BARRIER();
    t->Start = Start;
    t->End = End;
    t->Kind = Kind;
    t->Fence = Fence;
    MW_HX_BARRIER();
    t->Seq = q;
}

/* The queue's owner only. A full table forgets the newest: its oldest
 * entry is what a long wait is about. */
static __inline void MwHxSubmitted(MW_HITCH *H, mw_u32 Fence, mw_u32 Dwm, mw_u64 Tick)
{
    if (!Dwm || H->OutN == MW_HITCH_OUT)
        return;
    H->Out[H->OutN].Tick = Tick;
    H->Out[H->OutN].Fence = Fence;
    H->Out[H->OutN].Dwm = Dwm;
    H->OutN++;
}

/* Every fence up to Fence is done. */
static __inline void MwHxCompleted(MW_HITCH *H, mw_u32 Fence, mw_u64 Now)
{
    mw_u32 n = 0, i;

    while (n < H->OutN && (mw_s32)(H->Out[n].Fence - Fence) <= 0) {
        MwHxWait(H, MW_HITCH_BUFFER, H->Out[n].Fence, H->Out[n].Tick, Now);
        n++;
    }
    if (n == 0)
        return;
    for (i = n; i < H->OutN; i++)
        H->Out[i - n] = H->Out[i];
    H->OutN -= n;
}

/* ---- the reader's side: one caller at a time ---- */

static __inline void MwHxClear(MW_HITCH *H)
{
    H->Held = H->Total = H->Lost = 0;
    H->PendOn = 0;
    H->TrigDone = H->TrigNext;
}

/* The pending wait's events, out of the ring. */
static __inline void MwHxCapture(MW_HITCH *H)
{
    mw_u64 pre = MwHxTicks(MW_HITCH_PRE_MS, H->Hz), post = MwHxTicks(MW_HITCH_POST_MS, H->Hz);
    mw_u64 from = H->Pend.Start > pre ? H->Pend.Start - pre : 0, to = H->Pend.End + post;
    mw_u64 len = H->Pend.End - H->Pend.Start;
    mw_u32 last = H->Next, q, pass, n = 0, skip = 0, seen = 0, slot, i;
    MW_HITCH_CAPTURE *c;

    H->PendOn = 0;
    H->Total++;
    H->Pend.Serial = H->Total;
    if (H->Held < MW_HITCH_CAPS) {
        slot = H->Held++;
    } else {
        /* The shortest one kept makes room, if this one is longer. */
        slot = 0;
        for (i = 1; i < MW_HITCH_CAPS; i++)
            if (H->Cap[i].Info.End - H->Cap[i].Info.Start < H->Cap[slot].Info.End - H->Cap[slot].Info.Start)
                slot = i;
        if (H->Cap[slot].Info.End - H->Cap[slot].Info.Start >= len)
            return;
    }
    c = &H->Cap[slot];
    c->Info = H->Pend;
    for (pass = 0; pass < 2; pass++) {
        for (q = last > MW_HITCH_RING ? last - MW_HITCH_RING + 1 : 1; q != last + 1; q++) {
            const MW_HITCH_EVENT *r = &H->Ring[(q - 1) & (MW_HITCH_RING - 1)];
            MW_HITCH_EVENT e;

            if (*(const volatile mw_u32 *)&r->Seq != q)
                continue;
            MW_HX_BARRIER();
            e = *r;
            MW_HX_BARRIER();
            if (*(const volatile mw_u32 *)&r->Seq != q || e.Tick < from || e.Tick > to)
                continue;
            if (pass == 0) {
                n++;
                continue;
            }
            /* Too many: the first half and the last half of what fits. */
            seen++;
            if (skip != 0 && seen > MW_HITCH_CAP / 2 && seen <= MW_HITCH_CAP / 2 + skip)
                continue;
            if (c->Info.Count < MW_HITCH_CAP)
                c->Ev[c->Info.Count++] = e;
        }
        if (pass == 0) {
            skip = n > MW_HITCH_CAP ? n - MW_HITCH_CAP : 0;
            c->Info.Count = 0;
            c->Info.Left = skip;
        }
    }
}

/* New waits, and the pending one's capture once its aftermath is in the
 * ring. From the vsync tick and from the escape. Flush: now. */
static __inline void MwHxService(MW_HITCH *H, mw_u64 Now, mw_u32 Flush)
{
    mw_u64 merge = MwHxTicks(MW_HITCH_MERGE_MAX_MS, H->Hz);
    mw_u32 next = H->TrigNext;

    if (next - H->TrigDone > MW_HITCH_TRIGS) {
        H->Lost += next - H->TrigDone - MW_HITCH_TRIGS;
        H->TrigDone = next - MW_HITCH_TRIGS;
    }
    while (H->TrigDone != next) {
        const MW_HITCH_TRIG *r = &H->Trig[H->TrigDone % MW_HITCH_TRIGS];
        MW_HITCH_TRIG t;
        mw_u32 q = H->TrigDone + 1;

        if (r->Seq != q) {
            if ((mw_s32)(r->Seq - q) <= 0)
                break;                  /* being written: the next round */
            H->Lost++;
            H->TrigDone++;
            continue;
        }
        MW_HX_BARRIER();
        t = *r;
        MW_HX_BARRIER();
        H->TrigDone++;
        if (r->Seq != q) {
            H->Lost++;
            continue;
        }
        if (H->PendOn && t.Start <= H->Pend.End + MwHxTicks(MW_HITCH_POST_MS, H->Hz) &&
            t.End + merge >= H->Pend.Start &&
            (t.End > H->Pend.End ? t.End : H->Pend.End) -
                    (t.Start < H->Pend.Start ? t.Start : H->Pend.Start) <= merge) {
            /* One hitch, seen from more than one side. */
            if (t.Start < H->Pend.Start)
                H->Pend.Start = t.Start;
            if (t.End > H->Pend.End)
                H->Pend.End = t.End;
            H->Pend.Kinds |= 1u << t.Kind;
            if (t.End - t.Start > H->PendLen) {
                H->PendLen = t.End - t.Start;
                H->Pend.Kind = t.Kind;
                H->Pend.Fence = t.Fence;
            }
            continue;
        }
        if (H->PendOn)
            MwHxCapture(H);
        H->Pend.Start = t.Start;
        H->Pend.End = t.End;
        H->Pend.Kind = t.Kind;
        H->Pend.Kinds = 1u << t.Kind;
        H->Pend.Fence = t.Fence;
        H->PendLen = t.End - t.Start;
        H->PendOn = 1;
    }
    if (H->PendOn && (Flush || Now >= H->Pend.End + MwHxTicks(MW_HITCH_POST_MS, H->Hz)))
        MwHxCapture(H);
}

#endif /* MW_HX_INC */

/* ---- reading ---- */

/* What happened between Start and End, all times in us. */
typedef struct _MW_HITCH_SUM {
    mw_u32 LenUs;
    mw_u32 DwmSubmits, OtherSubmits, Pagings;
    mw_u32 DwmGapUs;                    /* the longest time without a DMA buffer from dwm */
    mw_u32 DwmLateFence, DwmLateUs;     /* dwm's buffer that took longest: submitted to done */
    mw_u32 DwmQueueUs;                  /* of that, before the GPU had it */
    mw_u32 DwmHeldUs;                   /* of that, done on the GPU and not reported: a fence before it was not done */
    mw_u32 OtherLongUs, OtherPid;       /* another program's buffer that took longest */
    mw_u32 Vsyncs, VsyncGapUs, Flips;
    mw_u32 WakeUs, RoundUs, LockUs, HeldUs;
    mw_u32 Regs, RegUs, RegSumUs;       /* hive flushes: how many, the longest, together */
    mw_u32 DdiUs, Ddi, PagingUs;        /* the longest DDI but paging; paging together */
    mw_u32 Preempts, PreemptUs;         /* the longest from a request to its answer */
    mw_u32 CtlUs, Irqs, Clocks, Heaps;
} MW_HITCH_SUM;

static __inline void MwHxMax(mw_u32 *M, mw_u64 V)
{
    if (V > 0xFFFFFFFFu)
        V = 0xFFFFFFFFu;
    if (V > *M)
        *M = (mw_u32)V;
}

static __inline int MwHxBefore(mw_u64 A, mw_u64 B)
{
    return A < B;
}

/* The tick of the first event Code for Fence; for DONE also a later
 * fence's of the same node (it covers the ones before it). 0: not there. */
static __inline mw_u64 MwHxFind(const MW_HITCH_EVENT *Ev, mw_u32 N, mw_u32 Code, mw_u32 Fence)
{
    mw_u32 i;
    mw_u64 best = 0;

    for (i = 0; i < N; i++) {
        if ((Ev[i].Code & 0xFFFFu) != Code)
            continue;
        if (Ev[i].A == Fence || (Code == MW_HX_DONE && !((Ev[i].A ^ Fence) & MW_HX_DESKTOP_FENCE) &&
                                (mw_s32)((Ev[i].A - Fence) << 1) > 0))
            if (best == 0 || MwHxBefore(Ev[i].Tick, best))
                best = Ev[i].Tick;
    }
    return best;
}

/* Ev sorted by Tick. Durations count when they touch Start to End. */
static __inline void MwHxSum(const MW_HITCH_EVENT *Ev, mw_u32 N, mw_u64 Start, mw_u64 End, mw_u64 Hz,
                             MW_HITCH_SUM *S)
{
    mw_u32 i, z;
    mw_u64 lastDwm = Start, lastVs = Start, askT = 0;

    for (z = 0; z < sizeof(*S) / sizeof(mw_u32); z++)
        ((mw_u32 *)S)[z] = 0;
    S->LenUs = (mw_u32)MwHxUs(End - Start, Hz);
    for (i = 0; i < N; i++) {
        const MW_HITCH_EVENT *e = &Ev[i];
        mw_u32 code = e->Code & 0xFFFFu;
        mw_u64 us = e->A, durT = Hz * us / 1000000u;
        int in = e->Tick >= Start && e->Tick <= End;
        int touches = e->Tick >= Start && e->Tick <= End + durT;

        switch (code) {
        case MW_HX_SUBMIT: {
            mw_u64 done;

            if (e->Tick > End)
                break;
            done = MwHxFind(Ev, N, MW_HX_DONE, e->A);
            if (done != 0 && done < Start)
                break;
            if (in) {
                if (e->B & MW_HX_DWM) {
                    S->DwmSubmits++;
                    MwHxMax(&S->DwmGapUs, MwHxUs(e->Tick - lastDwm, Hz));
                    lastDwm = e->Tick;
                } else if (e->B & MW_HX_PAGING) {
                    S->Pagings++;
                } else {
                    S->OtherSubmits++;
                }
            }
            /* A buffer still not done took at least until the end. */
            if (done == 0)
                done = End > e->Tick ? End : e->Tick;
            us = MwHxUs(done - e->Tick, Hz);
            if (e->B & MW_HX_DWM) {
                if (us > S->DwmLateUs) {
                    mw_u64 st = MwHxFind(Ev, N, MW_HX_START, e->A), fi = MwHxFind(Ev, N, MW_HX_FINISH, e->A);

                    S->DwmLateUs = (mw_u32)us;
                    S->DwmLateFence = e->A;
                    S->DwmQueueUs = st > e->Tick ? (mw_u32)MwHxUs(st - e->Tick, Hz) : 0;
                    S->DwmHeldUs = fi != 0 && fi < done ? (mw_u32)MwHxUs(done - fi, Hz) : 0;
                }
            } else if (!(e->B & MW_HX_PAGING) && us > S->OtherLongUs) {
                S->OtherLongUs = (mw_u32)us;
                S->OtherPid = e->Pid;
            }
            break;
        }
        case MW_HX_VSYNC:
            if (in) {
                S->Vsyncs++;
                MwHxMax(&S->VsyncGapUs, MwHxUs(e->Tick - lastVs, Hz));
                lastVs = e->Tick;
            }
            break;
        case MW_HX_FLIP:
            S->Flips += in;
            break;
        case MW_HX_IRQ:
            S->Irqs += in;
            break;
        case MW_HX_CLOCK:
            S->Clocks += in;
            break;
        case MW_HX_HEAP:
            S->Heaps += in;
            break;
        case MW_HX_PREEMPT:
            S->Preempts += in;
            askT = e->Tick;
            break;
        case MW_HX_PREEMPTED:
            if (askT != 0 && e->Tick >= Start && askT <= End)
                MwHxMax(&S->PreemptUs, MwHxUs(e->Tick - askT, Hz));
            askT = 0;
            break;
        case MW_HX_WAKE:
            if (touches)
                MwHxMax(&S->WakeUs, us);
            break;
        case MW_HX_ROUND:
            if (touches)
                MwHxMax(&S->RoundUs, us);
            break;
        case MW_HX_LOCK:
            if (touches)
                MwHxMax(&S->LockUs, us);
            break;
        case MW_HX_HELD:
            if (touches)
                MwHxMax(&S->HeldUs, us);
            break;
        case MW_HX_VSYNCCTL:
            if (touches)
                MwHxMax(&S->CtlUs, us);
            break;
        case MW_HX_REG:
            if (touches) {
                S->Regs++;
                S->RegSumUs += (mw_u32)us;
                MwHxMax(&S->RegUs, us);
            }
            break;
        case MW_HX_DDI:
            if (!touches)
                break;
            if (e->B == MW_DDI_PAGING) {
                S->PagingUs += (mw_u32)us;
            } else if (us > S->DdiUs) {
                S->DdiUs = (mw_u32)us;
                S->Ddi = (mw_u32)e->B;
            }
            break;
        default:
            break;
        }
    }
    MwHxMax(&S->DwmGapUs, MwHxUs(End - lastDwm, Hz));
    MwHxMax(&S->VsyncGapUs, MwHxUs(End - lastVs, Hz));
}

/* Which explanations the numbers allow, one bit each: a place to look, not
 * a proof. */
#define MW_HV_VSYNC     0x001   /* no vsync for half of it: timer, DPC or ControlInterrupt */
#define MW_HV_WORKER    0x002   /* the worker was ready and not run */
#define MW_HV_LOCK      0x004   /* the GPU core's lock */
#define MW_HV_ORDER     0x008   /* dwm's work was done, an older fence was not */
#define MW_HV_GPU       0x010   /* dwm's buffer waited for or ran on the GPU */
#define MW_HV_REG       0x020   /* hive flushes cover a quarter of it */
#define MW_HV_PAGING    0x040   /* paging calls cover a quarter of it */
#define MW_HV_DWM       0x080   /* dwm submitted nothing for half of it, with nothing outstanding that long */
#define MW_HV_RUNNING   0x100   /* dwm and the vsync went on all through: the watcher was late, not the screen */
#define MW_HV_DDI       0x200   /* one DDI took a quarter of it */
#define MW_HV_PREEMPT   0x400   /* a preemption waited for a quarter of it */

static __inline mw_u32 MwHxWhy(const MW_HITCH_SUM *S)
{
    mw_u32 v = 0, half = S->LenUs / 2, quarter = S->LenUs / 4;

    if (S->VsyncGapUs >= half && S->VsyncGapUs >= 34000)
        v |= MW_HV_VSYNC;
    if (S->WakeUs >= quarter)
        v |= MW_HV_WORKER;
    if (S->LockUs >= quarter)
        v |= MW_HV_LOCK;
    if (S->DwmHeldUs >= quarter)
        v |= MW_HV_ORDER;
    if (S->DwmLateUs >= half && S->DwmLateUs - S->DwmHeldUs - S->DwmQueueUs >= quarter)
        v |= MW_HV_GPU;
    if (S->RegSumUs >= quarter)
        v |= MW_HV_REG;
    if (S->PagingUs >= quarter)
        v |= MW_HV_PAGING;
    if (S->DdiUs >= quarter)
        v |= MW_HV_DDI;
    if (S->PreemptUs >= quarter)
        v |= MW_HV_PREEMPT;
    if (S->DwmGapUs >= half && S->DwmLateUs < half)
        v |= MW_HV_DWM;
    if (S->DwmGapUs <= 40000 && S->VsyncGapUs <= 40000 && S->DwmLateUs < half && S->LenUs >= 80000)
        v |= MW_HV_RUNNING;
    return v;
}
